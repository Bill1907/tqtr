#include "market/symbols.h"

#include <algorithm>

#include "api_error.h"
#include "util/text.h"

namespace tqtr {

bool is_known_symbol(std::string_view symbol) {
    return std::find(kSymbols.begin(), kSymbols.end(), symbol) != kSymbols.end();
}

std::string requested_symbol(std::string_view raw) {
    const std::string symbol = to_upper(trim(raw));
    if (symbol.empty()) return std::string(kDefaultSymbol);
    if (!is_known_symbol(symbol)) {
        throw ApiError(400, "symbol-not-allowed", "TQQQ, QQQ, SQQQ만 지원합니다.");
    }
    return symbol;
}

}  // namespace tqtr
