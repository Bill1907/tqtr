#pragma once

#include <string>

#include <nlohmann/json.hpp>

namespace tqtr {

inline constexpr double kMaxOrderQuantity = 100000;

struct ValidatedOrder {
    std::string symbol;
    std::string side;        // BUY | SELL
    std::string order_type;  // LIMIT | MARKET
    std::string quantity;    // canonical decimal text
    std::string price;       // canonical decimal text; empty for MARKET
    std::string client_order_id;
};

// Validates a new-order request body (docs/DESIGN.md section 9). Throws ApiError(400) with a Korean message.
// The body must name one of kSymbols: what an order without a symbol is for is never guessed.
// Generates a clientOrderId when the body has none.
ValidatedOrder validate_order(const nlohmann::json& body);
// Validates a limit price (number or string) and returns its canonical text. Throws ApiError(400).
std::string validate_price(const nlohmann::json& value);
// Request body for POST /api/v1/orders.
nlohmann::json to_toss_order_body(const ValidatedOrder& order);

}  // namespace tqtr
