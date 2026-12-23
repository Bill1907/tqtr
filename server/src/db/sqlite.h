#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

#include <sqlite3.h>

namespace tqtr {

class DbError : public std::runtime_error {
public:
    explicit DbError(const std::string& message, int code = SQLITE_ERROR) : std::runtime_error(message), code_(code) {}

    int code() const { return code_; }  // SQLite result code

private:
    int code_;
};

// One SQLite connection (serialized mode). Callers serialize multi-statement work with their own mutex.
class Database {
public:
    explicit Database(const std::string& path);
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    void exec(const std::string& sql);
    sqlite3* handle() { return db_; }

private:
    sqlite3* db_ = nullptr;
};

template <typename T>
struct is_optional : std::false_type {};
template <typename T>
struct is_optional<std::optional<T>> : std::true_type {};

class Statement {
public:
    Statement(Database& db, const char* sql);
    ~Statement();
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    template <typename... Args>
    Statement& bind_all(const Args&... args) {
        int index = 1;
        (bind_one(index++, args), ...);
        return *this;
    }

    // Returns true when a row is available, false when done.
    bool step();
    void run();  // step to completion, expecting no rows
    void reset() { sqlite3_reset(stmt_); }  // before binding and running it again

    bool is_null(int col) const;
    int64_t int64(int col) const;
    double real(int col) const;
    std::string text(int col) const;
    std::optional<int64_t> opt_int64(int col) const;
    std::optional<double> opt_real(int col) const;
    std::optional<std::string> opt_text(int col) const;

private:
    template <typename T>
    void bind_one(int i, const T& v) {
        using U = std::decay_t<T>;
        if constexpr (std::is_same_v<U, std::nullptr_t>) {
            check(sqlite3_bind_null(stmt_, i));
        } else if constexpr (is_optional<U>::value) {
            if (v) {
                bind_one(i, *v);
            } else {
                check(sqlite3_bind_null(stmt_, i));
            }
        } else if constexpr (std::is_same_v<U, bool>) {
            check(sqlite3_bind_int64(stmt_, i, v ? 1 : 0));
        } else if constexpr (std::is_integral_v<U>) {
            check(sqlite3_bind_int64(stmt_, i, static_cast<sqlite3_int64>(v)));
        } else if constexpr (std::is_floating_point_v<U>) {
            check(sqlite3_bind_double(stmt_, i, static_cast<double>(v)));
        } else {
            const std::string_view s(v);
            check(sqlite3_bind_text(stmt_, i, s.data(), static_cast<int>(s.size()), SQLITE_TRANSIENT));
        }
    }
    void check(int rc);

    sqlite3* db_;
    sqlite3_stmt* stmt_ = nullptr;
};

// BEGIN IMMEDIATE ... COMMIT; rolls back on destruction unless committed.
class Transaction {
public:
    explicit Transaction(Database& db);
    ~Transaction();
    void commit();

private:
    Database& db_;
    bool done_ = false;
};

}  // namespace tqtr
