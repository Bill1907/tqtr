#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "config.h"
#include "test_support.h"

using namespace tqtr;

namespace {

// Loads the config from exactly these variables and returns the startup error, or "" when it loads.
std::string load_error(const std::map<std::string, std::string>& env) {
    for (const char* name : {"PORT", "SSE_PORT", "TQTR_ALLOWED_ORIGINS", "DB_PATH", "MARKET_DB_PATH", "TQTR_SECRET_KEY",
                             "CF_ACCESS_TEAM_DOMAIN", "CF_ACCESS_AUD", "CF_ACCESS_WEB_AUD",
                             "CF_ACCESS_SERVICE_TOKEN_ID"}) {
        ::unsetenv(name);
    }
    for (const auto& [name, value] : env) ::setenv(name.c_str(), value.c_str(), 1);
    try {
        load_config_from_env();
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

const std::map<std::string, std::string> kBase = {
    {"TQTR_SECRET_KEY", "key"},
    {"CF_ACCESS_TEAM_DOMAIN", "team.cloudflareaccess.com"},
    {"CF_ACCESS_AUD", "api-aud"},
    {"TQTR_ALLOWED_ORIGINS", "https://tqtr.example.com"}};

}  // namespace

TEST_CASE("the proxy path needs the service token ID at startup") {
    auto env = kBase;
    env["CF_ACCESS_WEB_AUD"] = "web-aud";
    CHECK(load_error(env).find("CF_ACCESS_SERVICE_TOKEN_ID") != std::string::npos);
    env["CF_ACCESS_SERVICE_TOKEN_ID"] = "  ";
    CHECK(load_error(env).find("CF_ACCESS_SERVICE_TOKEN_ID") != std::string::npos);
    env["CF_ACCESS_SERVICE_TOKEN_ID"] = "abc.access";
    CHECK(load_error(env).empty());
}

TEST_CASE("without a web audience the service token ID stays optional") { CHECK(load_error(kBase).empty()); }

TEST_CASE("the origins that may change state have no default and must look like an Origin header") {
    auto env = kBase;
    env.erase("TQTR_ALLOWED_ORIGINS");
    CHECK(load_error(env).find("TQTR_ALLOWED_ORIGINS") != std::string::npos);
    for (const char* bad : {" ", ",", "*", "null", "https://*", "https://", "tqtr.example.com", "https://tqtr.example.com/",
                            "https://tqtr.example.com:443", "http://localhost:80", "https://tqtr.example.com, null",
                            "https://tqtr.example.com?", "https://me@tqtr.example.com", "https://tqtr.example.com:",
                            "https://매매.example.com"}) {
        env["TQTR_ALLOWED_ORIGINS"] = bad;
        CHECK(load_error(env).find("TQTR_ALLOWED_ORIGINS") != std::string::npos);
    }
    env["TQTR_ALLOWED_ORIGINS"] =
        "https://tqtr.example.com, http://localhost:8788, http://[::1]:8788, https://XN--9D0BZ15A.example.com:1443";
    CHECK(load_error(env).empty());
    const std::vector<std::string> expected{"https://tqtr.example.com", "http://localhost:8788", "http://[::1]:8788",
                                            "https://XN--9D0BZ15A.example.com:1443"};
    CHECK(load_config_from_env().allowed_origins == expected);
}

TEST_CASE("the candle cache is a file of its own next to the database") {
    CHECK(load_error(kBase).empty());
    CHECK(load_config_from_env().market_db_path == "/data/market.db");
    auto env = kBase;
    env["DB_PATH"] = "/srv/x/tqtr.db";
    CHECK(load_error(env).empty());
    CHECK(load_config_from_env().market_db_path == "/srv/x/market.db");
    env["MARKET_DB_PATH"] = "/srv/x/tqtr.db";
    CHECK(load_error(env).find("MARKET_DB_PATH") != std::string::npos);
}

TEST_MAIN
