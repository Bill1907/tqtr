// Candle history against a stand-in for GET /api/v1/candles: paging, the cache file and price adjustments.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "db/store.h"
#include "market/candle_cache.h"
#include "market/candle_history.h"
#include "test_support.h"
#include "util/time.h"

using namespace tqtr;
using namespace std::chrono_literals;
using json = nlohmann::json;

namespace {

constexpr int64_t kMinute = 60;
constexpr int64_t kHour = 3600;
constexpr int64_t kDay = 86400;

const int64_t kMonday = parse_iso8601_ms("2026-12-14T14:30:00Z").value() / 1000;

const CacheOwner kAlice{"alice@example.com", 1};
const CacheOwner kBob{"bob@example.com", 1};

std::optional<int64_t> same_credentials(const std::string&) { return 1; }

CandleHistory::Owner of(const CacheOwner& owner) {
    return [owner] { return owner; };
}

using StoreResult = CandleCache::StoreResult;

Candle bar(int64_t time, double price) { return {time, price, price + 1, price - 1, price + 0.5, 100}; }

// A cache file that is removed again.
struct TempFile {
    std::string path;

    TempFile() {
        std::mt19937_64 rng(static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
        path = (std::filesystem::temp_directory_path() / ("tqtr_market_" + std::to_string(rng()) + ".db")).string();
    }
    ~TempFile() {
        for (const char* suffix : {"", "-wal", "-shm"}) std::filesystem::remove(path + suffix);
    }
};

// Toss as documented: newest first, at most 200 bars, `before` inclusive, nextBefore null on the last page. Minute bars
// are stamped with their end, daily bars with midnight in New York.
struct FakeToss {
    std::vector<Candle> bars;  // ascending
    int64_t now = kMonday;
    int requests = 0;
    int fail_from = 0;  // number of the first request that fails; 0: none

    static std::string stamp(const std::string& interval, int64_t time) {
        if (interval == "1m") return utc_iso((time + kMinute) * 1000);
        return utc_iso(time * 1000).substr(0, 10) + "T00:00:00-05:00";
    }

    json page(const std::string& interval, const std::string& before) {
        ++requests;
        if (fail_from != 0 && requests >= fail_from) throw ApiError(502, "upstream-unavailable", "down");
        json out = {{"candles", json::array()}, {"nextBefore", nullptr}};
        for (auto it = bars.rbegin(); it != bars.rend(); ++it) {
            const std::string at = stamp(interval, it->time);
            if (it->time > now || (!before.empty() && *parse_iso8601_ms(at) > *parse_iso8601_ms(before))) continue;
            if (out["candles"].size() == 200) {
                out["nextBefore"] = out["candles"].back()["timestamp"];
                break;
            }
            out["candles"].push_back({{"timestamp", at},
                                      {"openPrice", std::to_string(it->open)},
                                      {"highPrice", std::to_string(it->high)},
                                      {"lowPrice", std::to_string(it->low)},
                                      {"closePrice", std::to_string(it->close)},
                                      {"volume", std::to_string(it->volume)},
                                      {"currency", "USD"}});
        }
        return out;
    }

    void add_minutes(int64_t from, int count, double price) {
        for (int i = 0; i < count; ++i) bars.push_back(bar(from + i * kMinute, price + (i % 50) * 0.1));
        now = bars.back().time + 30;  // the last one is still in progress
    }

    // What a split or dividend does to everything before `time`.
    void adjust_before(int64_t time, double factor) {
        for (Candle& c : bars) {
            if (c.time >= time) continue;
            c.open *= factor;
            c.high *= factor;
            c.low *= factor;
            c.close *= factor;
        }
    }
};

struct World {
    TempFile file;
    FakeToss toss;
    std::map<std::string, int64_t> credentials{{kAlice.user, 1}, {kBob.user, 1}};
    CandleCache cache;
    CandleHistory history;
    std::function<void()> meanwhile;  // runs once, while the next request is under way

    explicit World(HistoryLimits limits = {}, CacheLimits cache_limits = {})
        : cache(file.path, current(), cache_limits), history(cache, limits, [this] {
              if (meanwhile) std::exchange(meanwhile, nullptr)();
              return toss.now * 1000;
          }) {}

    CandleCache::CurrentCredentials current() {
        return [this](const std::string& user) -> std::optional<int64_t> {
            const auto it = credentials.find(user);
            return it == credentials.end() ? std::nullopt : std::optional<int64_t>(it->second);
        };
    }

    int64_t stored_bars(const std::string& user) {
        Database db(file.path);
        Statement st(db, "SELECT count(*) FROM bars WHERE owner = (SELECT id FROM owners WHERE user = ?)");
        st.bind_all(user);
        return st.step() ? st.int64(0) : -1;
    }

    CandlePage load(std::size_t count, std::optional<int64_t> before = std::nullopt, const std::string& interval = "1m",
                    const std::string& symbol = "TQQQ", const CacheOwner& owner = kAlice) {
        return history.load({symbol, interval, before, count}, of(owner),
                            [this](const std::string& iv, const std::string& b) { return toss.page(iv, b); });
    }

    // Everything there is, page by page, the way the chart does it.
    std::vector<Candle> walk(std::size_t count, const std::string& interval = "1m", const CacheOwner& owner = kAlice) {
        CandlePage page = load(count, std::nullopt, interval, "TQQQ", owner);
        std::vector<Candle> all = page.candles;
        for (int i = 0; page.more && i < 1000; ++i) {
            page = load(count, all.front().time, interval, "TQQQ", owner);
            CHECK(!page.candles.empty() || !page.more);
            all.insert(all.begin(), page.candles.begin(), page.candles.end());
        }
        CHECK(!page.more);
        return all;
    }
};

std::vector<Candle> merged(const std::vector<Candle>& bars, int64_t bucket) {
    std::map<int64_t, Candle> out;
    for (const Candle& c : bars) {
        const int64_t start = c.time - c.time % bucket;
        const auto [it, added] = out.emplace(start, c);
        Candle& m = it->second;
        m.time = start;
        if (added) continue;
        m.high = std::max(m.high, c.high);
        m.low = std::min(m.low, c.low);
        m.close = c.close;
        m.volume += c.volume;
    }
    std::vector<Candle> list;
    for (const auto& [time, c] : out) list.push_back(c);
    return list;
}

bool equal(const std::vector<Candle>& a, const std::vector<Candle>& b) {
    const auto near = [](double x, double y) { return std::fabs(x - y) < 1e-5; };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](const Candle& x, const Candle& y) {
        return x.time == y.time && near(x.open, y.open) && near(x.high, y.high) && near(x.low, y.low) &&
               near(x.close, y.close) && near(x.volume, y.volume);
    });
}

std::vector<Candle> before(const std::vector<Candle>& bars, int64_t time) {
    std::vector<Candle> out;
    for (const Candle& c : bars) {
        if (c.time < time) out.push_back(c);
    }
    return out;
}

// Makes every write to a cache file fail while reading goes on, as on a full disk.
void deny_writes(const std::string& path, bool deny = true) {
    Database db(path);
    for (const std::string table : {"bars", "runs", "revisions"}) {
        for (const std::string op : {"INSERT", "UPDATE", "DELETE"}) {
            const std::string name = "deny_" + table + "_" + op;
            db.exec(deny ? "CREATE TRIGGER " + name + " BEFORE " + op + " ON " + table +
                               " BEGIN SELECT RAISE(ABORT, 'disk full'); END"
                         : "DROP TRIGGER " + name);
        }
    }
}

// About 3000 minutes with single missing minutes and a weekend in the middle.
void add_two_weeks(FakeToss& toss) {
    toss.add_minutes(kMonday - 3 * kDay, 1500, 50);
    toss.add_minutes(kMonday, 1500, 60);
    std::erase_if(toss.bars, [](const Candle& c) { return (c.time / kMinute) % 7 == 3; });
}

}  // namespace

TEST_CASE("walking back returns every bar once, in order, and stops at the first one") {
    for (const auto& [interval, bucket] : std::map<std::string, int64_t>{{"1m", 60}, {"5m", 300}, {"1h", 3600}}) {
        for (const std::size_t count : {7, 150, 333}) {
            World w;
            add_two_weeks(w.toss);
            const std::vector<Candle> expected = merged(w.toss.bars, bucket);
            CHECK(equal(w.walk(count, interval), expected));
            CHECK(equal(w.walk(count, interval), expected));  // now mostly from the cache
        }
    }
}

TEST_CASE("daily bars are paged by trading date") {
    World w;
    const int64_t today = kMonday - kMonday % kDay;
    for (int i = 700; i >= 0; --i) w.toss.bars.push_back(bar(today - i * kDay, 40 + i % 30));
    CHECK(equal(w.walk(260, "1d"), w.toss.bars));
    CHECK(equal(w.walk(260, "1d"), w.toss.bars));
}

TEST_CASE("a page never starts in the middle of an unfinished older bar") {
    HistoryLimits one_request;
    one_request.max_requests = 1;
    World w(one_request);
    add_two_weeks(w.toss);
    const CandlePage page = w.load(100, std::nullopt, "1h");
    const std::vector<Candle> expected = merged(w.toss.bars, kHour);
    CHECK(page.more && page.candles.size() >= 2 && page.candles.size() < 100);
    CHECK(equal(page.candles, {expected.end() - static_cast<std::ptrdiff_t>(page.candles.size()), expected.end()}));
}

TEST_CASE("received bars survive a restart") {
    World w;
    add_two_weeks(w.toss);
    w.walk(500);
    CandleCache reopened(w.file.path, w.current());
    CandleHistory after_restart(reopened, {}, [&w] { return w.toss.now * 1000; });
    const int64_t until = kMonday + 300 * kMinute;
    const auto no_toss = [](const std::string&, const std::string&) -> json {
        throw ApiError(500, "asked-toss", "the bars are in the file");
    };
    const CandlePage page = after_restart.load({"TQQQ", "1m", until, 5000}, of(kAlice), no_toss);
    CHECK(equal(page.candles, before(w.toss.bars, until)));
    CHECK(!page.more);
}

TEST_CASE("users share neither bars nor comparisons nor revisions") {
    World w;
    w.toss.add_minutes(kMonday, 1200, 50);
    w.walk(400);
    const int64_t until = kMonday + 900 * kMinute;
    const BarSeries alice{kAlice, "TQQQ", "1m"};
    const BarSeries bob{kBob, "TQQQ", "1m"};
    CHECK(!w.cache.read(bob, until, 10, 0, 0).has_value());
    int requests = w.toss.requests;
    CHECK(equal(w.walk(400, "1m", kBob), w.toss.bars));
    CHECK(w.toss.requests > requests);

    // Comparing Alice's with Toss says nothing about Bob's.
    w.toss.now += 2 * kHour;
    w.load(100, until);
    const int64_t an_hour_ago = (w.toss.now - kHour) * 1000;
    CHECK(!w.cache.read(alice, until, 10, an_hour_ago, 0)->recheck.has_value());
    CHECK(w.cache.read(bob, until, 10, an_hour_ago, 0)->recheck.has_value());

    // Each finds the split on their own, and dropping one's bars leaves the other's.
    const int64_t split = w.toss.bars.back().time + 3 * kHour;
    w.toss.adjust_before(split, 0.5);
    w.toss.add_minutes(split, 60, 25);
    CHECK(equal(w.walk(400, "1m", kBob), w.toss.bars));
    CHECK(w.cache.revision(kBob, "TQQQ") != 0);
    CHECK(w.cache.revision(kAlice, "TQQQ") == 0);
    CHECK(w.cache.read(alice, until, 10, 0, 0)->bars.size() == 10);
    CHECK(equal(w.walk(400), w.toss.bars));
    CHECK(w.cache.revision(kAlice, "TQQQ") != 0);
}

TEST_CASE("stored bars go with the credentials they were received with") {
    World w;
    w.toss.add_minutes(kMonday, 600, 50);
    w.walk(200);
    w.walk(200, "1m", kBob);
    const int64_t bobs = w.stored_bars(kBob.user);
    CHECK(bobs > 500 && w.stored_bars(kAlice.user) == bobs);

    const CacheOwner renewed{kAlice.user, 2};
    w.credentials[kAlice.user] = renewed.credentials;
    const int64_t until = kMonday + 400 * kMinute;
    CHECK(!w.cache.read({renewed, "TQQQ", "1m"}, until, 10, 0, 0).has_value());
    w.cache.forget(kAlice.user);
    CHECK(w.stored_bars(kAlice.user) == 0);
    // A request that began with the former ones is answered but leaves nothing behind.
    CHECK(equal(w.load(300, until).candles, {w.toss.bars.begin() + 100, w.toss.bars.begin() + 400}));
    CHECK(w.stored_bars(kAlice.user) == 0);
    CHECK(equal(w.walk(200, "1m", renewed), w.toss.bars));
    CHECK(w.stored_bars(kAlice.user) == bobs);

    // Deleted while another version of the server was running, which knows nothing of this file.
    w.credentials.erase(kAlice.user);
    const CandleCache reopened(w.file.path, w.current());
    CHECK(w.stored_bars(kAlice.user) == 0);
    CHECK(w.stored_bars(kBob.user) == bobs);
}

TEST_CASE("bars in progress or just finished are not kept as final") {
    World w;
    w.toss.add_minutes(kMonday, 300, 50);
    w.load(50);
    Candle& current = w.toss.bars.back();
    Candle& five_minutes_ago = w.toss.bars[w.toss.bars.size() - 6];
    current.close = 77;
    five_minutes_ago.close = 78;
    five_minutes_ago.high = 79;
    CandlePage page = w.load(50);
    CHECK(equal({page.candles.back()}, {current}));
    CHECK(equal({page.candles[page.candles.size() - 6]}, {five_minutes_ago}));
    CHECK(page.revision == 0);  // not taken for an adjustment

    five_minutes_ago.close = 78.5;
    page = w.load(3, five_minutes_ago.time + kMinute);
    CHECK(equal({page.candles.back()}, {five_minutes_ago}));

    // A quarter of an hour later the same bars are final.
    w.toss.now += 15 * kMinute;
    w.load(50);
    const int requests = w.toss.requests;
    page = w.load(3, five_minutes_ago.time + kMinute);
    CHECK(equal({page.candles.back()}, {five_minutes_ago}));
    CHECK(w.toss.requests == requests);
}

TEST_CASE("a stretch without trades is known, a stretch never received is asked for") {
    World w;
    w.toss.add_minutes(kMonday - 3 * kDay, 500, 50);  // Friday
    w.toss.now += kHour;
    w.load(150);
    w.toss.add_minutes(kMonday, 1000, 60);
    const CandlePage latest = w.load(150);
    // Between the two pages lie most of Monday, not received yet, and the weekend, in which nothing was traded.
    const int64_t until = latest.candles.front().time;
    const std::vector<Candle> expected = before(w.toss.bars, until);
    CHECK(equal(w.load(5000, until).candles, expected));
    const int requests = w.toss.requests;
    CHECK(equal(w.load(5000, until).candles, expected));
    CHECK(w.toss.requests == requests);
}

TEST_CASE("a split drops the stored bars and all of them are received again") {
    World w;
    w.toss.add_minutes(kMonday, 1200, 50);
    w.walk(400);
    const int64_t split = w.toss.bars.back().time + kHour;
    w.toss.adjust_before(split, 0.5);
    w.toss.add_minutes(split, 60, 25);
    const CandlePage page = w.load(400);
    CHECK(page.revision != 0);
    CHECK(equal(page.candles, {w.toss.bars.end() - 400, w.toss.bars.end()}));
    CHECK(equal(w.walk(400), w.toss.bars));
    CHECK(w.load(10).revision == page.revision);
}

TEST_CASE("a split does not mix with stored bars that cannot be dropped") {
    World w;
    w.toss.add_minutes(kMonday, 1200, 50);
    w.walk(400);
    deny_writes(w.file.path);
    const int64_t split = w.toss.bars.back().time + kHour;
    w.toss.adjust_before(split, 0.5);
    w.toss.add_minutes(split, 60, 25);
    const CandlePage latest = w.load(400);
    CHECK(equal(latest.candles, {w.toss.bars.end() - 400, w.toss.bars.end()}));
    CHECK(latest.revision != 0);
    // Nor do later pages, and all of them fit together.
    const CandlePage older = w.load(400, latest.candles.front().time);
    CHECK(equal(older.candles, {w.toss.bars.end() - 800, w.toss.bars.end() - 400}));
    CHECK(older.revision == latest.revision);

    deny_writes(w.file.path, false);
    CHECK(equal(w.walk(400), w.toss.bars));
    CHECK(w.load(10).revision == latest.revision);
    const int requests = w.toss.requests;
    CHECK(equal(w.load(400, split).candles, {w.toss.bars.begin() + 800, w.toss.bars.begin() + 1200}));
    CHECK(w.toss.requests == requests);  // stored again
}

TEST_CASE("bars of an adjustment that another request finds meanwhile do not pass for the old revision") {
    World w;
    w.toss.add_minutes(kMonday, 1200, 50);
    w.walk(400);
    const int64_t split = w.toss.bars.back().time + kHour;
    w.toss.adjust_before(split, 0.5);
    w.toss.add_minutes(split, 60, 25);
    w.meanwhile = [&w] { w.walk(400); };
    const CandlePage page = w.load(100, split);
    CHECK(equal(page.candles, {w.toss.bars.begin() + 1100, w.toss.bars.begin() + 1200}));
    CHECK(page.revision != 0);
    CHECK(page.revision == w.load(1).revision);
}

TEST_CASE("an adjustment hidden behind newer bars is found by the hourly comparison") {
    World w;
    w.toss.add_minutes(kMonday, 1200, 50);
    w.walk(400);
    // Toss publishes the first bars after the split before it adjusts the old ones.
    const int64_t split = w.toss.bars.back().time + kHour;
    w.toss.add_minutes(split, 600, 25);
    w.walk(400);
    w.toss.adjust_before(split, 0.5);
    CHECK(w.load(100).revision == 0);  // the newest bars show nothing
    w.toss.now += 2 * kHour;
    const CandlePage page = w.load(400, split);
    CHECK(page.revision != 0);
    CHECK(equal(page.candles, {w.toss.bars.begin() + 800, w.toss.bars.begin() + 1200}));
}

TEST_CASE("a small dividend found in the daily bars also drops the minute bars of that symbol only") {
    World w;
    w.toss.add_minutes(kMonday, 300, 50);
    const std::vector<Candle> minutes = w.toss.bars;
    w.load(300);
    w.load(300, std::nullopt, "1m", "QQQ");
    w.toss.bars.clear();
    const int64_t today = kMonday - kMonday % kDay;
    for (int i = 100; i >= 0; --i) w.toss.bars.push_back(bar(today - i * kDay, 50));
    w.load(100, std::nullopt, "1d");
    w.toss.adjust_before(today - 2 * kDay, 0.998);
    CHECK(w.load(100, std::nullopt, "1d").revision != 0);
    const int64_t revision = w.cache.revision(kAlice, "TQQQ");
    CHECK(!w.cache.read({kAlice, "TQQQ", "1m"}, minutes[250].time, 10, 0, revision).has_value());
    CHECK(w.cache.read({kAlice, "QQQ", "1m"}, minutes[250].time, 10, 0, 0)->bars.size() == 10);
}

TEST_CASE("a corrected volume replaces the stored one without dropping anything") {
    World w;
    w.toss.add_minutes(kMonday, 500, 50);
    w.walk(400);
    w.toss.bars[400].volume = 12345;
    CHECK(w.load(300).revision == 0);
    CHECK(equal(w.load(1, w.toss.bars[401].time).candles, {w.toss.bars[400]}));
}

TEST_CASE("bars that Toss does not keep any longer are not served from the cache") {
    World w;
    w.toss.add_minutes(kMonday, 2000, 50);
    w.walk(200);
    w.toss.bars.erase(w.toss.bars.begin(), w.toss.bars.begin() + 900);
    w.toss.now += 2 * kHour;
    CHECK(equal(w.walk(200), w.toss.bars));
}

TEST_CASE("symbols do not share bars") {
    World w;
    w.toss.add_minutes(kMonday, 300, 50);
    w.load(300);
    w.toss.adjust_before(w.toss.now + kDay, 8);  // the same minutes, as QQQ
    const CandlePage qqq = w.load(300, std::nullopt, "1m", "QQQ");
    CHECK(qqq.revision == 0);
    CHECK(equal(qqq.candles, w.toss.bars));
}

TEST_CASE("without a usable file the history still works") {
    FakeToss toss;
    toss.add_minutes(kMonday, 700, 50);
    const auto fetch = [&toss](const std::string& iv, const std::string& b) { return toss.page(iv, b); };
    CandleCache cache("/nonexistent-directory/market.db", same_credentials);
    CandleHistory history(cache, {}, [&toss] { return toss.now * 1000; });
    const CandlePage latest = history.load({"TQQQ", "1m", std::nullopt, 500}, of(kAlice), fetch);
    CHECK(equal(latest.candles, {toss.bars.end() - 500, toss.bars.end()}));
    const CandlePage older = history.load({"TQQQ", "1m", latest.candles.front().time, 500}, of(kAlice), fetch);
    CHECK(equal(older.candles, {toss.bars.begin(), toss.bars.begin() + 200}));
    CHECK(!older.more);
}

TEST_CASE("a file that cannot grow any more does not stop the history") {
    CacheLimits tiny;
    tiny.max_bytes = 12 * 4096;
    World w({}, tiny);
    w.toss.add_minutes(kMonday, 3000, 50);
    CHECK(equal(w.walk(400), w.toss.bars));
    CHECK(equal(w.walk(400), w.toss.bars));
}

TEST_CASE("a damaged file is replaced") {
    TempFile file;
    {
        std::ofstream out(file.path, std::ios::binary);
        for (int i = 0; i < 2000; ++i) out << "this is not a database ";
    }
    CandleCache cache(file.path, same_credentials);
    const BarSeries series{kAlice, "TQQQ", "1m"};
    CHECK(cache.store(series, {bar(kMonday, 50)}, kMonday + kMinute, false, 0, 1) == StoreResult::Done);
    const auto stored = cache.read(series, kMonday + 30, 10, 0, 0);
    CHECK(stored.has_value() && stored->bars.size() == 1);
}

TEST_CASE("another database is never overwritten, even when the path points to it") {
    TempFile file;
    {
        Store store(file.path);
        store.ensure_user("alice@example.com", 1);
        store.save_drawings("alice@example.com", "TQQQ", "{}", 5);
    }
    CandleCache cache(file.path, same_credentials);
    const BarSeries series{kAlice, "TQQQ", "1m"};
    CHECK(cache.store(series, {bar(kMonday, 50)}, kMonday + kMinute, false, 0, 1) == StoreResult::Failed);
    CHECK(!cache.read(series, kMonday + 30, 10, 0, 0).has_value());
    CHECK(Store(file.path).drawings("alice@example.com", "TQQQ").has_value());
}

TEST_CASE("one limit holds for the bars of all users together, and the longest series make room") {
    CacheLimits limits;
    limits.max_bytes = 120 * 4096;
    World w({}, limits);
    w.toss.add_minutes(kMonday, 6000, 50);
    CHECK(equal(w.walk(400), w.toss.bars));  // more than fits
    const int64_t before_bob = w.stored_bars(kAlice.user);
    CHECK(before_bob > 3000 && before_bob < 5500);

    w.load(1000, std::nullopt, "1m", "TQQQ", kBob);
    CHECK(w.stored_bars(kBob.user) > 950);  // all of them
    CHECK(w.stored_bars(kAlice.user) > 2000 && w.stored_bars(kAlice.user) < before_bob);
    const int64_t recent = w.toss.bars.back().time - kHour;
    CHECK(w.cache.read({kAlice, "TQQQ", "1m"}, recent, 10, 0, 0)->bars.size() == 10);  // the oldest went
    CHECK(std::filesystem::file_size(w.file.path) <= static_cast<std::uintmax_t>(limits.max_bytes));
    // No write failed: that would have changed the revision.
    CHECK(w.cache.revision(kAlice, "TQQQ") == 0 && w.cache.revision(kBob, "TQQQ") == 0);
    CHECK(equal(w.walk(400), w.toss.bars));  // those that went are received again
}

TEST_CASE("a failure in the middle shortens the page and the next request goes on from there") {
    World w;
    w.toss.add_minutes(kMonday, 1500, 50);
    w.toss.fail_from = 3;
    const CandlePage page = w.load(1000);
    CHECK(page.more);
    CHECK(page.candles.size() > 300 && page.candles.size() < 500);
    CHECK_API_ERROR(w.load(1000, page.candles.front().time), 502, "upstream-unavailable");
    w.toss.fail_from = 0;
    const CandlePage rest = w.load(2000, page.candles.front().time);
    CHECK(equal(rest.candles, before(w.toss.bars, page.candles.front().time)));
}

TEST_CASE("slow history requests cannot pile up") {
    for (const int waiting : {0, 1}) {
        HistoryLimits limits;
        limits.max_running = 1;
        limits.max_waiting = waiting;
        limits.max_wait = 50ms;
        World w(limits);
        w.toss.add_minutes(kMonday, 100, 50);
        std::promise<void> started;
        std::promise<void> release;
        std::thread slow([&] {
            w.history.load({"TQQQ", "1m", std::nullopt, 10}, of(kAlice), [&](const std::string& iv, const std::string& b) {
                started.set_value();
                release.get_future().wait();
                return w.toss.page(iv, b);
            });
        });
        started.get_future().wait();
        CHECK_API_ERROR(w.load(10), 503, "busy");
        release.set_value();
        slow.join();
        CHECK(w.load(10).candles.size() == 10);
    }
}

TEST_CASE("unknown intervals are refused") {
    World w;
    CHECK_API_ERROR(w.load(10, std::nullopt, "2m"), 400, "bad-request");
    CHECK(w.toss.requests == 0);
}

TEST_MAIN
