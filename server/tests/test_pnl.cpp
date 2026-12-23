#include <string>
#include <string_view>
#include <vector>

#include "stats/pnl.h"
#include "test_support.h"
#include "util/time.h"

using namespace tqtr;

namespace {

int64_t g_id = 0;

FillRecord fill(const std::string& side, double qty, double price, int64_t at, double commission = 0) {
    FillRecord f;
    f.id = ++g_id;
    f.order_id = "o" + std::to_string(f.id);
    f.symbol = "TQQQ";
    f.side = side;
    f.quantity = qty;
    f.price = price;
    f.amount = qty * price;
    f.commission = commission;
    f.filled_at = at;
    return f;
}

PnlReport replay(std::vector<FillRecord> fills) { return compute_pnl("TQQQ", std::move(fills)); }

nlohmann::json stats_of(const PnlReport& r, int64_t now, std::optional<int64_t> last_sync_at) {
    return build_stats(std::vector<PnlReport>{r}, now, last_sync_at);
}

int64_t ms(std::string_view iso) { return parse_iso8601_ms(iso).value(); }

constexpr int64_t kHour = 3600 * 1000;

}  // namespace

TEST_CASE("moving average cost: one trade per sell fill") {
    const PnlReport r = replay({
        fill("BUY", 10, 100, 1000),
        fill("BUY", 10, 110, 2000),
        fill("SELL", 5, 120, 3000),   // avg 105 -> +75
        fill("SELL", 15, 100, 4000),  // avg 105 -> -75
    });
    CHECK(r.trades.size() == 2);
    CHECK_NEAR(r.trades[0].pnl, 75, 1e-9);
    CHECK_NEAR(r.trades[0].average_cost, 105, 1e-9);
    CHECK_NEAR(r.trades[1].pnl, -75, 1e-9);
    CHECK_NEAR(r.position_quantity, 0, 1e-12);
    CHECK_NEAR(r.average_price, 0, 1e-12);
    CHECK_NEAR(r.unmatched_sell_quantity, 0, 1e-12);
}

TEST_CASE("average price is kept on sells and reset after flat") {
    const PnlReport r = replay({
        fill("BUY", 10, 50, 1),
        fill("SELL", 4, 60, 2),   // +40, avg stays 50
        fill("BUY", 6, 60, 3),    // (6*50 + 6*60)/12 = 55
        fill("SELL", 12, 55, 4),  // 0
        fill("BUY", 1, 70, 5),    // fresh position
    });
    CHECK(r.trades.size() == 2);
    CHECK_NEAR(r.trades[0].pnl, 40, 1e-9);
    CHECK_NEAR(r.trades[1].average_cost, 55, 1e-9);
    CHECK_NEAR(r.trades[1].pnl, 0, 1e-9);
    CHECK_NEAR(r.position_quantity, 1, 1e-12);
    CHECK_NEAR(r.average_price, 70, 1e-9);
}

TEST_CASE("fees: buy fees allocated per share, sell fees deducted") {
    const PnlReport r = replay({
        fill("BUY", 10, 100, 1, 1.0),
        fill("SELL", 5, 110, 2, 0.5),  // 5*10 - 5*0.1 - 0.5 = 49
        fill("SELL", 5, 90, 3, 0.5),   // 5*-10 - 0.5 - 0.5 = -51
    });
    CHECK(r.trades.size() == 2);
    CHECK_NEAR(r.trades[0].pnl, 49, 1e-9);
    CHECK_NEAR(r.trades[1].pnl, -51, 1e-9);
}

TEST_CASE("sells beyond recorded position are excluded and reported") {
    const PnlReport none = replay({fill("SELL", 5, 10, 1)});
    CHECK(none.trades.empty());
    CHECK_NEAR(none.unmatched_sell_quantity, 5, 1e-12);

    const PnlReport partial = replay({fill("BUY", 3, 10, 1), fill("SELL", 5, 12, 2, 1.0)});
    CHECK(partial.trades.size() == 1);
    CHECK_NEAR(partial.trades[0].quantity, 3, 1e-12);
    CHECK_NEAR(partial.trades[0].pnl, 3 * 2 - 1.0 * 3 / 5, 1e-9);
    CHECK_NEAR(partial.unmatched_sell_quantity, 2, 1e-12);
}

TEST_CASE("fills are replayed in time order regardless of input order") {
    const PnlReport r = replay({fill("SELL", 10, 120, 2000), fill("BUY", 10, 100, 1000)});
    CHECK(r.trades.size() == 1);
    CHECK_NEAR(r.trades[0].pnl, 200, 1e-9);
}

TEST_CASE("statistics: win rate, payoff ratio, extremes, KST day/month buckets") {
    // 2026-12-15T16:00:00Z == 2026-12-16 01:00 KST ; 2026-11-30T14:59:59Z == 2026-11-30 23:59:59 KST
    const int64_t dec16_kst = parse_iso8601_ms("2026-12-15T16:00:00Z").value();
    const int64_t nov30_kst = parse_iso8601_ms("2026-11-30T14:59:59Z").value();
    const PnlReport r = replay({
        fill("BUY", 20, 100, nov30_kst - 1000),
        fill("SELL", 5, 120, nov30_kst),       // +100
        fill("SELL", 5, 90, dec16_kst),        // -50
        fill("SELL", 5, 130, dec16_kst + 10),  // +150
    });
    auto s = stats_of(r, 123, std::nullopt);
    auto& all = s["periods"]["all"];
    CHECK(all["tradeCount"] == 3);
    CHECK(all["wins"] == 2);
    CHECK(all["losses"] == 1);
    CHECK_NEAR(all["winRate"].get<double>(), 2.0 / 3.0, 1e-9);
    CHECK_NEAR(all["totalRealized"].get<double>(), 200, 1e-9);
    CHECK_NEAR(all["avgWin"].get<double>(), 125, 1e-9);
    CHECK_NEAR(all["avgLoss"].get<double>(), -50, 1e-9);
    CHECK_NEAR(all["payoffRatio"].get<double>(), 2.5, 1e-9);
    CHECK_NEAR(all["maxWin"]["pnl"].get<double>(), 150, 1e-9);
    CHECK_NEAR(all["maxLoss"]["pnl"].get<double>(), -50, 1e-9);
    CHECK(s["daily"].size() == 2);
    CHECK(s["daily"][0]["date"] == "2026-11-30");
    CHECK(s["daily"][1]["date"] == "2026-12-16");
    CHECK_NEAR(s["daily"][1]["pnl"].get<double>(), 100, 1e-9);
    CHECK(s["monthly"].size() == 2);
    CHECK(s["monthly"][0]["month"] == "2026-11");
    CHECK(s["equityCurve"].size() == 3);
    CHECK_NEAR(s["equityCurve"][2]["cumulative"].get<double>(), 200, 1e-9);
    CHECK(s["trades"][0]["time"] == dec16_kst + 10);  // newest first
    CHECK(s["lastSyncAt"].is_null());
}

TEST_CASE("statistics with no trades") {
    auto s = stats_of(replay({}), 1, 5);
    CHECK(s["periods"].size() == 5);
    for (const char* period : {"1w", "1m", "3m", "ytd", "all"}) {
        auto& p = s["periods"][period];
        CHECK(p["tradeCount"] == 0);
        CHECK(p["winRate"].is_null());
        CHECK(p["payoffRatio"].is_null());
        CHECK(p.contains("maxDrawdown") && p["maxDrawdown"].is_null());
        CHECK(p.contains("avgHoldingMs") && p["avgHoldingMs"].is_null());
    }
    CHECK(s["lastSyncAt"] == 5);
}

TEST_CASE("periods start at 00:00 KST and include sells at the boundary") {
    // now = 2026-12-22 12:00 KST. All shares cost 100, so each 1-share sell earns price - 100.
    const PnlReport r = replay({
        fill("BUY", 100, 100, ms("2025-12-01T00:00:00Z")),
        fill("SELL", 1, 101, ms("2025-12-31T14:59:59.999Z")),  // 1 ms before this year
        fill("SELL", 1, 102, ms("2025-12-31T15:00:00Z")),      // 2026-01-01 00:00 KST
        fill("SELL", 1, 104, ms("2026-09-21T15:00:00Z")),      // 2026-09-22 00:00 KST
        fill("SELL", 1, 108, ms("2026-11-21T15:00:00Z")),      // 2026-11-22 00:00 KST
        fill("SELL", 1, 116, ms("2026-12-14T15:00:00Z")),      // 2026-12-15 00:00 KST
    });
    auto s = stats_of(r, ms("2026-12-22T03:00:00Z"), std::nullopt);
    auto& p = s["periods"];
    CHECK(p["1w"]["from"] == ms("2026-12-14T15:00:00Z"));
    CHECK(p["1m"]["from"] == ms("2026-11-21T15:00:00Z"));
    CHECK(p["3m"]["from"] == ms("2026-09-21T15:00:00Z"));
    CHECK(p["ytd"]["from"] == ms("2025-12-31T15:00:00Z"));
    CHECK(p["all"].contains("from") && p["all"]["from"].is_null());
    CHECK_NEAR(p["1w"]["totalRealized"].get<double>(), 16, 1e-9);
    CHECK_NEAR(p["1m"]["totalRealized"].get<double>(), 24, 1e-9);
    CHECK_NEAR(p["3m"]["totalRealized"].get<double>(), 28, 1e-9);
    CHECK_NEAR(p["ytd"]["totalRealized"].get<double>(), 30, 1e-9);
    CHECK_NEAR(p["all"]["totalRealized"].get<double>(), 31, 1e-9);
    CHECK(p["1w"]["tradeCount"] == 1);
    CHECK(p["ytd"]["tradeCount"] == 4);
}

TEST_CASE("period start: missing month day becomes the month end, year follows KST") {
    auto month_end = stats_of(replay({}), ms("2026-03-31T03:00:00Z"), std::nullopt);
    CHECK(month_end["periods"]["1m"]["from"] == ms("2026-02-27T15:00:00Z"));  // 2026-02-28 KST
    CHECK(month_end["periods"]["3m"]["from"] == ms("2025-12-30T15:00:00Z"));  // 2025-12-31 KST

    auto new_year = stats_of(replay({}), ms("2026-12-31T15:30:00Z"), std::nullopt);  // 2027-01-01 00:30 KST
    CHECK(new_year["periods"]["ytd"]["from"] == ms("2026-12-31T15:00:00Z"));
}

TEST_CASE("max drawdown: largest drop of the cumulative curve from its running peak") {
    const PnlReport r = replay({
        fill("BUY", 6, 1000, 1),
        fill("SELL", 1, 1100, 10),  // 100
        fill("SELL", 1, 970, 20),   // 70
        fill("SELL", 1, 960, 30),   // 30
        fill("SELL", 1, 1050, 40),  // 80: not a new peak
        fill("SELL", 1, 940, 50),   // 20: 80 below the peak
        fill("SELL", 1, 1200, 60),  // 220
    });
    auto s = stats_of(r, 1000, std::nullopt);
    auto& mdd = s["periods"]["all"]["maxDrawdown"];
    CHECK_NEAR(mdd["amount"].get<double>(), 80, 1e-9);
    CHECK(mdd["peakTime"] == 10);
    CHECK(mdd["troughTime"] == 50);
}

TEST_CASE("max drawdown: no drop is 0") {
    auto s = stats_of(replay({fill("BUY", 2, 100, 1), fill("SELL", 1, 110, 2), fill("SELL", 1, 100, 3)}), 10,
                         std::nullopt);
    auto& mdd = s["periods"]["all"]["maxDrawdown"];
    CHECK_NEAR(mdd["amount"].get<double>(), 0, 1e-12);
    CHECK(mdd.contains("peakTime") && mdd["peakTime"].is_null());
    CHECK(mdd.contains("troughTime") && mdd["troughTime"].is_null());
}

TEST_CASE("max drawdown: the curve restarts at 0 in each period") {
    const int64_t now = ms("2026-12-22T03:00:00Z");
    const int64_t old_peak = ms("2026-12-01T00:00:00Z");
    const int64_t loss = ms("2026-12-20T00:00:00Z");
    const PnlReport r = replay({
        fill("BUY", 4, 100, ms("2026-11-01T00:00:00Z")),
        fill("SELL", 1, 200, old_peak),    // +100, outside 1w
        fill("SELL", 1, 60, old_peak + 1),  // -40, outside 1w
        fill("SELL", 1, 70, loss),          // -30
        fill("SELL", 1, 100, loss + 1),     // 0
    });
    auto s = stats_of(r, now, std::nullopt);
    auto& week = s["periods"]["1w"]["maxDrawdown"];
    CHECK_NEAR(week["amount"].get<double>(), 30, 1e-9);
    CHECK(week.contains("peakTime") && week["peakTime"].is_null());  // peak is the period start itself
    CHECK(week["troughTime"] == loss);
    auto& all = s["periods"]["all"]["maxDrawdown"];
    CHECK_NEAR(all["amount"].get<double>(), 70, 1e-9);
    CHECK(all["peakTime"] == old_peak);
    CHECK(all["troughTime"] == loss);
}

TEST_CASE("average holding time: purchase time is averaged like the price, sells weighted by quantity") {
    const int64_t t0 = ms("2026-12-01T00:00:00Z");
    auto s = stats_of(replay({
                             fill("BUY", 10, 100, t0),
                             fill("BUY", 30, 100, t0 + 4 * kHour),   // average purchase time: t0 + 3h
                             fill("SELL", 10, 110, t0 + 10 * kHour),  // 7h
                             fill("SELL", 30, 110, t0 + 13 * kHour),  // 10h, flat
                             fill("BUY", 40, 100, t0 + 20 * kHour),
                             fill("SELL", 40, 110, t0 + 21 * kHour),  // 1h: starts over after flat
                         }),
                         t0 + 30 * kHour, std::nullopt);
    // (10*7h + 30*10h + 40*1h) / 80
    CHECK_NEAR(s["periods"]["all"]["avgHoldingMs"].get<double>(), 5.125 * kHour, 1.0);
}

TEST_CASE("average holding time ignores shares sold beyond the recorded position") {
    const int64_t t0 = ms("2026-12-01T00:00:00Z");
    auto s = stats_of(replay({
                             fill("BUY", 3, 100, t0),
                             fill("SELL", 5, 110, t0 + 2 * kHour),  // 3 matched
                             fill("BUY", 1, 100, t0 + 3 * kHour),
                             fill("SELL", 1, 110, t0 + 9 * kHour),
                         }),
                         t0 + 30 * kHour, std::nullopt);
    CHECK_NEAR(s["periods"]["all"]["avgHoldingMs"].get<double>(), (3.0 * 2 + 1.0 * 6) / 4 * kHour, 1.0);
}

// ---- several symbols ------------------------------------------------------------------------------

TEST_CASE("the total adds up symbols that keep their own average price and position") {
    const PnlReport tqqq = compute_pnl("TQQQ", {
                                                   fill("BUY", 10, 50, 1000),
                                                   fill("SELL", 4, 60, 4000),  // +40
                                                   fill("SELL", 6, 45, 6000),  // -30
                                               });
    const PnlReport qqq = compute_pnl("QQQ", {
                                                 fill("BUY", 2, 600, 2000),
                                                 fill("SELL", 1, 580, 5000),  // -20
                                             });
    const PnlReport sqqq = compute_pnl("SQQQ", {fill("SELL", 3, 15, 3000)});  // bought before the history starts
    const auto s = build_stats({tqqq, qqq, sqqq}, 10000, std::nullopt);
    const auto& all = s["periods"]["all"];
    CHECK(all["tradeCount"] == 3 && all["wins"] == 1 && all["losses"] == 2);
    CHECK_NEAR(all["totalRealized"].get<double>(), -10, 1e-9);

    // Trades are in time order whatever their symbol, so the curve is +40, +20, -10.
    CHECK(s["equityCurve"].size() == 3);
    CHECK_NEAR(s["equityCurve"][1]["cumulative"].get<double>(), 20, 1e-9);
    CHECK_NEAR(all["maxDrawdown"]["amount"].get<double>(), 50, 1e-9);
    CHECK(all["maxDrawdown"]["peakTime"] == 4000 && all["maxDrawdown"]["troughTime"] == 6000);
    CHECK(s["trades"][0]["symbol"] == "TQQQ" && s["trades"][1]["symbol"] == "QQQ" && s["trades"][2]["symbol"] == "TQQQ");
    CHECK_NEAR(s["trades"][1]["averageCost"].get<double>(), 600, 1e-9);

    CHECK(s["positions"].size() == 3);
    CHECK(s["positions"][0]["symbol"] == "TQQQ" && s["positions"][0]["quantity"] == 0);
    CHECK(s["positions"][1]["symbol"] == "QQQ" && s["positions"][1]["quantity"] == 1);
    CHECK_NEAR(s["positions"][1]["averagePrice"].get<double>(), 600, 1e-9);
    CHECK(s["positions"][2]["symbol"] == "SQQQ" && s["positions"][2]["unmatchedSellQuantity"] == 3);
    // Only a single symbol has one position.
    CHECK(!s.contains("position") && !s.contains("unmatchedSellQuantity"));
    const auto one = build_stats(std::vector<PnlReport>{qqq}, 10000, std::nullopt);
    CHECK(one["position"]["quantity"] == 1 && one["unmatchedSellQuantity"] == 0);
}

TEST_CASE("average holding time of several symbols counts each by the cost of what it sold") {
    const int64_t t0 = ms("2026-12-01T00:00:00Z");
    const PnlReport sqqq = compute_pnl("SQQQ", {fill("BUY", 100, 15, t0), fill("SELL", 100, 16, t0 + 2 * kHour)});
    const PnlReport qqq = compute_pnl("QQQ", {fill("BUY", 10, 600, t0), fill("SELL", 10, 610, t0 + 12 * kHour)});
    const auto both = build_stats({sqqq, qqq}, t0 + 30 * kHour, std::nullopt);
    // $1,500 for 2 h and $6,000 for 12 h. By shares it would be 2.9 h.
    CHECK_NEAR(both["periods"]["all"]["avgHoldingMs"].get<double>(), 10.0 * kHour, 1.0);
    // With trades in one symbol only, the total is that symbol's average.
    const auto alone = build_stats({sqqq, compute_pnl("QQQ", {})}, t0 + 30 * kHour, std::nullopt);
    CHECK_NEAR(alone["periods"]["all"]["avgHoldingMs"].get<double>(), 2.0 * kHour, 1.0);
}

TEST_MAIN
