#include "toss/errors.h"

#include <map>

#include <nlohmann/json.hpp>

#include "util/text.h"

namespace tqtr {

std::string toss_user_message(const std::string& code, const std::string& fallback) {
    static const std::map<std::string, std::string> kMessages = {
        {"prerequisite-required",
         "레버리지 ETF 거래 사전 요건(투자성향 등록·위험 고지·약관 동의)이 필요합니다. 토스증권 앱에서 먼저 완료해 주세요."},
        {"insufficient-buying-power",
         "주문 가능 금액(USD)이 부족합니다. 토스증권은 자동 환전을 하지 않으니 앱에서 환전한 뒤 다시 시도해 주세요."},
        {"opposite-pending-order-exists",
         "같은 종목에 반대 방향 미체결 주문이 있습니다(자전거래 방지). 그 주문을 먼저 취소한 뒤 주문해 주세요."},
        {"insufficient-sellable-quantity", "매도 가능 수량이 부족합니다."},
        {"order-hours-closed", "지금은 주문(생성·정정·취소)을 접수할 수 없는 시간입니다."},
        {"price-out-of-range", "주문 가격이 허용 범위(상·하한)를 벗어났습니다."},
        {"invalid-tick-size", "호가 단위가 맞지 않습니다. $1 이상은 소수 둘째 자리, $1 미만은 넷째 자리까지 입력해 주세요."},
        {"stock-restricted", "이 종목은 현재 거래가 제한되어 있습니다."},
        {"order-type-not-allowed", "지금은 이 주문 유형(지정가/시장가)을 사용할 수 없습니다."},
        {"modify-restricted", "이 주문은 정정할 수 없습니다."},
        {"cancel-restricted", "이 주문은 취소할 수 없습니다."},
        {"account-restricted", "계좌 상태 때문에 이 주문을 할 수 없습니다. 토스증권 앱에서 계좌 상태를 확인해 주세요."},
        {"order-limit-exceeded", "주문 설정 한도를 초과했습니다."},
        {"max-order-amount-exceeded", "주문 금액이 최대 주문 가능 금액을 초과했습니다."},
        {"confirm-high-value-required", "1억 원 이상 고액 주문은 이 화면에서 지원하지 않습니다."},
        {"amount-order-outside-regular-hours", "금액·소수점 주문은 정규장(종료 1시간 전까지)에만 가능합니다."},
        {"fractional-quantity-outside-regular-hours", "소수점 수량 주문은 정규장(종료 1시간 전까지)에만 가능합니다."},
        {"us-modify-quantity-not-supported", "미국 주식은 정정 시 가격만 바꿀 수 있습니다."},
        {"already-filled", "이미 체결된 주문입니다."},
        {"already-canceled", "이미 취소된 주문입니다."},
        {"already-modified", "이미 정정된 주문입니다. 목록을 새로고침해 주세요."},
        {"already-rejected", "이미 거부된 주문입니다."},
        {"already-processing", "이 주문에 대한 정정·취소가 이미 처리 중입니다."},
        {"request-in-progress", "같은 주문 요청이 이미 처리 중입니다. 잠시 후 주문 목록을 확인해 주세요."},
        {"idempotency-key-conflict", "같은 주문 키로 다른 내용의 주문을 보냈습니다. 새로 주문해 주세요."},
        {"order-not-found", "주문을 찾을 수 없습니다."},
        {"account-not-found", "토스증권 계좌를 찾을 수 없습니다. 설정에서 연결 테스트를 다시 해 주세요."},
        {"stock-not-found", "종목을 찾을 수 없습니다."},
        {"rate-limit-exceeded", "토스증권 호출 한도를 넘었습니다. 잠시 후 다시 시도해 주세요."},
        {"edge-rate-limit-exceeded", "토스증권 호출 한도를 넘었습니다. 잠시 후 다시 시도해 주세요."},
        {"ip-not-allowed",
         "서버 IP가 토스증권 허용 IP 목록에 없습니다. WTS 설정 > Open API > 허용 IP 관리에서 서버 IP를 등록해 주세요."},
        {"access_denied",
         "서버 IP가 토스증권 허용 IP 목록에 없습니다. WTS 설정 > Open API > 허용 IP 관리에서 서버 IP를 등록해 주세요."},
        {"invalid_client", "토스증권 Client ID 또는 Client Secret이 올바르지 않거나 비활성 상태입니다."},
        {"invalid_request", "토스증권 토큰 요청 형식이 잘못되었습니다. Client ID/Secret을 다시 입력해 주세요."},
        {"invalid-token", "토스증권 인증 토큰이 유효하지 않습니다. 설정에서 연결 테스트를 해 주세요."},
        {"expired-token", "토스증권 인증 토큰이 만료되었습니다. 다시 시도해 주세요."},
        {"token-revoked", "토스증권 토큰이 다른 곳에서 재발급되어 무효가 되었습니다. 다시 시도해 주세요."},
        {"forbidden", "토스증권 API 권한이 부족합니다."},
        {"maintenance", "토스증권 시스템 점검 중입니다."},
        {"internal-error", "토스증권 서버 일시 장애입니다. 잠시 후 다시 시도해 주세요."},
    };
    const auto it = kMessages.find(code);
    if (it != kMessages.end()) return it->second;
    if (!fallback.empty()) return fallback;
    return "토스증권 오류가 발생했습니다 (" + (code.empty() ? std::string("unknown") : code) + ").";
}

ApiError toss_error_from_response(const HttpResponse& response) {
    std::string code;
    std::string message;
    const auto body = nlohmann::json::parse(response.body, nullptr, false);
    if (!body.is_discarded() && body.is_object() && body.contains("error")) {
        const auto& err = body["error"];
        if (err.is_object()) {
            code = json_str(err, "code");
            message = json_str(err, "message");
        } else if (err.is_string()) {  // OAuth2 error format
            code = err.get<std::string>();
            message = json_str(body, "error_description");
        }
    }
    if (code.empty()) code = "toss-http-" + std::to_string(response.status);
    if (code == "access_denied") code = "ip-not-allowed";

    std::string text = toss_user_message(code, message);
    if (response.status == 429) {
        const std::string retry = response.header("retry-after");
        if (!retry.empty()) text += " (" + retry + "초 후 재시도)";
    }
    int status = response.status;
    if (status == 401 || status == 403 || status >= 500 || status < 400) status = 502;
    return ApiError(status, code, text);
}

}  // namespace tqtr
