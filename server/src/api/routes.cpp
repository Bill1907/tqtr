#include "api/routes.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "api_error.h"
#include "market/symbols.h"
#include "stats/pnl.h"
#include "toss/normalize.h"
#include "util/log.h"
#include "util/text.h"
#include "util/time.h"

namespace tqtr {
namespace {

using json = nlohmann::json;
using UserHandler = std::function<void(const std::string& user, const httplib::Request&, httplib::Response&)>;

constexpr std::size_t kMaxDrawingBytes = 256 * 1024;
constexpr std::size_t kMaxUiBytes = 16 * 1024;
constexpr int kMaxCandles = 2000;

void send_json(httplib::Response& res, int status, const json& body) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(body.dump(-1, ' ', false, json::error_handler_t::replace), "application/json; charset=utf-8");
}

void send_error(httplib::Response& res, const ApiError& e) {
    send_json(res, e.status(), {{"error", {{"code", e.code()}, {"message", e.what()}}}});
}

ApiError bad_request(const std::string& message) { return ApiError(400, "bad-request", message); }

json parse_body(const httplib::Request& req) {
    if (req.body.empty()) return json::object();
    auto j = json::parse(req.body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) throw bad_request("요청 본문이 올바른 JSON 객체가 아닙니다.");
    return j;
}

std::string query(const httplib::Request& req, const char* key) {
    return req.has_param(key) ? req.get_param_value(key) : std::string();
}

int int_query(const httplib::Request& req, const char* key, int fallback, int lo, int hi) {
    const std::string v = query(req, key);
    if (v.empty()) return fallback;
    try {
        std::size_t used = 0;
        const int n = std::stoi(v, &used);
        if (used == v.size() && n >= lo && n <= hi) return n;
    } catch (const std::exception&) {
    }
    throw bad_request(std::string(key) + " 값이 올바르지 않습니다.");
}

json opt_json(const std::optional<int64_t>& v) { return v ? json(*v) : json(nullptr); }

json settings_json(const Settings& s) {
    json ui = json::parse(s.ui_json, nullptr, false);
    if (ui.is_discarded() || !ui.is_object()) ui = json::object();
    return {{"confirmOrders", s.confirm_orders},
            {"telegramChatId", s.telegram_chat_id ? json(*s.telegram_chat_id) : json(nullptr)},
            {"ui", ui}};
}

json credentials_json(Store& store, const std::string& user) {
    const auto c = store.credentials(user);
    if (!c) {
        return {{"configured", false},  {"clientIdMasked", nullptr}, {"secretMasked", nullptr},
                {"updatedAt", nullptr}, {"accountSeq", nullptr},     {"token", {{"status", "none"}, {"expiresAt", nullptr}}}};
    }
    std::string token_status = "none";
    if (c->access_token_enc && c->token_expires_at) token_status = now_ms() < *c->token_expires_at ? "valid" : "expired";
    return {{"configured", true},
            {"clientIdMasked", mask_middle(c->client_id)},
            {"secretMasked", "********"},
            {"updatedAt", c->updated_at},
            {"accountSeq", opt_json(c->account_seq)},
            {"token", {{"status", token_status}, {"expiresAt", opt_json(c->token_expires_at)}}}};
}

std::string required_string(const json& body, const char* key, std::size_t max_len, const char* label) {
    if (!body.contains(key) || !body[key].is_string()) throw bad_request(std::string(label) + "을(를) 입력해 주세요.");
    std::string v = trim(body[key].get<std::string>());
    if (v.empty()) throw bad_request(std::string(label) + "을(를) 입력해 주세요.");
    if (v.size() > max_len) throw bad_request(std::string(label) + "이(가) 너무 깁니다.");
    return v;
}

bool valid_chat_id(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    for (const char c : s) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '@')) return false;
    }
    return true;
}

// Requests without a symbol come from web pages loaded before QQQ and SQQQ existed. They show whatever they get as TQQQ.
std::string symbol_of(const httplib::Request& req) { return requested_symbol(query(req, "symbol")); }

// Lists and results can also be asked for with symbol=ALL.
constexpr const char* kAll = "ALL";
bool wants_all(const httplib::Request& req) { return to_upper(trim(query(req, "symbol"))) == kAll; }

std::vector<std::string> symbols_of(const httplib::Request& req) {
    if (wants_all(req)) return {kSymbols.begin(), kSymbols.end()};
    return {symbol_of(req)};
}

class KnownUsers {
public:
    void ensure(Store& store, const std::string& email) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (known_.count(email)) return;
        }
        store.ensure_user(email, now_ms());
        std::lock_guard<std::mutex> lock(mu_);
        known_.insert(email);
    }

private:
    std::mutex mu_;
    std::set<std::string> known_;
};

httplib::Server::Handler authed(AppContext& ctx, std::shared_ptr<KnownUsers> users, UserHandler handler) {
    return [&ctx, users, handler](const httplib::Request& req, httplib::Response& res) {
        std::string user;
        try {
            user = ctx.auth.authenticate(req.get_header_value("Cf-Access-Jwt-Assertion"),
                                         req.get_header_value("X-Tqtr-User-Assertion"), now_s());
            users->ensure(ctx.store, user);
            handler(user, req, res);
        } catch (const ApiError& e) {
            if (e.status() == 500) {
                log_error("request failed: " + req.method + " " + req.path + ": " + e.what());
                if (!user.empty()) ctx.trading.notify_server_error(user, e.what());
            }
            send_error(res, e);
        } catch (const std::exception& e) {
            log_error("unhandled error: " + req.method + " " + req.path + ": " + e.what());
            if (!user.empty()) ctx.trading.notify_server_error(user, req.method + " " + req.path);
            send_error(res, ApiError(500, "internal-error", "서버 내부 오류가 발생했습니다."));
        }
    };
}

}  // namespace

std::string sse_initial_events(AppContext& ctx, const std::string& user) {
    std::string out = EventHub::format_event("hello", {{"email", user}});
    out += EventHub::format_event("status", ctx.hub.status(user));
    out += EventHub::format_event("killswitch", ctx.trading.kill_switch_state(user));
    return out;
}

void register_routes(httplib::Server& server, AppContext& ctx) {
    auto users = std::make_shared<KnownUsers>();
    auto A = [&ctx, users](UserHandler h) { return authed(ctx, users, std::move(h)); };

    server.Get("/health", [](const httplib::Request&, httplib::Response& res) { send_json(res, 200, {{"ok", true}}); });

    // ---- account / settings -------------------------------------------------------------------
    server.Get("/api/me", A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
        send_json(res, 200,
                  {{"email", user},
                   {"settings", settings_json(ctx.store.settings(user))},
                   {"killSwitch", ctx.trading.kill_switch_state(user)},
                   {"credentialsConfigured", ctx.store.credentials(user).has_value()},
                   {"stream", ctx.hub.status(user)}});
    }));

    server.Get("/api/settings", A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, settings_json(ctx.store.settings(user)));
    }));

    server.Post("/api/settings", A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
        const json body = parse_body(req);
        std::optional<bool> confirm;
        std::optional<std::optional<std::string>> chat;
        std::optional<std::string> ui;
        if (body.contains("confirmOrders")) {
            if (!body["confirmOrders"].is_boolean()) throw bad_request("confirmOrders는 true/false여야 합니다.");
            confirm = body["confirmOrders"].get<bool>();
        }
        if (body.contains("telegramChatId")) {
            const auto& v = body["telegramChatId"];
            if (v.is_null() || (v.is_string() && trim(v.get<std::string>()).empty())) {
                chat = std::optional<std::string>();
            } else if (v.is_string() && valid_chat_id(trim(v.get<std::string>()))) {
                chat = std::optional<std::string>(trim(v.get<std::string>()));
            } else {
                throw bad_request("텔레그램 chat ID 형식이 올바르지 않습니다.");
            }
        }
        if (body.contains("ui")) {
            if (!body["ui"].is_object()) throw bad_request("ui는 JSON 객체여야 합니다.");
            ui = body["ui"].dump();
            if (ui->size() > kMaxUiBytes) throw bad_request("UI 설정이 너무 큽니다.");
        }
        ctx.store.update_settings(user, confirm, chat, ui);
        send_json(res, 200, settings_json(ctx.store.settings(user)));
    }));

    server.Get("/api/credentials", A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, credentials_json(ctx.store, user));
    }));

    server.Post("/api/credentials",
                A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
                    const json body = parse_body(req);
                    const std::string client_id = required_string(body, "clientId", 256, "Client ID");
                    const std::string secret = required_string(body, "clientSecret", 512, "Client Secret");
                    ctx.store.save_credentials(user, client_id, ctx.box.seal(secret, "secret:" + user), now_ms());
                    ctx.toss.reset(user);
                    ctx.candles.forget(user);
                    ctx.streams.restart(user);
                    log_info("toss credentials saved for " + user);
                    send_json(res, 200, credentials_json(ctx.store, user));
                }));

    server.Delete("/api/credentials", A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
        ctx.streams.remove(user);
        ctx.store.delete_credentials(user);
        ctx.toss.reset(user);
        ctx.candles.forget(user);
        log_info("toss credentials deleted for " + user);
        send_json(res, 200, credentials_json(ctx.store, user));
    }));

    server.Post("/api/credentials/test",
                A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
                    const TossAuth auth = ctx.toss.get(user)->verify_connection();
                    ctx.streams.ensure(user);
                    send_json(res, 200,
                              {{"ok", true}, {"tokenExpiresAt", auth.expires_at_ms}, {"accountSeq", auth.account_seq}});
                }));

    server.Post("/api/telegram/test", A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
        const auto chat = ctx.store.settings(user).telegram_chat_id;
        ctx.telegram.send_now(chat.value_or(""), "✅ tqtr 텔레그램 알림 테스트 (" + user + ")");
        send_json(res, 200, {{"ok", true}});
    }));

    // ---- market data --------------------------------------------------------------------------
    server.Get("/api/market/candles",
               A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
                   CandleQuery q;
                   q.symbol = symbol_of(req);
                   q.interval = query(req, "interval").empty() ? "1m" : query(req, "interval");
                   // `pages` (of 200) comes from web pages loaded before `count` existed.
                   const int pages = int_query(req, "pages", 1, 1, 10);
                   q.count = static_cast<std::size_t>(int_query(req, "count", pages * 200, 1, kMaxCandles));
                   if (req.has_param("before")) {
                       q.before = int_query(req, "before", 0, 1, std::numeric_limits<int>::max());
                   }
                   const auto client = ctx.toss.get(user);
                   const CandlePage page = ctx.candles.load(
                       q, [&] { return CacheOwner{user, client->credentials_saved_at()}; },
                       [&](const std::string& interval, const std::string& before) {
                           return client->candles(q.symbol, interval, 200, before);
                       });
                   json candles = json::array();
                   for (const Candle& c : page.candles) candles.push_back(candle_to_json(c));
                   send_json(res, 200,
                             {{"symbol", q.symbol},
                              {"interval", q.interval},
                              {"candles", std::move(candles)},
                              {"more", page.more},
                              {"revision", page.revision}});
               }));

    server.Get("/api/market/orderbook",
               A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
                   const std::string symbol = symbol_of(req);
                   send_json(res, 200, normalize_orderbook(ctx.toss.get(user)->orderbook(symbol), symbol));
               }));

    server.Get("/api/market/trades",
               A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
                   const std::string symbol = symbol_of(req);
                   const int count = int_query(req, "count", 50, 1, 50);
                   const json raw = ctx.toss.get(user)->trades(symbol, count);
                   json trades = json::array();
                   if (raw.is_array()) {
                       for (const auto& t : raw) trades.push_back(normalize_trade(t, symbol));
                   }
                   send_json(res, 200, {{"symbol", symbol}, {"trades", trades}});
               }));

    server.Get("/api/market/price", A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
        const std::string symbol = symbol_of(req);
        const json raw = ctx.toss.get(user)->prices(symbol);
        json out = {{"symbol", symbol}, {"lastPrice", nullptr}, {"time", nullptr}};
        if (raw.is_array()) {
            for (const auto& p : raw) {
                if (json_str(p, "symbol") != symbol) continue;
                out["lastPrice"] = json_num(p, "lastPrice");
                const auto ts = json_opt_str(p, "timestamp");
                if (ts) {
                    if (const auto ms = parse_iso8601_ms(*ts)) out["time"] = *ms;
                }
            }
        }
        send_json(res, 200, out);
    }));

    // ---- account ------------------------------------------------------------------------------
    server.Get("/api/account/holdings",
               A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
                   if (!wants_all(req)) {
                       const std::string symbol = symbol_of(req);
                       const json overview = ctx.toss.get(user)->holdings(symbol);
                       send_json(res, 200, {{"symbol", symbol}, {"position", normalize_holding(overview, symbol)}});
                       return;
                   }
                   const json overview = ctx.toss.get(user)->holdings("");
                   json positions = json::array();
                   for (const std::string& symbol : symbols_of(req)) {
                       json holding = normalize_holding(overview, symbol);
                       if (holding.is_null()) continue;
                       holding["symbol"] = symbol;
                       positions.push_back(std::move(holding));
                   }
                   send_json(res, 200, {{"symbol", kAll}, {"positions", std::move(positions)}});
               }));

    server.Get("/api/account/buying-power",
               A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
                   const json bp = ctx.toss.get(user)->buying_power_usd();
                   send_json(res, 200, {{"currency", "USD"}, {"cashBuyingPower", json_num(bp, "cashBuyingPower")}});
               }));

    // ---- orders -------------------------------------------------------------------------------
    server.Get("/api/orders", A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
        const std::string status = to_upper(query(req, "status").empty() ? "OPEN" : query(req, "status"));
        const bool all = wants_all(req);
        const std::string symbol = all ? std::string() : symbol_of(req);
        json orders = ctx.trading.list_orders(user, status, symbol);
        orders["symbol"] = all ? kAll : symbol;
        send_json(res, 200, orders);
    }));

    server.Post("/api/orders", A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
        send_json(res, 200, ctx.trading.place_order(user, parse_body(req)));
    }));

    server.Post(R"(/api/orders/([A-Za-z0-9_\-]+)/modify)",
                A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
                    send_json(res, 200, ctx.trading.modify_order(user, req.matches[1].str(), parse_body(req)));
                }));

    server.Post(R"(/api/orders/([A-Za-z0-9_\-]+)/cancel)",
                A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
                    send_json(res, 200, ctx.trading.cancel_order(user, req.matches[1].str()));
                }));

    server.Get("/api/killswitch", A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, ctx.trading.kill_switch_state(user));
    }));

    server.Post("/api/killswitch",
                A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
                    const json body = parse_body(req);
                    if (!body.contains("active") || !body["active"].is_boolean()) {
                        throw bad_request("active는 true/false여야 합니다.");
                    }
                    const bool cancel_open = body.contains("cancelOpenOrders") &&
                                             body["cancelOpenOrders"].is_boolean() &&
                                             body["cancelOpenOrders"].get<bool>();
                    send_json(res, 200, ctx.trading.set_kill_switch(user, body["active"].get<bool>(), cancel_open));
                }));

    // ---- drawings -----------------------------------------------------------------------------
    server.Get("/api/drawings", A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
        const std::string symbol = symbol_of(req);
        const auto d = ctx.store.drawings(user, symbol);
        json data = nullptr;
        if (d) {
            data = json::parse(d->data, nullptr, false);
            if (data.is_discarded()) data = nullptr;
        }
        send_json(res, 200, {{"symbol", symbol}, {"data", data}, {"updatedAt", d ? json(d->updated_at) : json(nullptr)}});
    }));

    server.Post("/api/drawings", A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
        const json body = parse_body(req);
        const std::string symbol = requested_symbol(json_str(body, "symbol"));
        if (!body.contains("data")) throw bad_request("data가 필요합니다.");
        const std::string data = body["data"].dump();
        if (data.size() > kMaxDrawingBytes) {
            throw ApiError(413, "payload-too-large", "작도 데이터가 너무 큽니다(최대 256KB).");
        }
        const int64_t now = now_ms();
        ctx.store.save_drawings(user, symbol, data, now);
        send_json(res, 200, {{"symbol", symbol}, {"updatedAt", now}});
    }));

    // ---- history / stats ----------------------------------------------------------------------
    server.Post("/api/sync", A([&ctx](const std::string& user, const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, ctx.trading.sync(user));
    }));

    server.Get("/api/fills", A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
        std::vector<FillRecord> fills;
        for (const std::string& symbol : symbols_of(req)) {
            for (FillRecord& f : ctx.store.fills(user, symbol)) fills.push_back(std::move(f));
        }
        std::stable_sort(fills.begin(), fills.end(),
                         [](const FillRecord& a, const FillRecord& b) { return a.filled_at < b.filled_at; });
        json list = json::array();
        for (const FillRecord& f : fills) list.push_back(fill_to_json(f));
        send_json(res, 200, {{"symbol", wants_all(req) ? kAll : symbol_of(req)}, {"fills", std::move(list)}});
    }));

    server.Get("/api/stats", A([&ctx](const std::string& user, const httplib::Request& req, httplib::Response& res) {
        std::vector<PnlReport> reports;
        for (const std::string& symbol : symbols_of(req)) {
            reports.push_back(compute_pnl(symbol, ctx.store.fills(user, symbol)));
        }
        json stats = build_stats(reports, now_ms(), ctx.store.settings(user).last_sync_at);
        stats["symbol"] = wants_all(req) ? kAll : symbol_of(req);
        send_json(res, 200, stats);
    }));

    // ---- realtime -----------------------------------------------------------------------------
    // /api/stream is served by SseServer on SSE_PORT (event loop, no worker thread per stream). Reaching this
    // pool means the tunnel route for the stream path is missing.
    server.Get("/api/stream", [](const httplib::Request&, httplib::Response& res) {
        log_error("/api/stream reached the HTTP port; route it to SSE_PORT (deploy/README.md)");
        send_json(res, 503,
                  {{"error",
                    {{"code", "stream-misrouted"},
                     {"message", "실시간 스트림 경로가 서버 SSE 포트로 연결되어 있지 않습니다(배포 설정 확인)."}}}});
    });

    server.set_error_handler([](const httplib::Request&, httplib::Response& res) {
        if (!res.body.empty()) return;
        const std::string code = res.status == 404 ? "not-found" : "http-" + std::to_string(res.status);
        res.set_content(json{{"error", {{"code", code}, {"message", "요청한 경로를 처리할 수 없습니다."}}}}.dump(),
                        "application/json; charset=utf-8");
    });
}

}  // namespace tqtr
