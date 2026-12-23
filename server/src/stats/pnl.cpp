#include "stats/pnl.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <span>
#include <string_view>

#include "util/time.h"

namespace tqtr {
namespace {

constexpr double kEps = 1e-9;

nlohmann::json trade_json(const TradeResult& t) {
    return {{"time", t.time},   {"orderId", t.order_id},         {"symbol", t.symbol}, {"quantity", t.quantity},
            {"price", t.price}, {"averageCost", t.average_cost}, {"pnl", t.pnl}};
}

template <typename T>
nlohmann::json opt(const std::optional<T>& v) {
    return v ? nlohmann::json(*v) : nlohmann::json(nullptr);
}

// Holding times of the shares sold. Within a symbol every share counts the same. Between symbols a share says little (one
// QQQ costs as much as dozens of SQQQ), so each symbol's average counts by what its shares had cost.
class HoldingTime {
public:
    void add(const TradeResult& t) {
        Sold& s = sold_[t.symbol];
        s.shares += t.quantity;
        s.share_ms += t.quantity * t.holding_ms;
        s.cost += t.quantity * t.average_cost;
    }
    double average_ms() const {
        double cost = 0, cost_ms = 0;
        for (const auto& [symbol, s] : sold_) {
            cost += s.cost;
            cost_ms += s.cost * (s.share_ms / s.shares);
        }
        return cost_ms / cost;
    }

private:
    struct Sold {
        double shares = 0;
        double share_ms = 0;
        double cost = 0;
    };
    std::map<std::string_view, Sold> sold_;
};

// Statistics of the trades closed since `from` (null = all time). `trades` is chronological.
nlohmann::json period_json(std::span<const TradeResult> trades, std::optional<int64_t> from) {
    int wins = 0, losses = 0;
    double total = 0, win_sum = 0, loss_sum = 0;
    HoldingTime holding;
    const TradeResult* max_win = nullptr;
    const TradeResult* max_loss = nullptr;
    // The cumulative curve starts at 0 at the period start, so losing from the start is a drawdown too.
    double peak = 0, drawdown = 0;
    std::optional<int64_t> peak_time, drawdown_peak_time, drawdown_trough_time;

    for (const TradeResult& t : trades) {
        total += t.pnl;
        if (t.pnl > kEps) {
            ++wins;
            win_sum += t.pnl;
            if (!max_win || t.pnl > max_win->pnl) max_win = &t;
        } else if (t.pnl < -kEps) {
            ++losses;
            loss_sum += t.pnl;
            if (!max_loss || t.pnl < max_loss->pnl) max_loss = &t;
        }
        holding.add(t);
        if (total > peak) {
            peak = total;
            peak_time = t.time;
        } else if (peak - total > drawdown + kEps) {
            drawdown = peak - total;
            drawdown_peak_time = peak_time;
            drawdown_trough_time = t.time;
        }
    }

    const int count = static_cast<int>(trades.size());
    const std::optional<double> avg_win = wins ? std::optional<double>(win_sum / wins) : std::nullopt;
    const std::optional<double> avg_loss = losses ? std::optional<double>(loss_sum / losses) : std::nullopt;
    std::optional<double> payoff;
    if (avg_win && avg_loss && *avg_loss < 0) payoff = *avg_win / -*avg_loss;
    nlohmann::json max_drawdown = nullptr;
    if (count) {
        max_drawdown = {{"amount", drawdown},
                        {"peakTime", opt(drawdown_peak_time)},
                        {"troughTime", opt(drawdown_trough_time)}};
    }

    return {{"from", opt(from)},
            {"tradeCount", count},
            {"wins", wins},
            {"losses", losses},
            {"winRate", count ? nlohmann::json(static_cast<double>(wins) / count) : nlohmann::json(nullptr)},
            {"totalRealized", total},
            {"avgWin", opt(avg_win)},
            {"avgLoss", opt(avg_loss)},
            {"payoffRatio", opt(payoff)},
            {"maxWin", max_win ? trade_json(*max_win) : nlohmann::json(nullptr)},
            {"maxLoss", max_loss ? trade_json(*max_loss) : nlohmann::json(nullptr)},
            {"maxDrawdown", max_drawdown},
            {"avgHoldingMs", count ? nlohmann::json(std::llround(holding.average_ms())) : nlohmann::json(nullptr)}};
}

nlohmann::json periods_json(const std::vector<TradeResult>& trades, int64_t now_ms) {
    namespace chr = std::chrono;
    const chr::year_month_day today{
        chr::floor<chr::days>(chr::sys_time<chr::milliseconds>{chr::milliseconds{now_ms + kKstOffsetMs}})};
    // The same day `n` months ago, or that month's last day when it is shorter.
    const auto months_ago = [&](int n) {
        const chr::year_month_day d = today - chr::months{n};
        return d.ok() ? d : chr::year_month_day{d.year() / d.month() / chr::last};
    };
    const auto since = [&](const chr::year_month_day& day) {
        const int64_t from =
            chr::sys_time<chr::milliseconds>{chr::sys_days{day}}.time_since_epoch().count() - kKstOffsetMs;
        const auto first = std::lower_bound(trades.begin(), trades.end(), from,
                                            [](const TradeResult& t, int64_t ms) { return t.time < ms; });
        return period_json({first, trades.end()}, from);
    };
    return {{"1w", since(chr::sys_days{today} - chr::days{7})},
            {"1m", since(months_ago(1))},
            {"3m", since(months_ago(3))},
            {"ytd", since(today.year() / chr::January / 1)},
            {"all", period_json(trades, std::nullopt)}};
}

}  // namespace

PnlReport compute_pnl(const std::string& symbol, std::vector<FillRecord> fills) {
    std::stable_sort(fills.begin(), fills.end(), [](const FillRecord& a, const FillRecord& b) {
        return a.filled_at != b.filled_at ? a.filled_at < b.filled_at : a.id < b.id;
    });
    PnlReport r;
    r.symbol = symbol;
    double qty = 0;
    double avg = 0;            // average price per share, fees excluded
    double fee_per_share = 0;  // average buy fees per held share
    double bought_at = 0;      // average purchase time (epoch ms) of the held shares
    for (const FillRecord& f : fills) {
        if (f.quantity <= kEps) continue;
        const double fees = f.commission + f.tax;
        if (f.side == "BUY") {
            const double new_qty = qty + f.quantity;
            avg = (avg * qty + f.price * f.quantity) / new_qty;
            fee_per_share = (fee_per_share * qty + fees) / new_qty;
            bought_at += (static_cast<double>(f.filled_at) - bought_at) * (f.quantity / new_qty);
            qty = new_qty;
        } else if (f.side == "SELL") {
            const double matched = std::min(f.quantity, qty);
            r.unmatched_sell_quantity += f.quantity - matched;
            if (matched <= kEps) continue;
            TradeResult t;
            t.time = f.filled_at;
            t.order_id = f.order_id;
            t.symbol = symbol;
            t.quantity = matched;
            t.price = f.price;
            t.average_cost = avg;
            t.pnl = matched * (f.price - avg) - matched * fee_per_share - fees * (matched / f.quantity);
            t.holding_ms = static_cast<double>(f.filled_at) - bought_at;
            r.trades.push_back(std::move(t));
            qty -= matched;
            if (qty <= kEps) {
                qty = 0;
                avg = 0;
                fee_per_share = 0;
                bought_at = 0;
            }
        }
    }
    r.position_quantity = qty;
    r.average_price = avg;
    return r;
}

nlohmann::json build_stats(const std::vector<PnlReport>& reports, int64_t now_ms, std::optional<int64_t> last_sync_at) {
    std::vector<TradeResult> merged;
    if (reports.size() != 1) {
        for (const PnlReport& r : reports) merged.insert(merged.end(), r.trades.begin(), r.trades.end());
        std::stable_sort(merged.begin(), merged.end(),
                         [](const TradeResult& a, const TradeResult& b) { return a.time < b.time; });
    }
    const std::vector<TradeResult>& trades = reports.size() == 1 ? reports.front().trades : merged;

    double total = 0;
    std::map<std::string, std::pair<double, int>> daily, monthly;
    nlohmann::json curve = nlohmann::json::array();

    for (const TradeResult& t : trades) {
        total += t.pnl;
        auto& d = daily[kst_date(t.time)];
        d.first += t.pnl;
        d.second += 1;
        auto& m = monthly[kst_month(t.time)];
        m.first += t.pnl;
        m.second += 1;
        curve.push_back({{"time", t.time}, {"cumulative", total}});
    }

    nlohmann::json daily_json = nlohmann::json::array();
    for (const auto& [date, v] : daily) daily_json.push_back({{"date", date}, {"pnl", v.first}, {"trades", v.second}});
    nlohmann::json monthly_json = nlohmann::json::array();
    for (const auto& [month, v] : monthly) {
        monthly_json.push_back({{"month", month}, {"pnl", v.first}, {"trades", v.second}});
    }
    nlohmann::json recent = nlohmann::json::array();
    for (auto it = trades.rbegin(); it != trades.rend() && recent.size() < 200; ++it) {
        recent.push_back(trade_json(*it));
    }
    nlohmann::json positions = nlohmann::json::array();
    for (const PnlReport& r : reports) {
        positions.push_back({{"symbol", r.symbol},
                             {"quantity", r.position_quantity},
                             {"averagePrice", r.average_price},
                             {"unmatchedSellQuantity", r.unmatched_sell_quantity}});
    }

    nlohmann::json stats = {
        {"asOf", now_ms},
        {"lastSyncAt", last_sync_at ? nlohmann::json(*last_sync_at) : nlohmann::json(nullptr)},
        {"currency", "USD"},
        {"basis", "moving-average"},
        {"periods", periods_json(trades, now_ms)},
        {"daily", daily_json},
        {"monthly", monthly_json},
        {"equityCurve", curve},
        {"trades", recent},
        {"positions", positions},
    };
    if (reports.size() == 1) {
        const PnlReport& r = reports.front();
        stats["position"] = {{"quantity", r.position_quantity}, {"averagePrice", r.average_price}};
        stats["unmatchedSellQuantity"] = r.unmatched_sell_quantity;
    }
    return stats;
}

}  // namespace tqtr
