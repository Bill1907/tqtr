#include "toss/client.h"

#include <algorithm>

#include "api_error.h"
#include "toss/errors.h"
#include "util/log.h"
#include "util/text.h"
#include "util/time.h"

namespace tqtr {
namespace {

constexpr auto kRateWait = std::chrono::milliseconds(2000);

ApiError rate_limited() {
    return ApiError(429, "rate-limited", "요청이 너무 많습니다. 잠시 후 다시 시도해 주세요.");
}

ApiError credentials_missing() {
    return ApiError(409, "credentials-missing", "토스증권 Client ID/Secret이 없습니다. 설정 페이지에서 먼저 등록해 주세요.");
}

ApiError credentials_changed() {
    return ApiError(409, "credentials-changed", "토스증권 자격증명이 방금 바뀌었습니다. 다시 시도해 주세요.");
}

nlohmann::json parse_ok_body(const HttpResponse& resp) {
    if (resp.body.empty()) return nlohmann::json::object();
    auto j = nlohmann::json::parse(resp.body, nullptr, false);
    if (j.is_discarded()) throw ApiError(502, "upstream-invalid", "토스증권 응답을 해석할 수 없습니다.");
    return j;
}

std::string order_path(const std::string& order_id, const char* action) {
    return "/api/v1/orders/" + url_encode(order_id) + "/" + action;
}

}  // namespace

TossClient::TossClient(std::string user, HttpTransport& http, Store& store, const SecretBox& box)
    : user_(std::move(user)), http_(http), store_(store), box_(box) {}

HttpResponse TossClient::send_checked(const HttpRequest& req) {
    try {
        return http_.send(req);
    } catch (const TransportError& e) {
        log_warn(std::string("toss transport error: ") + e.what());
        throw ApiError(502, "upstream-unavailable", "토스증권 서버에 연결할 수 없습니다. 잠시 후 다시 시도해 주세요.");
    }
}

void TossClient::load_locked() {
    if (loaded_) return;
    const auto creds = store_.credentials(user_);
    if (!creds) throw credentials_missing();
    if (creds->access_token_enc && creds->token_expires_at) {
        if (auto t = box_.open(*creds->access_token_enc, "token:" + user_)) {
            token_ = std::move(*t);
            token_expires_at_ = *creds->token_expires_at;
            token_refresh_at_ = token_expires_at_ - kRefreshMarginMs;
        }
    }
    secret_enc_ = creds->client_secret_enc;
    credentials_saved_at_ = creds->updated_at;
    account_seq_ = creds->account_seq;
    loaded_ = true;
}

int64_t TossClient::credentials_saved_at() {
    std::lock_guard<std::mutex> lock(token_mu_);
    load_locked();
    return credentials_saved_at_;
}

TossAuth TossClient::auth(const std::string& rejected_token) {
    std::lock_guard<std::mutex> lock(token_mu_);
    load_locked();
    // Toss keeps one valid token per client: re-issuing revokes the token other callers (REST, WS) are using,
    // so only re-issue when the token being reported as rejected is still the current one.
    const bool rejected_current = !rejected_token.empty() && rejected_token == token_;
    if (rejected_current || token_.empty() || now_ms() >= token_refresh_at_) issue_token_locked();
    const int64_t seq = resolve_account_seq_locked();
    return TossAuth{token_, token_expires_at_, seq, token_refresh_at_};
}

void TossClient::issue_token_locked() {
    const auto creds = store_.credentials(user_);
    if (!creds) throw credentials_missing();
    if (creds->client_secret_enc != secret_enc_) throw credentials_changed();
    const auto secret = box_.open(creds->client_secret_enc, "secret:" + user_);
    if (!secret) {
        throw ApiError(500, "credentials-unreadable",
                       "저장된 Secret을 복호화할 수 없습니다. 서버 암호화 키가 바뀌었다면 설정에서 다시 입력해 주세요.");
    }
    if (!limiter_.acquire(RateGroup::Auth, kRateWait)) throw rate_limited();

    HttpRequest req;
    req.method = "POST";
    req.path = "/oauth2/token";
    req.content_type = "application/x-www-form-urlencoded";
    req.headers.emplace_back("Accept", "application/json");
    req.body = "grant_type=client_credentials&client_id=" + url_encode(creds->client_id) +
               "&client_secret=" + url_encode(*secret);
    const HttpResponse resp = send_checked(req);
    if (resp.status != 200) throw toss_error_from_response(resp);

    const auto body = parse_ok_body(resp);
    const std::string token = json_str(body, "access_token");
    const auto expires_in = json_opt_num(body, "expires_in");
    if (token.empty() || !expires_in || *expires_in <= 0) {
        throw ApiError(502, "upstream-invalid", "토스증권 토큰 응답이 올바르지 않습니다.");
    }
    const auto lifetime = static_cast<int64_t>(*expires_in * 1000);
    const int64_t expires_at = now_ms() + lifetime;
    // The credentials may have been replaced during the request.
    if (!store_.save_token(user_, secret_enc_, box_.seal(token, "token:" + user_), expires_at)) {
        throw credentials_changed();
    }
    token_ = token;
    token_expires_at_ = expires_at;
    token_refresh_at_ = expires_at - std::min(kRefreshMarginMs, lifetime / 2);
    log_info("toss token issued for " + user_ + " expires_in=" + std::to_string(lifetime / 1000) + "s");
}

int64_t TossClient::resolve_account_seq_locked() {
    if (account_seq_) return *account_seq_;
    if (!limiter_.acquire(RateGroup::Account, kRateWait)) throw rate_limited();
    HttpRequest req;
    req.method = "GET";
    req.path = "/api/v1/accounts";
    req.headers.emplace_back("Authorization", "Bearer " + token_);
    req.headers.emplace_back("Accept", "application/json");
    const HttpResponse resp = send_checked(req);
    if (resp.status < 200 || resp.status >= 300) throw toss_error_from_response(resp);
    const auto body = parse_ok_body(resp);
    const auto& accounts = body.contains("result") ? body["result"] : body;
    std::optional<int64_t> chosen;
    if (accounts.is_array()) {
        for (const auto& a : accounts) {
            if (!a.is_object() || !a.contains("accountSeq") || !a["accountSeq"].is_number_integer()) continue;
            if (json_str(a, "accountType") != "BROKERAGE") continue;
            chosen = a["accountSeq"].get<int64_t>();
            break;
        }
    }
    if (!chosen) throw ApiError(502, "account-not-found", "토스증권 종합매매 계좌를 찾을 수 없습니다.");
    if (!store_.save_account_seq(user_, secret_enc_, *chosen)) throw credentials_changed();
    account_seq_ = chosen;
    return *chosen;
}

nlohmann::json TossClient::call(RateGroup group, const std::string& method, const std::string& path,
                                const nlohmann::json* body, bool account_header) {
    std::string rejected;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const TossAuth a = auth(rejected);
        if (!limiter_.acquire(group, kRateWait)) throw rate_limited();
        HttpRequest req;
        req.method = method;
        req.path = path;
        req.headers.emplace_back("Authorization", "Bearer " + a.access_token);
        req.headers.emplace_back("Accept", "application/json");
        if (account_header) req.headers.emplace_back("X-Tossinvest-Account", std::to_string(a.account_seq));
        if (body) {
            req.body = body->dump();
            req.content_type = "application/json";
        }
        const HttpResponse resp = send_checked(req);
        if (resp.status >= 200 && resp.status < 300) {
            auto j = parse_ok_body(resp);
            if (j.is_object() && j.contains("result")) return j["result"];
            return j;
        }
        ApiError err = toss_error_from_response(resp);
        const bool token_problem = resp.status == 401 && (err.code() == "expired-token" ||
                                                          err.code() == "token-revoked" || err.code() == "invalid-token");
        if (token_problem && attempt == 0) {
            log_info("toss token rejected (" + err.code() + "); re-issuing for " + user_);
            rejected = a.access_token;
            continue;
        }
        throw err;
    }
    throw ApiError(502, "upstream-unavailable", "토스증권 인증을 갱신하지 못했습니다.");
}

TossAuth TossClient::verify_connection() {
    call(RateGroup::Account, "GET", "/api/v1/accounts", nullptr, false);
    return auth();
}

nlohmann::json TossClient::create_order(const nlohmann::json& body) {
    return call(RateGroup::Order, "POST", "/api/v1/orders", &body, true);
}

nlohmann::json TossClient::modify_order(const std::string& order_id, const nlohmann::json& body) {
    return call(RateGroup::Order, "POST", order_path(order_id, "modify"), &body, true);
}

nlohmann::json TossClient::cancel_order(const std::string& order_id) {
    const nlohmann::json empty = nlohmann::json::object();
    return call(RateGroup::Order, "POST", order_path(order_id, "cancel"), &empty, true);
}

nlohmann::json TossClient::list_orders(const std::string& status, const std::string& symbol, const std::string& from,
                                       const std::string& cursor) {
    std::string path = "/api/v1/orders?status=" + url_encode(status) + "&limit=100";
    if (!symbol.empty()) path += "&symbol=" + url_encode(symbol);
    if (!from.empty()) path += "&from=" + url_encode(from);
    if (!cursor.empty()) path += "&cursor=" + url_encode(cursor);
    return call(RateGroup::OrderHistory, "GET", path, nullptr, true);
}

nlohmann::json TossClient::holdings(const std::string& symbol) {
    const std::string filter = symbol.empty() ? std::string() : "?symbol=" + url_encode(symbol);
    return call(RateGroup::Asset, "GET", "/api/v1/holdings" + filter, nullptr, true);
}

nlohmann::json TossClient::buying_power_usd() {
    return call(RateGroup::OrderInfo, "GET", "/api/v1/buying-power?currency=USD", nullptr, true);
}

nlohmann::json TossClient::candles(const std::string& symbol, const std::string& interval, int count,
                                   const std::string& before) {
    std::string path = "/api/v1/candles?symbol=" + url_encode(symbol) + "&interval=" + url_encode(interval) +
                       "&count=" + std::to_string(count);
    if (!before.empty()) path += "&before=" + url_encode(before);
    return call(RateGroup::MarketDataChart, "GET", path, nullptr, false);
}

nlohmann::json TossClient::orderbook(const std::string& symbol) {
    return call(RateGroup::MarketData, "GET", "/api/v1/orderbook?symbol=" + url_encode(symbol), nullptr, false);
}

nlohmann::json TossClient::trades(const std::string& symbol, int count) {
    return call(RateGroup::MarketData, "GET",
                "/api/v1/trades?symbol=" + url_encode(symbol) + "&count=" + std::to_string(count), nullptr, false);
}

nlohmann::json TossClient::prices(const std::string& symbol) {
    return call(RateGroup::MarketData, "GET", "/api/v1/prices?symbols=" + url_encode(symbol), nullptr, false);
}

TossRegistry::TossRegistry(HttpTransport& http, Store& store, const SecretBox& box)
    : http_(http), store_(store), box_(box) {}

std::shared_ptr<TossClient> TossRegistry::get(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    auto& slot = clients_[user];
    if (!slot) slot = std::make_shared<TossClient>(user, http_, store_, box_);
    return slot;
}

void TossRegistry::reset(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    clients_.erase(user);
}

}  // namespace tqtr
