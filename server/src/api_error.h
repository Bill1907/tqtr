#pragma once

#include <stdexcept>
#include <string>

namespace tqtr {

// An error that maps to an HTTP response `{"error":{"code","message"}}`. `message` is user-facing Korean text.
class ApiError : public std::runtime_error {
public:
    ApiError(int status, std::string code, const std::string& message)
        : std::runtime_error(message), status_(status), code_(std::move(code)) {}

    int status() const { return status_; }
    const std::string& code() const { return code_; }

private:
    int status_;
    std::string code_;
};

}  // namespace tqtr
