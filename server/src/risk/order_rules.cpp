#include "risk/order_rules.h"

#include <cctype>

#include "api_error.h"
#include "market/symbols.h"
#include "util/text.h"

namespace tqtr {
namespace {

ApiError bad(const std::string& message) { return ApiError(400, "bad-request", message); }

std::string required_upper(const nlohmann::json& body, const char* key) {
    if (!body.contains(key) || !body[key].is_string()) throw bad(std::string(key) + " 값이 필요합니다.");
    return to_upper(trim(body[key].get<std::string>()));
}

bool valid_client_order_id(const std::string& id) {
    if (id.empty() || id.size() > 36) return false;
    for (const char c : id) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) return false;
    }
    return true;
}

}  // namespace

std::string validate_price(const nlohmann::json& value) {
    const auto d = decimal_from_json(value);
    if (!d || !(d->value > 0)) throw bad("가격은 0보다 큰 숫자여야 합니다.");
    const int max_digits = d->value >= 1.0 ? 2 : 4;
    if (d->fraction_digits > max_digits) {
        throw bad(d->value >= 1.0 ? "$1 이상 가격은 소수 둘째 자리까지 입력할 수 있습니다."
                                  : "$1 미만 가격은 소수 넷째 자리까지 입력할 수 있습니다.");
    }
    return d->text;
}

ValidatedOrder validate_order(const nlohmann::json& body) {
    if (!body.is_object()) throw bad("주문 요청 형식이 올바르지 않습니다.");
    ValidatedOrder o;
    o.symbol = required_upper(body, "symbol");
    if (!is_known_symbol(o.symbol)) {
        throw ApiError(400, "symbol-not-allowed", "TQQQ, QQQ, SQQQ만 주문할 수 있습니다.");
    }
    o.side = required_upper(body, "side");
    if (o.side != "BUY" && o.side != "SELL") throw bad("주문 방향은 BUY 또는 SELL이어야 합니다.");
    o.order_type = required_upper(body, "orderType");
    if (o.order_type != "LIMIT" && o.order_type != "MARKET") throw bad("주문 유형은 LIMIT 또는 MARKET이어야 합니다.");

    if (!body.contains("quantity")) throw bad("수량이 필요합니다.");
    const auto qty = decimal_from_json(body["quantity"]);
    if (!qty || !(qty->value > 0)) throw bad("수량은 0보다 큰 숫자여야 합니다.");
    const bool fractional_allowed = o.order_type == "MARKET" && o.side == "SELL";
    if (!qty->is_integer && !fractional_allowed) throw bad("소수점 수량은 시장가 매도에서만 쓸 수 있습니다.");
    if (qty->fraction_digits > 6) throw bad("수량은 소수 여섯째 자리까지 입력할 수 있습니다.");
    if (qty->value > kMaxOrderQuantity) throw bad("한 번에 주문할 수 있는 수량을 넘었습니다.");
    o.quantity = qty->text;

    const bool has_price = body.contains("price") && !body["price"].is_null();
    if (o.order_type == "LIMIT") {
        if (!has_price) throw bad("지정가 주문에는 가격이 필요합니다.");
        o.price = validate_price(body["price"]);
    } else if (has_price) {
        throw bad("시장가 주문에는 가격을 넣지 않습니다.");
    }

    if (body.contains("clientOrderId") && !body["clientOrderId"].is_null()) {
        if (!body["clientOrderId"].is_string() || !valid_client_order_id(body["clientOrderId"].get<std::string>())) {
            throw bad("clientOrderId 형식이 올바르지 않습니다.");
        }
        o.client_order_id = body["clientOrderId"].get<std::string>();
    } else {
        o.client_order_id = uuid_v4();
    }
    return o;
}

nlohmann::json to_toss_order_body(const ValidatedOrder& o) {
    nlohmann::json body = {{"clientOrderId", o.client_order_id},
                           {"symbol", o.symbol},
                           {"side", o.side},
                           {"orderType", o.order_type},
                           {"timeInForce", "DAY"},
                           {"quantity", o.quantity}};
    if (!o.price.empty()) body["price"] = o.price;
    return body;
}

}  // namespace tqtr
