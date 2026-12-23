#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "db/sqlite.h"
#include "market/candle.h"

namespace tqtr {

struct CacheLimits {
    // Of the whole file, whoever the bars belong to. The oldest minute bars go before it is reached; writes beyond it
    // fail.
    int64_t max_bytes = 256LL * 1024 * 1024;
};

// Whose bars they are: Toss gives market data to each user for their own trading only, so no bar received with one
// user's credentials may reach another user.
struct CacheOwner {
    std::string user;
    int64_t credentials = 0;  // when the Toss credentials the bars are received with were saved (epoch ms)
};

struct BarSeries {
    CacheOwner owner;
    std::string symbol;
    std::string interval;  // of Toss: 1m or 1d
};

struct CachedBars {
    bool outdated = false;     // the revision is not the expected one any more; nothing else is set then
    std::vector<Candle> bars;  // newest first
    bool first = false;        // Toss has nothing before the run these bars belong to
    // Set when the run was not compared with Toss recently enough: one of its oldest bars, to compare now.
    std::optional<int64_t> recheck;
};

// Finished candles received from Toss, kept per user across restarts (docs/DESIGN.md section 8). They live in a SQLite
// file of their own, so the daily backup of tqtr.db does not grow.
//
// Bars are kept in runs. A run is a stretch of time that was received without a hole: a minute without a bar inside a
// run had no trade, a minute outside all runs was never asked for.
//
// The file is only a copy of what Toss has. Without a usable one, every method acts as if nothing were stored. After a
// failed write the same goes for the symbol it was about until a write succeeds: what had to be replaced is still there.
class CandleCache {
public:
    // CacheOwner::credentials of the credentials a user has now; nullopt without any. Called with the cache locked.
    using CurrentCredentials = std::function<std::optional<int64_t>(const std::string& user)>;

    // Forgets the bars of users whose credentials have changed since they were stored.
    CandleCache(std::string path, CurrentCredentials current, CacheLimits limits = {});

    // Changes whenever the bars of `symbol` were dropped because Toss had changed them.
    int64_t revision(const CacheOwner& owner, const std::string& symbol);

    // Up to `limit` bars before `before` (exclusive) from the run that covers it, or nullopt when none does.
    // `checked_since` (epoch ms) decides whether `recheck` is set. `revision`: what the caller's other bars belong to.
    std::optional<CachedBars> read(const BarSeries& series, int64_t before, std::size_t limit, int64_t checked_since,
                                   int64_t revision);

    enum class StoreResult {
        Done,
        Outdated,  // the caller holds bars of an earlier revision and has to start over
        Failed,    // not stored and not compared: bars read from the cache before may contradict the given ones
    };
    // Stores all bars Toss has from the first of `bars` (ascending, not empty, finished) until `to` (exclusive).
    // `first`: Toss has nothing older. `revision`: revision() from before the bars were requested.
    //
    // Past prices are adjusted for splits and dividends, so bars that are already stored are compared first. When a
    // price differs, everything stored for the symbol is dropped and the bars count as outdated.
    StoreResult store(const BarSeries& series, const std::vector<Candle>& bars, int64_t to, bool first, int64_t revision,
                      int64_t now_ms);

    // Forgets the bars before `cut` as if they had never been received.
    void drop_before(const BarSeries& series, int64_t cut);

    // Forgets everything of the user. Call after their credentials were replaced or deleted: requests still under way
    // with the former ones cannot store anything from then on.
    void forget(const std::string& user);

private:
    using UserSymbol = std::pair<std::string, std::string>;

    // `writes_to`: what `use` writes about, not trusted any longer when it fails.
    template <typename T, typename F>
    T guarded(T without_cache, const std::optional<UserSymbol>& writes_to, F&& use);
    void open_locked();
    int64_t revision_locked(Database& db, const CacheOwner& owner, const std::string& symbol);
    void evict_locked(Database& db);

    std::string path_;
    CurrentCredentials current_;
    CacheLimits limits_;
    std::mutex mu_;
    std::unique_ptr<Database> db_;  // null: running without a cache
    // Symbols whose stored bars may be wrong because a write failed, with the revision that stands for it.
    std::map<UserSymbol, int64_t> untrusted_;
    int64_t last_warning_ms_ = 0;
};

}  // namespace tqtr
