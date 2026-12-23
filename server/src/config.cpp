#include "config.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <regex>
#include <stdexcept>

#include "util/text.h"

namespace tqtr {
namespace {

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? trim(v) : std::string();
}

// What a browser sends in the Origin header: scheme://host[:port], with the host in ASCII (punycode) and no default
// port. Anything else, like a trailing slash or ":443", would match no request, and "null" would match sandboxed pages
// of any site.
bool is_origin(const std::string& value) {
    static const std::regex kOrigin(R"(https?://([a-z0-9._-]+|\[[0-9a-f:.]+\])(:[0-9]+)?)");
    const std::string s = to_lower(value);
    return std::regex_match(s, kOrigin) && !s.ends_with(starts_with(s, "https:") ? ":443" : ":80");
}

}  // namespace

Config load_config_from_env() {
    Config c;
    std::string problems;

    const auto read_port = [&problems](const char* name, int& out) {
        const std::string raw = env(name);
        if (raw.empty()) return;
        try {
            std::size_t used = 0;
            const int p = std::stoi(raw, &used);
            if (used != raw.size() || p <= 0 || p > 65535) throw std::invalid_argument("range");
            out = p;
        } catch (const std::exception&) {
            problems += std::string(" ") + name + "(invalid)";
        }
    };
    read_port("PORT", c.port);
    read_port("SSE_PORT", c.sse_port);
    if (c.sse_port == c.port) problems += " SSE_PORT(must differ from PORT)";
    c.allowed_origins = split_csv(env("TQTR_ALLOWED_ORIGINS"));
    if (c.allowed_origins.empty() || !std::all_of(c.allowed_origins.begin(), c.allowed_origins.end(), is_origin)) {
        problems += " TQTR_ALLOWED_ORIGINS(origin of the web page without a trailing slash, like https://tqtr.example.com)";
    }
    if (const std::string db = env("DB_PATH"); !db.empty()) c.db_path = db;
    c.market_db_path = env("MARKET_DB_PATH");
    if (c.market_db_path.empty()) {
        c.market_db_path = (std::filesystem::path(c.db_path).parent_path() / "market.db").string();
    }
    if (c.market_db_path == c.db_path) problems += " MARKET_DB_PATH(must differ from DB_PATH)";

    c.secret_key_b64 = env("TQTR_SECRET_KEY");
    if (c.secret_key_b64.empty()) problems += " TQTR_SECRET_KEY";
    c.team_domain = env("CF_ACCESS_TEAM_DOMAIN");
    if (c.team_domain.empty()) problems += " CF_ACCESS_TEAM_DOMAIN";
    c.api_audiences = split_csv(env("CF_ACCESS_AUD"));
    if (c.api_audiences.empty()) problems += " CF_ACCESS_AUD";
    c.web_audiences = split_csv(env("CF_ACCESS_WEB_AUD"));
    c.service_token_id = env("CF_ACCESS_SERVICE_TOKEN_ID");
    // The proxy path must be tied to the Pages Function's own token, not to any token the Access policy admits.
    if (!c.web_audiences.empty() && c.service_token_id.empty()) {
        problems += " CF_ACCESS_SERVICE_TOKEN_ID(required with CF_ACCESS_WEB_AUD)";
    }
    c.telegram_bot_token = env("TELEGRAM_BOT_TOKEN");
    if (const std::string v = env("TOSS_API_BASE"); !v.empty()) c.toss_api_base = v;
    if (const std::string v = env("TOSS_WS_URL"); !v.empty()) c.toss_ws_url = v;

    if (!problems.empty()) throw std::runtime_error("missing or invalid environment variables:" + problems);
    return c;
}

}  // namespace tqtr
