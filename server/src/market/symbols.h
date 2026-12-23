#pragma once

#include <array>
#include <string>
#include <string_view>

namespace tqtr {

// Every symbol this service handles. Anything else is refused.
inline constexpr std::array<std::string_view, 3> kSymbols{"TQQQ", "QQQ", "SQQQ"};

// What a request without a symbol means: pages loaded before symbols existed show all market data as TQQQ.
inline constexpr std::string_view kDefaultSymbol = "TQQQ";

bool is_known_symbol(std::string_view symbol);

// The symbol a request names, in any letter case; kDefaultSymbol when `raw` is blank. Throws
// ApiError(400, "symbol-not-allowed").
std::string requested_symbol(std::string_view raw);

}  // namespace tqtr
