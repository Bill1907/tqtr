#include <chrono>
#include <csignal>
#include <exception>
#include <map>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include <httplib.h>
#include <pthread.h>

#include "api/csrf.h"
#include "api/routes.h"
#include "auth/access.h"
#include "auth/jwks.h"
#include "config.h"
#include "crypto/secret_box.h"
#include "db/store.h"
#include "market/candle_cache.h"
#include "market/candle_history.h"
#include "notify/outage.h"
#include "notify/telegram.h"
#include "realtime/event_hub.h"
#include "realtime/sse_server.h"
#include "service/streams.h"
#include "service/trading.h"
#include "toss/client.h"
#include "toss/transport.h"
#include "util/log.h"
#include "util/time.h"

using namespace tqtr;

int main() {
    // Block termination signals in every thread; a dedicated thread waits for them.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    Config cfg;
    try {
        cfg = load_config_from_env();
    } catch (const std::exception& e) {
        log_error(std::string("configuration error: ") + e.what());
        return 2;
    }

    std::optional<SecretBox> box;
    try {
        box.emplace(SecretBox::from_base64(cfg.secret_key_b64));
    } catch (const std::exception&) {
        log_error("TQTR_SECRET_KEY must be base64 of exactly 32 bytes");
        return 2;
    }

    std::unique_ptr<Store> store;
    try {
        store = std::make_unique<Store>(cfg.db_path);
    } catch (const std::exception& e) {
        log_error(std::string("database error: ") + e.what());
        return 1;
    }
    log_info("database ready at " + cfg.db_path + " (schema v" + std::to_string(store->schema_version()) + ")");

    const std::string team = AccessAuthenticator::normalize_team_domain(cfg.team_domain);
    HttplibTransport jwks_http("https://" + team, std::chrono::seconds(10));
    JwksKeyStore keys([&jwks_http]() -> std::optional<std::string> {
        try {
            HttpRequest req;
            req.method = "GET";
            req.path = "/cdn-cgi/access/certs";
            const HttpResponse resp = jwks_http.send(req);
            if (resp.status != 200) return std::nullopt;
            return resp.body;
        } catch (const TransportError&) {
            return std::nullopt;
        }
    });
    AccessAuthenticator auth(
        AccessConfig{cfg.team_domain, cfg.api_audiences, cfg.web_audiences, cfg.service_token_id}, keys);
    // CF_ACCESS_SERVICE_TOKEN_ID needs no warning of its own: load_config_from_env() requires it with a web AUD.
    if (cfg.web_audiences.empty()) log_warn("CF_ACCESS_WEB_AUD is empty: Pages proxy requests will be rejected");

    HttplibTransport toss_http(cfg.toss_api_base);
    TossRegistry toss(toss_http, *store, *box);
    EventHub hub;
    std::unique_ptr<HttpTransport> telegram_http;
    if (!cfg.telegram_bot_token.empty()) telegram_http = std::make_unique<HttplibTransport>("https://api.telegram.org");
    Telegram telegram(cfg.telegram_bot_token, std::move(telegram_http));
    if (!telegram.enabled()) log_warn("TELEGRAM_BOT_TOKEN is empty: notifications disabled");
    TradingService trading(*store, toss, hub, telegram);
    OutageMonitor outage([&trading](const std::string& user, const std::string& text) { trading.notify(user, text); });
    StreamManager streams(cfg.toss_ws_url, toss, trading, hub, outage);
    CandleCache candle_cache(cfg.market_db_path, [&store](const std::string& user) -> std::optional<int64_t> {
        const auto credentials = store->credentials(user);
        if (!credentials) return std::nullopt;
        return credentials->updated_at;
    });
    CandleHistory candles(candle_cache);

    httplib::Server server;
    server.new_task_queue = [] { return new httplib::ThreadPool(64); };
    server.set_payload_max_length(1024 * 1024);
    server.set_read_timeout(30, 0);
    server.set_write_timeout(30, 0);
    server.set_keep_alive_timeout(5);

    AppContext ctx{*store, auth, toss, trading, streams, hub, telegram, *box, candles};
    install_csrf_guard(server, CsrfPolicy{cfg.allowed_origins});
    register_routes(server, ctx);

    SseServer sse(
        hub,
        [&auth, &store](const std::map<std::string, std::string>& headers) {
            const auto header = [&headers](const char* name) {
                const auto it = headers.find(name);
                return it == headers.end() ? std::string() : it->second;
            };
            const AccessIdentity id =
                auth.identify(header("cf-access-jwt-assertion"), header("x-tqtr-user-assertion"), now_s());
            store->ensure_user(id.email, now_ms());
            return SseIdentity{id.email, id.expires_at_s * 1000};
        },
        [&ctx](const std::string& user) { return sse_initial_events(ctx, user); });
    try {
        sse.bind("0.0.0.0", cfg.sse_port);
    } catch (const std::exception& e) {
        log_error(e.what());
        return 1;
    }
    sse.start();
    log_info("SSE listening on 0.0.0.0:" + std::to_string(cfg.sse_port));

    outage.start();
    for (const auto& user : store->users_with_credentials()) streams.ensure(user);

    std::thread([&signals, &server]() {
        int sig = 0;
        sigwait(&signals, &sig);
        log_info("signal " + std::to_string(sig) + " received, shutting down");
        server.stop();
    }).detach();

    log_info("tqtr_server listening on 0.0.0.0:" + std::to_string(cfg.port));
    if (!server.listen("0.0.0.0", cfg.port)) {
        log_error("failed to bind 0.0.0.0:" + std::to_string(cfg.port));
        sse.stop();
        streams.stop_all();
        return 1;
    }
    sse.stop();
    streams.stop_all();
    log_info("stopped");
    return 0;
}
