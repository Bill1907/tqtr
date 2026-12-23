#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "crypto/secret_box.h"
#include "db/store.h"
#include "toss/rate_limiter.h"
#include "toss/transport.h"

namespace tqtr {

struct TossAuth {
    std::string access_token;
    int64_t expires_at_ms = 0;
    int64_t account_seq = 0;
    int64_t refresh_at_ms = 0;  // from here on auth() issues a new token
};

// One user's Toss Open API client: owns that user's token lifecycle and rate-limit buckets.
// Credentials are read from the Store on demand and decrypted only for token issuance. A client belongs to the
// credentials it first loaded: once they are replaced it throws ApiError(409, "credentials-changed") instead of
// storing a token or account for the new ones. Get a fresh client from the TossRegistry then.
class TossClient {
public:
    // Tokens are replaced this long before they expire, or after half their lifetime when that is shorter.
    static constexpr int64_t kRefreshMarginMs = 5 * 60 * 1000;

    TossClient(std::string user, HttpTransport& http, Store& store, const SecretBox& box);

    const std::string& user() const { return user_; }

    // When the credentials this client belongs to were saved (epoch ms), which tells them from any others of the user.
    // Throws ApiError(409) without any. Waits while a token is being issued.
    int64_t credentials_saved_at();

    // Valid token plus accountSeq. Re-issues when missing, within the refresh margin, or when
    // `rejected_token` (a token Toss refused) is still the current one.
    TossAuth auth(const std::string& rejected_token = std::string());
    // Token plus one authenticated round trip (GET /api/v1/accounts): checks credentials and allowed IP
    // without revoking a still-valid token.
    TossAuth verify_connection();

    nlohmann::json create_order(const nlohmann::json& body);
    nlohmann::json modify_order(const std::string& order_id, const nlohmann::json& body);
    nlohmann::json cancel_order(const std::string& order_id);
    // An empty `symbol` stands for all symbols of the account, not only those this service handles.
    nlohmann::json list_orders(const std::string& status, const std::string& symbol, const std::string& from,
                               const std::string& cursor);
    nlohmann::json holdings(const std::string& symbol);
    nlohmann::json buying_power_usd();
    nlohmann::json candles(const std::string& symbol, const std::string& interval, int count,
                           const std::string& before);
    nlohmann::json orderbook(const std::string& symbol);
    nlohmann::json trades(const std::string& symbol, int count);
    nlohmann::json prices(const std::string& symbol);

private:
    nlohmann::json call(RateGroup group, const std::string& method, const std::string& path,
                        const nlohmann::json* body, bool account_header);
    void load_locked();
    void issue_token_locked();
    int64_t resolve_account_seq_locked();
    HttpResponse send_checked(const HttpRequest& req);

    std::string user_;
    HttpTransport& http_;
    Store& store_;
    const SecretBox& box_;
    RateLimiter limiter_;

    std::mutex token_mu_;
    std::string secret_enc_;  // the credentials this client belongs to (unique per save: random IV)
    int64_t credentials_saved_at_ = 0;
    std::string token_;
    int64_t token_expires_at_ = 0;
    int64_t token_refresh_at_ = 0;
    std::optional<int64_t> account_seq_;
    bool loaded_ = false;
};

// Per-user TossClient cache. reset() drops a user's client after credential changes.
class TossRegistry {
public:
    TossRegistry(HttpTransport& http, Store& store, const SecretBox& box);

    std::shared_ptr<TossClient> get(const std::string& user);
    void reset(const std::string& user);

private:
    HttpTransport& http_;
    Store& store_;
    const SecretBox& box_;
    std::mutex mu_;
    std::map<std::string, std::shared_ptr<TossClient>> clients_;
};

}  // namespace tqtr
