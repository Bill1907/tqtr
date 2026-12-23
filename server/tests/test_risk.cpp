#include <functional>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "crypto/secret_box.h"
#include "db/store.h"
#include "notify/telegram.h"
#include "realtime/event_hub.h"
#include "risk/order_rules.h"
#include "service/trading.h"
#include "test_support.h"
#include "toss/client.h"
#include "toss/transport.h"

using namespace tqtr;
using json = nlohmann::json;

namespace {

const std::string A = "alice@example.com";
const std::string B = "bob@example.com";
const std::string kSecret = "s_alice_client_secret_value";

json order_body(const std::string& symbol = "TQQQ") {
    return {{"symbol", symbol}, {"side", "BUY"}, {"orderType", "LIMIT"}, {"quantity", 2}, {"price", "55.12"}};
}

// Scripted Toss endpoint. Responses are matched on "METHOD path-without-query".
class FakeToss : public HttpTransport {
public:
    std::vector<HttpRequest> requests;
    std::map<std::string, std::vector<HttpResponse>> scripted;  // consumed front to back; last one repeats

    HttpResponse send(const HttpRequest& req) override {
        requests.push_back(req);
        std::string key = req.method + " " + req.path.substr(0, req.path.find('?'));
        auto it = scripted.find(key);
        if (it == scripted.end() || it->second.empty()) return {404, R"({"error":{"code":"not-found","message":""}})", {}};
        HttpResponse r = it->second.front();
        if (it->second.size() > 1) it->second.erase(it->second.begin());
        return r;
    }

    int count(const std::string& method, const std::string& path_prefix) const {
        int n = 0;
        for (const auto& r : requests) {
            if (r.method == method && r.path.rfind(path_prefix, 0) == 0) ++n;
        }
        return n;
    }

    const HttpRequest* last(const std::string& method, const std::string& path_prefix) const {
        for (auto it = requests.rbegin(); it != requests.rend(); ++it) {
            if (it->method == method && it->path.rfind(path_prefix, 0) == 0) return &*it;
        }
        return nullptr;
    }
};

HttpResponse ok(const json& body) { return {200, body.dump(), {}}; }

std::string header_of(const HttpRequest& r, const std::string& name) {
    for (const auto& [k, v] : r.headers) {
        if (k == name) return v;
    }
    return {};
}

struct World {
    SecretBox box{std::string(32, 'k')};
    Store store{":memory:"};
    FakeToss toss_http;
    TossRegistry registry{toss_http, store, box};
    EventHub hub;
    Telegram telegram{"", nullptr};
    TradingService trading{store, registry, hub, telegram};

    World() {
        store.ensure_user(A, 1);
        store.ensure_user(B, 1);
        store.save_credentials(A, "tsck_live_alice", box.seal(kSecret, "secret:" + A), 1);
        toss_http.scripted["POST /oauth2/token"] = {
            ok({{"access_token", "tok-1"}, {"token_type", "Bearer"}, {"expires_in", 86400}})};
        toss_http.scripted["GET /api/v1/accounts"] = {
            ok({{"result", json::array({{{"accountNo", "123"}, {"accountSeq", 7}, {"accountType", "BROKERAGE"}}})}})};
        toss_http.scripted["POST /api/v1/orders"] = {ok({{"result", {{"orderId", "ord-1"}, {"clientOrderId", "c"}}}})};
        toss_http.scripted["POST /api/v1/orders/open-1/cancel"] = {ok({{"result", {{"orderId", "cxl-1"}}}})};
        toss_http.scripted["GET /api/v1/orders"] = {ok(
            {{"result",
              {{"orders", json::array({{{"orderId", "open-1"},
                                        {"symbol", "TQQQ"},
                                        {"side", "BUY"},
                                        {"orderType", "LIMIT"},
                                        {"timeInForce", "DAY"},
                                        {"status", "PENDING"},
                                        {"price", "50.00"},
                                        {"quantity", "1"},
                                        {"currency", "USD"},
                                        {"orderedAt", "2026-12-16T23:31:00.000+09:00"},
                                        {"execution",
                                         {{"filledQuantity", "0"},
                                          {"averageFilledPrice", nullptr},
                                          {"filledAmount", nullptr},
                                          {"commission", nullptr},
                                          {"tax", nullptr},
                                          {"filledAt", nullptr},
                                          {"settlementDate", nullptr}}}}})},
               {"nextCursor", nullptr},
               {"hasNext", false}}}})};
    }
};

}  // namespace

TEST_CASE("order rules: only TQQQ, QQQ and SQQQ, and never without a symbol") {
    CHECK_API_ERROR(validate_order(order_body("AAPL")), 400, "symbol-not-allowed");
    CHECK_API_ERROR(validate_order(order_body("TQQQ.X")), 400, "symbol-not-allowed");
    CHECK_API_ERROR(validate_order(order_body("TQQQ,QQQ")), 400, "symbol-not-allowed");
    CHECK_API_ERROR(validate_order(order_body("ALL")), 400, "symbol-not-allowed");
    CHECK_API_ERROR(validate_order(order_body("")), 400, "symbol-not-allowed");
    json none = order_body();
    none.erase("symbol");
    CHECK_API_ERROR(validate_order(none), 400, "bad-request");
    none["symbol"] = nullptr;
    CHECK_API_ERROR(validate_order(none), 400, "bad-request");
    CHECK(validate_order(order_body("tqqq")).symbol == "TQQQ");
    CHECK(validate_order(order_body("QQQ")).symbol == "QQQ");
    CHECK(validate_order(order_body(" sqqq ")).symbol == "SQQQ");
}

TEST_CASE("order rules: side, type, quantity, price") {
    json b = order_body();
    b["side"] = "HOLD";
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");
    b = order_body();
    b["orderType"] = "STOP";
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");
    b = order_body();
    b.erase("price");
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");  // LIMIT needs a price
    b = order_body();
    b["orderType"] = "MARKET";
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");  // MARKET must not carry a price
    b = order_body();
    b["quantity"] = "1.5";
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");  // fractional only for MARKET SELL
    b = order_body();
    b["quantity"] = 0;
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");
    b["quantity"] = "-1";
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");
    b["quantity"] = 200000;
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");
    b = order_body();
    b["price"] = "55.123";
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");  // >= $1: 2 decimals
    b["price"] = "0.12345";
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");  // < $1: 4 decimals
    b["price"] = "0.1234";
    CHECK(validate_order(b).price == "0.1234");
    b["price"] = 55.1;
    CHECK(validate_order(b).price == "55.1");
    b["price"] = "55.10";
    CHECK(validate_order(b).price == "55.1");

    json sell = {{"symbol", "TQQQ"}, {"side", "SELL"}, {"orderType", "MARKET"}, {"quantity", "0.5"}};
    const ValidatedOrder v = validate_order(sell);
    CHECK(v.quantity == "0.5" && v.price.empty());
    const json toss = to_toss_order_body(v);
    CHECK(toss["timeInForce"] == "DAY" && !toss.contains("price") && toss["clientOrderId"].get<std::string>().size() == 36);
}

TEST_CASE("order rules: clientOrderId passthrough and validation") {
    json b = order_body();
    b["clientOrderId"] = "retry-key_01";
    CHECK(validate_order(b).client_order_id == "retry-key_01");
    b["clientOrderId"] = "has space";
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");
    b["clientOrderId"] = std::string(37, 'a');
    CHECK_API_ERROR(validate_order(b), 400, "bad-request");
}

TEST_CASE("an order for another symbol, or for none, never reaches Toss") {
    World w;
    CHECK_API_ERROR(w.trading.place_order(A, order_body("AAPL")), 400, "symbol-not-allowed");
    json none = order_body();
    none.erase("symbol");
    CHECK_API_ERROR(w.trading.place_order(A, none), 400, "bad-request");
    CHECK(w.toss_http.requests.empty());
}

TEST_CASE("an order goes out and is recorded for the symbol it names") {
    for (const std::string symbol : {"TQQQ", "QQQ", "SQQQ"}) {
        World w;
        w.trading.place_order(A, order_body(symbol));
        const HttpRequest* req = w.toss_http.last("POST", "/api/v1/orders");
        CHECK(req != nullptr && json::parse(req->body)["symbol"] == symbol);
        CHECK(w.store.order(A, "ord-1")->symbol == symbol);
    }
}

TEST_CASE("kill switch blocks new orders before any Toss call") {
    World w;
    w.store.set_kill_switch(A, true, 1);
    for (const std::string symbol : {"TQQQ", "QQQ", "SQQQ"}) {
        CHECK_API_ERROR(w.trading.place_order(A, order_body(symbol)), 423, "kill-switch-active");
    }
    CHECK(w.toss_http.count("POST", "/api/v1/orders") == 0);
    CHECK(w.toss_http.requests.empty());
}

TEST_CASE("order passes through when kill switch is off") {
    World w;
    const json res = w.trading.place_order(A, order_body());
    CHECK(res["orderId"] == "ord-1");
    const HttpRequest* req = w.toss_http.last("POST", "/api/v1/orders");
    CHECK(req != nullptr);
    if (req) {
        const json sent = json::parse(req->body);
        CHECK(sent["symbol"] == "TQQQ" && sent["price"] == "55.12" && sent["quantity"] == "2");
        CHECK(header_of(*req, "Authorization") == "Bearer tok-1");
        CHECK(header_of(*req, "X-Tossinvest-Account") == "7");
    }
    CHECK(w.store.order(A, "ord-1").has_value());
    CHECK(!w.store.order(B, "ord-1").has_value());
}

TEST_CASE("the client secret is only sent to the token endpoint") {
    World w;
    w.trading.place_order(A, order_body());
    for (const auto& r : w.toss_http.requests) {
        const bool leaks = r.body.find(kSecret) != std::string::npos || r.path.find(kSecret) != std::string::npos;
        CHECK(!leaks || r.path == "/oauth2/token");
    }
    const auto creds = w.store.credentials(A);
    CHECK(creds->access_token_enc.has_value() && creds->access_token_enc->find("tok-1") == std::string::npos);
}

TEST_CASE("kill switch still allows cancel; activation can cancel open orders") {
    World w;
    w.store.set_kill_switch(A, true, 1);
    CHECK(w.trading.cancel_order(A, "open-1")["orderId"] == "cxl-1");

    World w2;
    // After the cancel: gone from the OPEN list, CANCELED in the CLOSED list.
    auto& lists = w2.toss_http.scripted["GET /api/v1/orders"];
    json closed = json::parse(lists.front().body);
    closed["result"]["orders"][0]["status"] = "CANCELED";
    lists.push_back(ok({{"result", {{"orders", json::array()}, {"nextCursor", nullptr}, {"hasNext", false}}}}));
    lists.push_back(ok(closed));
    auto sub = w2.hub.subscribe(A);
    const json state = w2.trading.set_kill_switch(A, true, true);
    CHECK(state["active"] == true);
    CHECK(state["canceled"] == json::array({"open-1"}));
    CHECK(state["failed"].empty());
    CHECK(w2.toss_http.count("POST", "/api/v1/orders/open-1/cancel") == 1);
    CHECK(w2.store.settings(A).kill_switch);
    CHECK(!w2.store.settings(B).kill_switch);
    const auto events = sub->drain(std::chrono::milliseconds(50));
    CHECK(events.has_value() && events->find("event: killswitch") != std::string::npos);
    CHECK_API_ERROR(w2.trading.place_order(A, order_body()), 423, "kill-switch-active");
    CHECK(w2.toss_http.count("POST", "/api/v1/orders") == 1);  // only the cancel, no new order

    w2.trading.set_kill_switch(A, false, false);
    CHECK(w2.trading.place_order(A, order_body())["orderId"] == "ord-1");
}

TEST_CASE("modify/cancel only touch this user's orders of the three symbols") {
    World w;
    // Not in the store and not among the user's open orders.
    CHECK_API_ERROR(w.trading.cancel_order(A, "aapl-1"), 404, "not-found");
    const json new_price = {{"price", "10.00"}};
    CHECK_API_ERROR(w.trading.modify_order(A, "aapl-1", new_price), 404, "not-found");
    CHECK(w.toss_http.count("POST", "/api/v1/orders/aapl-1") == 0);
    // Another user's known order id is not visible to Bob either.
    w.trading.place_order(A, order_body());
    CHECK_API_ERROR(w.trading.cancel_order(B, "ord-1"), 409, "credentials-missing");
    CHECK(w.toss_http.count("POST", "/api/v1/orders/ord-1") == 0);
}

TEST_CASE("a token rejected after someone else refreshed it does not trigger another re-issue") {
    World w;
    auto client = w.registry.get(A);
    const TossAuth first = client->auth();
    CHECK(first.access_token == "tok-1");
    CHECK(client->auth("tok-from-before").access_token == "tok-1");
    CHECK(w.toss_http.count("POST", "/oauth2/token") == 1);
}

TEST_CASE("Toss rejection codes become user-facing errors") {
    World w;
    w.toss_http.scripted["POST /api/v1/orders"] = {
        {422, R"({"error":{"requestId":"r","code":"prerequisite-required","message":""}})", {}}};
    bool checked = false;
    try {
        w.trading.place_order(A, order_body());
    } catch (const ApiError& e) {
        checked = e.status() == 422 && e.code() == "prerequisite-required" &&
                  std::string(e.what()).find("사전 요건") != std::string::npos;
    }
    CHECK(checked);
    w.toss_http.scripted["POST /api/v1/orders"] = {
        {409, R"({"error":{"requestId":"r","code":"opposite-pending-order-exists","message":"x"}})", {}}};
    CHECK_API_ERROR(w.trading.place_order(A, order_body()), 409, "opposite-pending-order-exists");
}

TEST_CASE("expired token is re-issued once and the call retried") {
    World w;
    w.toss_http.scripted["POST /oauth2/token"] = {
        ok({{"access_token", "tok-1"}, {"token_type", "Bearer"}, {"expires_in", 86400}}),
        ok({{"access_token", "tok-2"}, {"token_type", "Bearer"}, {"expires_in", 86400}})};
    w.toss_http.scripted["GET /api/v1/buying-power"] = {
        {401, R"({"error":{"requestId":"r","code":"expired-token","message":""}})", {}},
        ok({{"result", {{"currency", "USD"}, {"cashBuyingPower", "1234.5"}}}})};
    auto client = w.registry.get(A);
    const json bp = client->buying_power_usd();
    CHECK(bp["cashBuyingPower"] == "1234.5");
    CHECK(w.toss_http.count("POST", "/oauth2/token") == 2);
    const HttpRequest* last = w.toss_http.last("GET", "/api/v1/buying-power");
    CHECK(last && header_of(*last, "Authorization") == "Bearer tok-2");
}

TEST_CASE("user without credentials gets credentials-missing, not another user's client") {
    World w;
    CHECK_API_ERROR(w.trading.place_order(B, order_body()), 409, "credentials-missing");
    CHECK(w.toss_http.requests.empty());
}

TEST_MAIN
