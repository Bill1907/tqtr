#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "db/store.h"

namespace tqtr {

// One sell fill = one trade (docs/DESIGN.md section 7).
struct TradeResult {
    int64_t time = 0;
    std::string order_id;
    std::string symbol;
    double quantity = 0;      // matched quantity (excludes unmatched pre-history shares)
    double price = 0;
    double average_cost = 0;  // moving-average price (fees excluded) at the time of the sale
    double pnl = 0;           // net of buy fees (allocated) and sell fees
    double holding_ms = 0;    // sale time - moving-average purchase time of the held shares
};

struct PnlReport {
    std::string symbol;
    std::vector<TradeResult> trades;  // chronological
    double position_quantity = 0;
    double average_price = 0;
    double unmatched_sell_quantity = 0;
};

// Replays the fills of one symbol (any order; sorted internally by time, then id) with the moving-average cost method.
// Fills of different symbols must never meet here: they would share one position and one average price.
PnlReport compute_pnl(const std::string& symbol, std::vector<FillRecord> fills);

// Stats of all given symbols together (docs/DESIGN.md section 7). `periods` are relative to `now_ms` and start at 00:00
// KST. With a single report, `position` and `unmatchedSellQuantity` are set as well.
nlohmann::json build_stats(const std::vector<PnlReport>& reports, int64_t now_ms, std::optional<int64_t> last_sync_at);

}  // namespace tqtr
