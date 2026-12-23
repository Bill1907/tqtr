#include "toss/normalize.h"

#include <algorithm>
#include <string_view>

#include "market/symbols.h"
#include "util/text.h"
#include "util/time.h"

namespace tqtr {
namespace {

nlohmann::json opt_number(const std::optional<double>& v) { return v ? nlohmann::json(*v) : nlohmann::json(nullptr); }

nlohmann::json opt_time(const nlohmann::json& obj, const char* key) {
    const auto s = json_opt_str(obj, key);
    if (!s) return nullptr;
    const auto ms = parse_iso8601_ms(*s);
    return ms ? nlohmann::json(*ms) : nlohmann::json(nullptr);
}

const nlohmann::json& execution_of(const nlohmann::json& o) {
    static const nlohmann::json kEmpty = nlohmann::json::object();
    if (o.is_object() && o.contains("execution") && o["execution"].is_object()) return o["execution"];
    return kEmpty;
}

nlohmann::json levels(const nlohmann::json& data, const char* key) {
    nlohmann::json out = nlohmann::json::array();
    if (!data.is_object() || !data.contains(key) || !data[key].is_array()) return out;
    for (const auto& lv : data[key]) {
        out.push_back({{"price", json_num(lv, "price")}, {"volume", json_num(lv, "volume")}});
    }
    return out;
}

}  // namespace

nlohmann::json normalize_order(const nlohmann::json& o) {
    const auto& ex = execution_of(o);
    const auto client_id = json_opt_str(o, "clientOrderId");
    return {
        {"orderId", json_str(o, "orderId")},
        {"clientOrderId", client_id ? nlohmann::json(*client_id) : nlohmann::json(nullptr)},
        {"symbol", json_str(o, "symbol")},
        {"side", json_str(o, "side")},
        {"orderType", json_str(o, "orderType")},
        {"status", json_str(o, "status")},
        {"price", opt_number(json_opt_num(o, "price"))},
        {"quantity", json_num(o, "quantity")},
        {"filledQuantity", json_num(ex, "filledQuantity")},
        {"averageFilledPrice", opt_number(json_opt_num(ex, "averageFilledPrice"))},
        {"orderedAt", opt_time(o, "orderedAt").is_null() ? nlohmann::json(0) : opt_time(o, "orderedAt")},
        {"canceledAt", opt_time(o, "canceledAt")},
    };
}

OrderRecord order_record_from(const nlohmann::json& o) {
    const auto& ex = execution_of(o);
    OrderRecord r;
    r.order_id = json_str(o, "orderId");
    r.client_order_id = json_opt_str(o, "clientOrderId");
    r.symbol = json_str(o, "symbol");
    r.side = json_str(o, "side");
    r.order_type = json_str(o, "orderType");
    r.status = json_str(o, "status");
    r.price = json_opt_num(o, "price");
    r.quantity = json_num(o, "quantity");
    r.filled_quantity = json_num(ex, "filledQuantity");
    r.average_filled_price = json_opt_num(ex, "averageFilledPrice");
    const auto ordered = json_opt_str(o, "orderedAt");
    r.ordered_at = ordered ? parse_iso8601_ms(*ordered).value_or(0) : 0;
    return r;
}

std::optional<FillSnapshot> fill_snapshot_from(const nlohmann::json& o, int64_t fallback_time_ms,
                                               const std::string& source) {
    const auto& ex = execution_of(o);
    const double filled = json_num(ex, "filledQuantity");
    if (!(filled > 0)) return std::nullopt;
    FillSnapshot s;
    s.order_id = json_str(o, "orderId");
    s.symbol = json_str(o, "symbol");
    s.side = json_str(o, "side");
    if (s.order_id.empty() || (s.side != "BUY" && s.side != "SELL")) return std::nullopt;
    s.cum_quantity = filled;
    const auto amount = json_opt_num(ex, "filledAmount");
    const auto avg = json_opt_num(ex, "averageFilledPrice");
    if (amount && *amount > 0) {
        s.cum_amount = *amount;
        s.amount_exact = true;
    } else if (avg) {
        s.cum_amount = *avg * filled;
    } else {
        return std::nullopt;  // no price information at all
    }
    s.cum_commission = json_opt_num(ex, "commission");
    s.cum_tax = json_opt_num(ex, "tax");
    const auto filled_at = parse_iso8601_ms(json_str(ex, "filledAt"));  // absent in WS frames
    s.filled_at = filled_at.value_or(fallback_time_ms);
    s.filled_at_exact = filled_at.has_value();
    s.source = source;
    return s;
}

std::vector<Candle> parse_candles(const nlohmann::json& result, const std::string& interval) {
    std::vector<Candle> out;
    if (!result.is_object() || !result.contains("candles") || !result["candles"].is_array()) return out;
    out.reserve(result["candles"].size());
    for (const auto& c : result["candles"]) {
        const std::string ts = json_str(c, "timestamp");
        int64_t time_s = 0;
        if (interval == "1d") {
            const auto d = iso_date_epoch_s(ts);
            if (!d) continue;
            time_s = *d;
        } else {
            const auto ms = parse_iso8601_ms(ts);
            if (!ms) continue;
            time_s = *ms / 1000 - 60;  // Toss 1m timestamp is the bar END; charts use bar start
        }
        out.push_back({time_s, json_num(c, "openPrice"), json_num(c, "highPrice"), json_num(c, "lowPrice"),
                       json_num(c, "closePrice"), json_num(c, "volume")});
    }
    std::sort(out.begin(), out.end(), [](const Candle& a, const Candle& b) { return a.time < b.time; });
    out.erase(std::unique(out.begin(), out.end(), [](const Candle& a, const Candle& b) { return a.time == b.time; }),
              out.end());
    return out;
}

nlohmann::json candle_to_json(const Candle& c) {
    return {{"time", c.time}, {"open", c.open}, {"high", c.high}, {"low", c.low}, {"close", c.close}, {"volume", c.volume}};
}

nlohmann::json normalize_orderbook(const nlohmann::json& data, const std::string& symbol) {
    return {{"symbol", symbol},
            {"time", opt_time(data, "timestamp")},
            {"asks", levels(data, "asks")},
            {"bids", levels(data, "bids")}};
}

nlohmann::json normalize_trade(const nlohmann::json& data, const std::string& symbol) {
    const nlohmann::json t = opt_time(data, "timestamp");
    return {{"symbol", symbol},
            {"price", json_num(data, "price")},
            {"volume", json_num(data, "volume")},
            {"time", t.is_null() ? nlohmann::json(now_ms()) : t}};
}

std::optional<MarketEvent> market_event(const nlohmann::json& frame) {
    static constexpr std::string_view kTrade = "trade:us:";
    static constexpr std::string_view kOrderbook = "orderbook:us:";
    const std::string topic = json_str(frame, "topic");
    const bool trade = starts_with(topic, kTrade);
    if ((!trade && !starts_with(topic, kOrderbook)) || !frame.contains("data")) return std::nullopt;
    const std::string symbol = topic.substr(trade ? kTrade.size() : kOrderbook.size());
    if (!is_known_symbol(symbol)) return std::nullopt;
    const auto& data = frame["data"];
    return trade ? MarketEvent{"trade", symbol, normalize_trade(data, symbol)}
                 : MarketEvent{"orderbook", symbol, normalize_orderbook(data, symbol)};
}

nlohmann::json normalize_holding(const nlohmann::json& overview, const std::string& symbol) {
    if (!overview.is_object() || !overview.contains("items") || !overview["items"].is_array()) return nullptr;
    for (const auto& item : overview["items"]) {
        if (json_str(item, "symbol") != symbol) continue;
        const double qty = json_num(item, "quantity");
        if (!(qty > 0)) return nullptr;
        const nlohmann::json empty = nlohmann::json::object();
        const auto& mv = item.contains("marketValue") ? item["marketValue"] : empty;
        const auto& pl = item.contains("profitLoss") ? item["profitLoss"] : empty;
        return {{"quantity", qty},
                {"averagePrice", json_num(item, "averagePurchasePrice")},
                {"lastPrice", json_num(item, "lastPrice")},
                {"marketValue", json_num(mv, "amount")},
                {"unrealizedPnl", json_num(pl, "amount")},
                {"unrealizedPnlRate", json_num(pl, "rate")},
                {"unrealizedPnlAfterCost", json_num(pl, "amountAfterCost")}};
    }
    return nullptr;
}

nlohmann::json fill_to_json(const FillRecord& f) {
    return {{"orderId", f.order_id}, {"symbol", f.symbol},         {"side", f.side}, {"quantity", f.quantity},
            {"price", f.price},      {"commission", f.commission}, {"tax", f.tax},   {"time", f.filled_at}};
}

}  // namespace tqtr
