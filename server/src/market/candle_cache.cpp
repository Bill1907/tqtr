#include "market/candle_cache.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <system_error>

#include "util/log.h"
#include "util/time.h"

namespace tqtr {
namespace {

constexpr int64_t kApplicationId = 0x74716d63;  // "tqmc": tells this file from any other SQLite database
constexpr int64_t kLayoutVersion = 2;           // 1 did not tell users apart
constexpr int64_t kPageBytes = 4096;
constexpr int64_t kWarningIntervalMs = 60000;
constexpr const char* kMinute = "1m";

// runs: start <= time < stop is known completely; start is the time of a stored bar; runs do not overlap.
constexpr const char* kLayout = R"SQL(
CREATE TABLE owners (
  id INTEGER PRIMARY KEY,
  user TEXT NOT NULL UNIQUE,
  credentials INTEGER NOT NULL
);
CREATE TABLE bars (
  owner INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  interval TEXT NOT NULL,
  time INTEGER NOT NULL,
  open REAL NOT NULL,
  high REAL NOT NULL,
  low REAL NOT NULL,
  close REAL NOT NULL,
  volume REAL NOT NULL,
  PRIMARY KEY (owner, symbol, interval, time)
) WITHOUT ROWID;
CREATE TABLE runs (
  owner INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  interval TEXT NOT NULL,
  start INTEGER NOT NULL,
  stop INTEGER NOT NULL,
  is_first INTEGER NOT NULL,
  checked_at INTEGER NOT NULL,
  PRIMARY KEY (owner, symbol, interval, start)
) WITHOUT ROWID;
CREATE TABLE revisions (
  owner INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  revision INTEGER NOT NULL,
  PRIMARY KEY (owner, symbol)
) WITHOUT ROWID;
)SQL";

bool damaged(const DbError& e) { return e.code() == SQLITE_CORRUPT || e.code() == SQLITE_NOTADB; }

int64_t scalar(Database& db, const char* sql) {
    Statement st(db, sql);
    return st.step() ? st.int64(0) : 0;
}

// One user's bars of one symbol and interval, as the tables name them.
struct StoredSeries {
    int64_t owner;
    const std::string& symbol;
    const std::string& interval;
};

// The bars of `owner`, or nullopt when there are none that were received with these credentials.
std::optional<int64_t> find_owner(Database& db, const CacheOwner& owner) {
    Statement st(db, "SELECT id FROM owners WHERE user = ? AND credentials = ?");
    st.bind_all(owner.user, owner.credentials);
    return st.step() ? st.opt_int64(0) : std::nullopt;
}

void delete_owner(Database& db, const std::string& user) {
    for (const char* sql : {"DELETE FROM bars WHERE owner = (SELECT id FROM owners WHERE user = ?)",
                            "DELETE FROM runs WHERE owner = (SELECT id FROM owners WHERE user = ?)",
                            "DELETE FROM revisions WHERE owner = (SELECT id FROM owners WHERE user = ?)",
                            "DELETE FROM owners WHERE user = ?"}) {
        Statement(db, sql).bind_all(user).run();
    }
}

int64_t find_or_add_owner(Database& db, const CacheOwner& owner) {
    if (const auto id = find_owner(db, owner)) return *id;
    delete_owner(db, owner.user);  // received with former credentials
    Statement(db, "INSERT INTO owners(user, credentials) VALUES (?, ?)").bind_all(owner.user, owner.credentials).run();
    return find_owner(db, owner).value();
}

int64_t stored_revision(Database& db, int64_t owner, const std::string& symbol) {
    Statement st(db, "SELECT revision FROM revisions WHERE owner = ? AND symbol = ?");
    st.bind_all(owner, symbol);
    return st.step() ? st.int64(0) : 0;
}

void drop_symbol(Database& db, int64_t owner, const std::string& symbol, int64_t revision) {
    Statement(db, "DELETE FROM bars WHERE owner = ? AND symbol = ?").bind_all(owner, symbol).run();
    Statement(db, "DELETE FROM runs WHERE owner = ? AND symbol = ?").bind_all(owner, symbol).run();
    Statement(db,
              "INSERT INTO revisions(owner, symbol, revision) VALUES (?, ?, ?) "
              "ON CONFLICT(owner, symbol) DO UPDATE SET revision = excluded.revision")
        .bind_all(owner, symbol, revision)
        .run();
}

// Row of a SELECT over time, open, high, low, close, volume.
Candle read_candle(const Statement& st) {
    return {st.int64(0), st.real(1), st.real(2), st.real(3), st.real(4), st.real(5)};
}

bool same_prices(const Candle& a, const Candle& b) {
    const auto same = [](double x, double y) { return std::fabs(x - y) < 1e-6; };
    return same(a.open, b.open) && same(a.high, b.high) && same(a.low, b.low) && same(a.close, b.close);
}

struct Comparison {
    bool identical = true;  // the same bars with the same prices and volumes
    bool moved = false;     // a price differs, or no bar is common so that nothing could be compared
};

Comparison compare(Database& db, const StoredSeries& s, const std::vector<Candle>& bars, int64_t to) {
    Comparison result;
    bool common = false;
    auto next = bars.begin();
    Statement st(db,
                 "SELECT time, open, high, low, close, volume FROM bars "
                 "WHERE owner = ? AND symbol = ? AND interval = ? AND time >= ? AND time < ? ORDER BY time");
    st.bind_all(s.owner, s.symbol, s.interval, bars.front().time, to);
    while (st.step()) {
        const Candle stored = read_candle(st);
        for (; next != bars.end() && next->time < stored.time; ++next) result.identical = false;
        if (next == bars.end() || next->time != stored.time) {
            result.identical = false;
            continue;
        }
        common = true;
        if (!same_prices(stored, *next)) result.moved = true;
        if (stored.volume != next->volume) result.identical = false;
        ++next;
    }
    if (next != bars.end()) result.identical = false;
    if (!common) result.moved = true;
    return result;
}

void drop_bars_before(Database& db, const StoredSeries& s, int64_t cut) {
    Statement(db, "DELETE FROM bars WHERE owner = ? AND symbol = ? AND interval = ? AND time < ?")
        .bind_all(s.owner, s.symbol, s.interval, cut)
        .run();
    // A run that reaches beyond the cut now starts at its first bar left, if there is one.
    Statement(db,
              "DELETE FROM runs WHERE owner = ?1 AND symbol = ?2 AND interval = ?3 AND start < ?4 AND NOT EXISTS ("
              "SELECT 1 FROM bars b WHERE b.owner = ?1 AND b.symbol = ?2 AND b.interval = ?3 "
              "AND b.time >= ?4 AND b.time < runs.stop)")
        .bind_all(s.owner, s.symbol, s.interval, cut)
        .run();
    Statement(db,
              "UPDATE runs SET is_first = 0, start = (SELECT MIN(b.time) FROM bars b "
              "WHERE b.owner = ?1 AND b.symbol = ?2 AND b.interval = ?3 AND b.time >= ?4) "
              "WHERE owner = ?1 AND symbol = ?2 AND interval = ?3 AND start < ?4")
        .bind_all(s.owner, s.symbol, s.interval, cut)
        .run();
}

}  // namespace

CandleCache::CandleCache(std::string path, CurrentCredentials current, CacheLimits limits)
    : path_(std::move(path)), current_(std::move(current)), limits_(limits) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        open_locked();
    }
    // They may have changed while another version of the server was running, or tqtr.db may have been restored.
    guarded(false, std::nullopt, [&](Database& db) {
        std::vector<std::string> former;
        {
            Statement st(db, "SELECT user, credentials FROM owners");
            while (st.step()) {
                if (current_(st.text(0)) != st.int64(1)) former.push_back(st.text(0));
            }
        }
        Transaction tx(db);
        for (const std::string& user : former) delete_owner(db, user);
        tx.commit();
        return true;
    });
}

void CandleCache::open_locked() {
    for (const bool may_start_over : {true, false}) {
        try {
            auto db = std::make_unique<Database>(path_);
            const bool empty = scalar(*db, "SELECT count(*) FROM sqlite_master") == 0;
            if (!empty && scalar(*db, "PRAGMA application_id") != kApplicationId) {
                log_error("candle cache: " + path_ + " is another database; running without a cache");
                return;
            }
            if (!empty && scalar(*db, "PRAGMA user_version") != kLayoutVersion) {
                throw DbError("written by another version", SQLITE_NOTADB);
            }
            db->exec("PRAGMA journal_mode = WAL");
            db->exec("PRAGMA synchronous = NORMAL");
            db->exec("PRAGMA journal_size_limit = 16777216");
            db->exec("PRAGMA max_page_count = " + std::to_string(limits_.max_bytes / kPageBytes));
            if (empty) {
                Transaction tx(*db);
                db->exec(kLayout);
                db->exec("PRAGMA application_id = " + std::to_string(kApplicationId));
                db->exec("PRAGMA user_version = " + std::to_string(kLayoutVersion));
                tx.commit();
            }
            db_ = std::move(db);
            return;
        } catch (const DbError& e) {
            const bool start_over = may_start_over && damaged(e);
            log_warn("candle cache: cannot use " + path_ + ": " + e.what() +
                     (start_over ? "; starting over with an empty one" : "; running without a cache"));
            if (!start_over) return;
        }
        std::error_code ignored;
        for (const char* suffix : {"", "-wal", "-shm"}) std::filesystem::remove(path_ + suffix, ignored);
    }
}

// Runs `use` on the database. A failure costs the cache, never the request: it is logged and `without_cache` returned.
template <typename T, typename F>
T CandleCache::guarded(T without_cache, const std::optional<UserSymbol>& writes_to, F&& use) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!db_) return without_cache;
    try {
        return use(*db_);
    } catch (const DbError& e) {
        const int64_t now = now_ms();
        if (writes_to) untrusted_.try_emplace(*writes_to, now);
        if (now - last_warning_ms_ >= kWarningIntervalMs) {
            last_warning_ms_ = now;
            log_warn(std::string("candle cache: ") + e.what());
        }
        if (damaged(e)) {
            db_.reset();
            open_locked();
        }
        return without_cache;
    }
}

int64_t CandleCache::revision_locked(Database& db, const CacheOwner& owner, const std::string& symbol) {
    if (const auto it = untrusted_.find({owner.user, symbol}); it != untrusted_.end()) return it->second;
    const auto id = find_owner(db, owner);
    return id ? stored_revision(db, *id, symbol) : 0;
}

int64_t CandleCache::revision(const CacheOwner& owner, const std::string& symbol) {
    return guarded(int64_t{0}, std::nullopt, [&](Database& db) { return revision_locked(db, owner, symbol); });
}

std::optional<CachedBars> CandleCache::read(const BarSeries& series, int64_t before, std::size_t limit,
                                            int64_t checked_since, int64_t revision) {
    return guarded(std::optional<CachedBars>(), std::nullopt, [&](Database& db) -> std::optional<CachedBars> {
        CachedBars out;
        if (revision_locked(db, series.owner, series.symbol) != revision) {
            out.outdated = true;
            return out;
        }
        if (untrusted_.count({series.owner.user, series.symbol}) > 0) return std::nullopt;
        const auto owner = find_owner(db, series.owner);
        if (!owner) return std::nullopt;
        int64_t start = 0;
        int64_t stop = 0;
        bool checked = true;
        {
            Statement st(db,
                         "SELECT start, stop, is_first, checked_at FROM runs "
                         "WHERE owner = ? AND symbol = ? AND interval = ? AND start <= ? AND stop > ?");
            st.bind_all(*owner, series.symbol, series.interval, before, before);
            if (!st.step()) return std::nullopt;
            start = st.int64(0);
            stop = st.int64(1);
            out.first = st.int64(2) != 0;
            checked = st.int64(3) >= checked_since;
        }
        {
            Statement st(db,
                         "SELECT time, open, high, low, close, volume FROM bars WHERE owner = ? AND symbol = ? "
                         "AND interval = ? AND time >= ? AND time < ? ORDER BY time DESC LIMIT ?");
            st.bind_all(*owner, series.symbol, series.interval, start, before, limit);
            while (st.step()) out.bars.push_back(read_candle(st));
        }
        if (!checked) {
            // An adjustment changes everything before its date, so the oldest bars show every one since they were
            // stored. A page around this bar holds the older half to compare and may extend the run with the rest.
            Statement st(db,
                         "SELECT MAX(time) FROM (SELECT time FROM bars WHERE owner = ? AND symbol = ? "
                         "AND interval = ? AND time >= ? AND time < ? ORDER BY time LIMIT 100)");
            st.bind_all(*owner, series.symbol, series.interval, start, stop);
            if (st.step()) out.recheck = st.opt_int64(0);
        }
        return out;
    });
}

CandleCache::StoreResult CandleCache::store(const BarSeries& series, const std::vector<Candle>& bars, int64_t to,
                                            bool first, int64_t revision, int64_t now_ms) {
    const std::string& symbol = series.symbol;
    const std::string& interval = series.interval;
    const UserSymbol about{series.owner.user, symbol};
    return guarded(StoreResult::Failed, about, [&](Database& db) {
        if (current_(series.owner.user) != series.owner.credentials) return StoreResult::Failed;
        if (revision_locked(db, series.owner, symbol) != revision) return StoreResult::Outdated;
        Transaction tx(db);
        const int64_t owner = find_or_add_owner(db, series.owner);
        if (untrusted_.count(about) > 0) drop_symbol(db, owner, symbol, revision);
        const int64_t from = bars.front().time;
        int64_t start = from;
        int64_t stop = to;
        int64_t checked_at = now_ms;
        bool overlaps = false;
        {
            Statement st(db,
                         "SELECT start, stop, is_first, checked_at FROM runs "
                         "WHERE owner = ? AND symbol = ? AND interval = ? AND start < ? AND stop > ?");
            st.bind_all(owner, symbol, interval, to, from);
            while (st.step()) {
                overlaps = true;
                // The oldest part decides: only comparing it shows an adjustment (see read()).
                if (st.int64(0) < start) {
                    start = st.int64(0);
                    first = st.int64(2) != 0;
                    checked_at = st.int64(3);
                }
                stop = std::max(stop, st.int64(1));
            }
        }
        const Comparison seen =
            overlaps ? compare(db, {owner, symbol, interval}, bars, to) : Comparison{false, false};
        if (seen.moved) {
            drop_symbol(db, owner, symbol, std::max(revision + 1, now_ms));
            tx.commit();
            untrusted_.erase(about);
            log_info("candle cache: past " + interval + " prices of " + symbol + " changed; receiving them again");
            return StoreResult::Outdated;
        }
        if (!seen.identical) {
            Statement(db, "DELETE FROM bars WHERE owner = ? AND symbol = ? AND interval = ? AND time >= ? AND time < ?")
                .bind_all(owner, symbol, interval, from, to)
                .run();
            Statement insert(db,
                             "INSERT INTO bars(owner, symbol, interval, time, open, high, low, close, volume) "
                             "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
            for (const Candle& c : bars) {
                insert.bind_all(owner, symbol, interval, c.time, c.open, c.high, c.low, c.close, c.volume).run();
                insert.reset();
            }
        }
        Statement(db, "DELETE FROM runs WHERE owner = ? AND symbol = ? AND interval = ? AND start < ? AND stop > ?")
            .bind_all(owner, symbol, interval, to, from)
            .run();
        Statement(db,
                  "INSERT INTO runs(owner, symbol, interval, start, stop, is_first, checked_at) "
                  "VALUES (?, ?, ?, ?, ?, ?, ?)")
            .bind_all(owner, symbol, interval, start, stop, first, checked_at)
            .run();
        evict_locked(db);
        tx.commit();
        untrusted_.erase(about);
        return StoreResult::Done;
    });
}

void CandleCache::drop_before(const BarSeries& series, int64_t cut) {
    guarded(false, UserSymbol{series.owner.user, series.symbol}, [&](Database& db) {
        const auto owner = find_owner(db, series.owner);
        if (!owner) return false;
        Transaction tx(db);
        drop_bars_before(db, {*owner, series.symbol, series.interval}, cut);
        tx.commit();
        return true;
    });
}

void CandleCache::forget(const std::string& user) {
    guarded(false, std::nullopt, [&](Database& db) {
        Transaction tx(db);
        delete_owner(db, user);
        tx.commit();
        return true;
    });
}

// Makes room before the file reaches its limit. The longest series lose their oldest bars first, so that no user or
// symbol pushes out the others. Daily bars stay small forever (about 250 a year) and are kept.
void CandleCache::evict_locked(Database& db) {
    const int64_t limit = limits_.max_bytes / kPageBytes;
    const int64_t used = scalar(db, "PRAGMA page_count") - scalar(db, "PRAGMA freelist_count");
    if (used <= limit * 9 / 10) return;

    struct Minutes {
        int64_t owner;
        std::string symbol;
        int64_t bars;
    };
    std::vector<Minutes> all;
    int64_t total = 0;
    {
        Statement st(db, "SELECT owner, symbol, COUNT(*) FROM bars WHERE interval = ? GROUP BY owner, symbol");
        st.bind_all(kMinute);
        while (st.step()) {
            all.push_back({st.int64(0), st.text(1), st.int64(2)});
            total += all.back().bars;
        }
    }
    std::sort(all.begin(), all.end(), [](const Minutes& a, const Minutes& b) { return a.bars > b.bars; });

    // Shorten the longest ones to a common length `keep` at which enough bars are gone.
    const int64_t excess = total * (used - limit * 8 / 10) / used + 1;
    int64_t keep = 0;
    int64_t sum = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        sum += all[i].bars;
        const auto n = static_cast<int64_t>(i + 1);
        const int64_t next = i + 1 < all.size() ? all[i + 1].bars : 0;
        if (sum - n * next < excess) continue;
        keep = std::max<int64_t>((sum - excess) / n, 0);
        break;
    }

    const std::string minute = kMinute;
    for (const Minutes& m : all) {
        if (m.bars <= keep) break;
        int64_t newest_to_drop = 0;
        {
            Statement st(db,
                         "SELECT time FROM bars WHERE owner = ? AND symbol = ? AND interval = ? "
                         "ORDER BY time DESC LIMIT 1 OFFSET ?");
            st.bind_all(m.owner, m.symbol, minute, keep);
            if (!st.step()) continue;
            newest_to_drop = st.int64(0);
        }
        drop_bars_before(db, {m.owner, m.symbol, minute}, newest_to_drop + 1);
    }
}

}  // namespace tqtr
