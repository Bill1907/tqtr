#pragma once

#include <string>
#include <vector>

namespace tqtr {

// Server configuration from the environment (docs/DESIGN.md section 12).
struct Config {
    int port = 8080;
    int sse_port = 8081;
    std::vector<std::string> allowed_origins;  // of the web page, for the CSRF guard; required, so no default
    std::string db_path = "/data/tqtr.db";
    std::string market_db_path = "/data/market.db";  // candle cache; may be deleted at any time while stopped
    std::string secret_key_b64;
    std::string team_domain;
    std::vector<std::string> api_audiences;
    std::vector<std::string> web_audiences;
    std::string service_token_id;
    std::string telegram_bot_token;
    std::string toss_api_base = "https://openapi.tossinvest.com";
    std::string toss_ws_url = "wss://openapi-ws.tossinvest.com/ws/v1";
};

// Throws std::runtime_error naming every missing or invalid required variable.
Config load_config_from_env();

}  // namespace tqtr
