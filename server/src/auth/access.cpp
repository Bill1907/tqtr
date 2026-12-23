#include "auth/access.h"

#include <algorithm>

#include "api_error.h"
#include "util/log.h"
#include "util/text.h"

namespace tqtr {
namespace {

ApiError unauthorized() {
    return ApiError(401, "unauthorized", "인증에 실패했습니다. Cloudflare Access로 다시 로그인해 주세요.");
}

}  // namespace

std::string AccessAuthenticator::normalize_team_domain(const std::string& raw) {
    std::string d = trim(raw);
    if (starts_with(d, "https://")) d = d.substr(8);
    while (!d.empty() && d.back() == '/') d.pop_back();
    return to_lower(d);
}

AccessAuthenticator::AccessAuthenticator(AccessConfig config, KeyStore& keys)
    : config_(std::move(config)), keys_(keys) {
    const std::string issuer = "https://" + normalize_team_domain(config_.team_domain);
    api_expect_.issuer = issuer;
    api_expect_.audiences = config_.api_audiences;
    web_expect_.issuer = issuer;
    web_expect_.audiences = config_.web_audiences;
}

AccessIdentity AccessAuthenticator::identify(const std::string& api_assertion, const std::string& user_assertion,
                                             int64_t now_s) const {
    nlohmann::json outer;
    try {
        outer = verify_jwt(api_assertion, keys_, api_expect_, now_s);
    } catch (const JwtError& e) {
        log_warn(std::string("access assertion rejected: ") + e.what());
        throw unauthorized();
    }

    const int64_t outer_exp = outer["exp"].get<int64_t>();  // presence checked by verify_jwt
    const std::string direct_email = to_lower(trim(json_str(outer, "email")));
    if (!direct_email.empty()) return AccessIdentity{direct_email, outer_exp};

    const std::string common_name = json_str(outer, "common_name");
    if (common_name.empty()) {
        log_warn("access assertion has neither email nor common_name");
        throw unauthorized();
    }
    if (common_name != config_.service_token_id) {
        log_warn("service token common_name does not match CF_ACCESS_SERVICE_TOKEN_ID");
        throw unauthorized();
    }
    nlohmann::json inner;
    try {
        inner = verify_jwt(user_assertion, keys_, web_expect_, now_s);
    } catch (const JwtError& e) {
        log_warn(std::string("user assertion rejected: ") + e.what());
        throw unauthorized();
    }
    const std::string email = to_lower(trim(json_str(inner, "email")));
    if (email.empty()) {
        log_warn("user assertion has no email");
        throw unauthorized();
    }
    return AccessIdentity{email, std::min(outer_exp, inner["exp"].get<int64_t>())};
}

}  // namespace tqtr
