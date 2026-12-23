#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "db/store.h"
#include "market/candle.h"

namespace tqtr {

// Toss -> API shapes of docs/DESIGN.md section 11. Toss decimals (strings) become JSON numbers,
// ISO timestamps become epoch milliseconds.

nlohmann::json normalize_order(const nlohmann::json& toss_order);
OrderRecord order_record_from(const nlohmann::json& toss_order);
// Cumulative fill state of an order, or nullopt when nothing is filled.
std::optional<FillSnapshot> fill_snapshot_from(const nlohmann::json& toss_order, int64_t fallback_time_ms,
                                               const std::string& source);

// `result` of GET /api/v1/candles, ascending. `interval`: 1m or 1d.
std::vector<Candle> parse_candles(const nlohmann::json& result, const std::string& interval);
nlohmann::json candle_to_json(const Candle& c);
nlohmann::json normalize_orderbook(const nlohmann::json& data, const std::string& symbol);
nlohmann::json normalize_trade(const nlohmann::json& data, const std::string& symbol);

// What browsers get for a trade:us or orderbook:us frame.
struct MarketEvent {
    std::string name;  // trade | orderbook
    std::string symbol;
    nlohmann::json data;
};
// nullopt for frames of other topics and of symbols this service does not handle.
std::optional<MarketEvent> market_event(const nlohmann::json& frame);
// HoldingsOverview -> Holding for `symbol`, or null.
nlohmann::json normalize_holding(const nlohmann::json& overview, const std::string& symbol);
nlohmann::json fill_to_json(const FillRecord& f);

}  // namespace tqtr
