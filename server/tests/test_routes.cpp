// The HTTP API as browsers see it, above all what a web page loaded before QQQ and SQQQ existed gets: it names no
// symbol and shows everything it receives as TQQQ.

#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "api/routes.h"
#include "auth/access.h"
#include "crypto/secret_box.h"
#include "db/store.h"
#include "jwt_support.h"
#include "market/candle_cache.h"
#include "market/candle_history.h"
#include "notify/outage.h"
#include "notify/telegram.h"
#include "realtime/event_hub.h"
#include "service/streams.h"
#include "service/trading.h"
#include "test_support.h"
#include "toss/client.h"
#include "toss/transport.h"
#include "util/time.h"

using namespace tqtr;
using namespace tq_test;
using json = nlohmann::json;

namespace {

const std::string A = "alice@example.com";
const std::string B = "bob@example.com";  // has no credentials
const std::map<std::string, std::string> kPrices = {{"TQQQ", "50"}, {"QQQ", "600"}, {"SQQQ", "15"}, {"AAPL", "200"}};

HttpResponse ok(const json& result) { return {200, json{{"result", result}}.dump(), {}}; }

// Answers market data for whatever symbol the request names, with that symbol's price.
class MarketSim : public HttpTransport {
public:
    std::atomic<int> candle_requests{0};
    std::function<void()> on_token;  // runs while a token is being issued
    HttpResponse send(const HttpRequest& req) override {
        const std::string path = req.path.substr(0, req.path.find('?'));
        if (path == "/oauth2/token") {
            if (on_token) on_token();
            return {200, json{{"access_token", "tok"}, {"token_type", "Bearer"}, {"expires_in", 86400}}.dump(), {}};
        }
        if (path == "/api/v1/accounts") {
            return ok(json::array({{{"accountNo", "1"}, {"accountSeq", 7}, {"accountType", "BROKERAGE"}}}));
        }
        const std::string symbol = parameter(req.path, path == "/api/v1/prices" ? "symbols" : "symbol");
        if (path == "/api/v1/orders" && req.method == "POST") return ok({{"orderId", "placed"}});
        if (path == "/api/v1/orders") {
            json list = json::array();
            for (const auto& [name, price] : kPrices) {
                if (!symbol.empty() && symbol != name) continue;
                list.push_back({{"orderId", "open-" + name},
                                {"symbol", name},
                                {"side", "BUY"},
                                {"orderType", "LIMIT"},
                                {"status", "PENDING"},
                                {"price", price},
                                {"quantity", "1"},
                                {"orderedAt", "2026-12-16T23:31:00.000+09:00"},
                                {"execution", {{"filledQuantity", "0"}}}});
            }
            return ok({{"orders", list}, {"nextCursor", nullptr}, {"hasNext", false}});
        }
        if (path == "/api/v1/holdings") {
            json items = json::array();
            for (const auto& [name, price] : kPrices) {
                if (name == "SQQQ" || (!symbol.empty() && symbol != name)) continue;
                items.push_back({{"symbol", name}, {"quantity", "3"}, {"lastPrice", price}});
            }
            return ok({{"items", items}});
        }
        const auto known = kPrices.find(symbol);
        if (known == kPrices.end()) return {404, R"({"error":{"code":"not-found","message":""}})", {}};
        const std::string& price = known->second;
        const std::string at = "2026-12-16T23:31:00.000+09:00";
        if (path == "/api/v1/prices") {
            return ok(json::array({{{"symbol", symbol}, {"lastPrice", price}, {"timestamp", at}}}));
        }
        if (path == "/api/v1/orderbook") {
            const json level = {{"price", price}, {"volume", "10"}};
            return ok({{"timestamp", at}, {"asks", json::array({level})}, {"bids", json::array({level})}});
        }
        if (path == "/api/v1/trades") {
            return ok(json::array({{{"price", price}, {"volume", "3"}, {"timestamp", at}}}));
        }
        if (path == "/api/v1/candles") {
            ++candle_requests;
            json candles = json::array();
            for (const char* end : {"2026-12-16T23:31:00.000+09:00", "2026-12-16T23:30:00.000+09:00"}) {
                candles.push_back({{"timestamp", end},
                                   {"openPrice", price},
                                   {"highPrice", price},
                                   {"lowPrice", price},
                                   {"closePrice", price},
                                   {"volume", "1"},
                                   {"currency", "USD"}});
            }
            return ok({{"candles", candles}, {"nextBefore", nullptr}});
        }
        return {404, R"({"error":{"code":"not-found","message":""}})", {}};
    }

private:
    static std::string parameter(const std::string& path, const std::string& name) {
        const std::size_t at = path.find(name + "=");
        if (at == std::string::npos) return {};
        const std::size_t start = at + name.size() + 1;
        return path.substr(start, path.find('&', start) - start);
    }
};

struct Answer {
    int status = 0;
    json body;
};

struct Api {
    SecretBox box{std::string(32, 'k')};
    Store store{":memory:"};
    MarketSim toss;
    TossRegistry registry{toss, store, box};
    EventHub hub;
    Telegram telegram{"", nullptr};
    TradingService trading{store, registry, hub, telegram};
    OutageMonitor outage{[](const std::string&, const std::string&) {}};
    StreamManager streams{"ws://127.0.0.1:1", registry, trading, hub, outage};
    CandleCache cache{":memory:", [this](const std::string& user) -> std::optional<int64_t> {
                          const auto credentials = store.credentials(user);
                          if (!credentials) return std::nullopt;
                          return credentials->updated_at;
                      }};
    CandleHistory candles;
    PublicKey signer = make_rsa();
    StaticKeys keys;
    AccessAuthenticator auth{AccessConfig{"team.example.com", {"api-aud"}, {}, ""}, keys};
    AppContext ctx{store, auth, registry, trading, streams, hub, telegram, box, candles};
    httplib::Server server;
    int port = 0;
    std::thread thread;

    explicit Api(HistoryLimits limits = {}) : candles(cache, limits) {
        keys.keys["k1"] = signer;
        store.ensure_user(A, 1);
        store.save_credentials(A, "client", box.seal("secret", "secret:" + A), 1);
        register_routes(server, ctx);
        port = server.bind_to_any_port("127.0.0.1");
        thread = std::thread([this] { server.listen_after_bind(); });
        server.wait_until_ready();
    }
    ~Api() {
        server.stop();
        thread.join();
    }

    Answer get(const std::string& path, const std::string& user = A) {
        httplib::Client client("127.0.0.1", port);
        client.set_read_timeout(3, 0);
        return answer(client.Get(path, headers(user)));
    }
    Answer post(const std::string& path, const json& body, const std::string& user = A) {
        httplib::Client client("127.0.0.1", port);
        return answer(client.Post(path, headers(user), body.dump(), "application/json"));
    }
    Answer del(const std::string& path, const std::string& user = A) {
        httplib::Client client("127.0.0.1", port);
        return answer(client.Delete(path, headers(user)));
    }

private:
    httplib::Headers headers(const std::string& user) const {
        return {{"Cf-Access-Jwt-Assertion",
                 make_token(signer.get(), header_for("k1"),
                            {{"iss", "https://team.example.com"}, {"aud", json::array({"api-aud"})},
                             {"exp", now_s() + 600}, {"email", user}})}};
    }
    static Answer answer(const httplib::Result& r) {
        if (!r) return {};
        return {r->status, json::parse(r->body, nullptr, false)};
    }
};

}  // namespace

TEST_CASE("market data without a symbol is TQQQ, with one it is that symbol's") {
    Api api;
    const std::map<std::string, double> expected = {
        {"", 50}, {"&symbol=", 50}, {"&symbol=TQQQ", 50}, {"&symbol=QQQ", 600}, {"&symbol=sqqq", 15}};
    for (const auto& [symbol, price] : expected) {
        const Answer last = api.get("/api/market/price?x=1" + symbol);
        CHECK(last.status == 200 && last.body["lastPrice"] == price);
        const Answer book = api.get("/api/market/orderbook?x=1" + symbol);
        CHECK(book.status == 200 && book.body["asks"][0]["price"] == price);
        const Answer trades = api.get("/api/market/trades?count=50" + symbol);
        CHECK(trades.status == 200 && trades.body["trades"][0]["price"] == price);
        const Answer candles = api.get("/api/market/candles?interval=1m&pages=3" + symbol);
        CHECK(candles.status == 200 && candles.body["candles"][0]["close"] == price);
        for (const Answer& a : {last, book, trades, candles}) {
            CHECK(a.body["symbol"] == (price == 50 ? "TQQQ" : price == 600 ? "QQQ" : "SQQQ"));
        }
    }
}

TEST_CASE("symbols outside the list are refused before Toss is asked") {
    Api api;
    for (const std::string path : {"/api/market/price", "/api/market/orderbook", "/api/market/trades",
                                   "/api/market/candles", "/api/drawings"}) {
        for (const std::string symbol : {"AAPL", "TQQQX", "TQQQ%2CQQQ"}) {
            const Answer a = api.get(path + "?symbol=" + symbol);
            CHECK(a.status == 400 && a.body["error"]["code"] == "symbol-not-allowed");
        }
    }
    CHECK(api.post("/api/drawings", {{"symbol", "AAPL"}, {"data", 1}}).status == 400);
}

TEST_CASE("candle requests are checked") {
    Api api;
    const Answer older = api.get("/api/market/candles?symbol=QQQ&interval=5m&count=100&before=1781000000");
    CHECK(older.status == 200 && older.body["more"] == false && older.body.contains("revision"));
    for (const std::string query : {"interval=3m", "count=0", "count=5000", "before=-5", "before=x", "pages=11"}) {
        CHECK(api.get("/api/market/candles?" + query).status == 400);
    }
}

TEST_CASE("stored bars are only for the user and the credentials they were received with") {
    Api api;
    const int64_t second_bar = *parse_iso8601_ms("2026-12-16T14:30:00Z") / 1000;
    const std::string path = "/api/market/candles?interval=1m&count=10&before=" + std::to_string(second_bar);
    const json credentials = {{"clientId", "client"}, {"clientSecret", "secret"}};
    CHECK(api.get(path).body["candles"].size() == 1);
    CHECK(api.get(path).body["candles"].size() == 1);
    CHECK(api.toss.candle_requests == 1);  // the second answer is a stored one

    const Answer without = api.get(path, B);
    CHECK(without.status == 409 && without.body["error"]["code"] == "credentials-missing");
    CHECK(api.post("/api/credentials", credentials, B).status == 200);
    CHECK(api.get(path, B).body["candles"].size() == 1);
    CHECK(api.toss.candle_requests == 2);

    CHECK(api.post("/api/credentials", credentials).status == 200);
    CHECK(api.get(path).body["candles"].size() == 1);
    CHECK(api.toss.candle_requests == 3);
    CHECK(api.del("/api/credentials").status == 200);
    CHECK(api.get(path).status == 409);
    CHECK(api.get(path, B).body["candles"].size() == 1);
    CHECK(api.toss.candle_requests == 3);  // Bob's are still there
}

// Waiting for the token holds an HTTP thread as much as waiting for the bars does.
TEST_CASE("candle requests that wait for a token count against the limit") {
    HistoryLimits one;
    one.max_running = 1;
    one.max_waiting = 0;
    Api api(one);
    std::promise<void> asked;
    std::promise<void> issued;
    api.toss.on_token = [&] {
        asked.set_value();
        issued.get_future().wait();
    };
    const std::string path = "/api/market/candles?interval=1m&count=10";
    Answer first;
    std::thread waiting([&] { first = api.get(path); });
    asked.get_future().wait();
    const Answer second = api.get(path);
    issued.set_value();
    waiting.join();
    CHECK(second.status == 503 && second.body["error"]["code"] == "busy");
    CHECK(first.status == 200);
}

// The page loaded before this server was deployed shows orders, holdings, fills and statistics without a symbol.
TEST_CASE("orders and results without a symbol are TQQQ's alone, ALL has the three symbols") {
    Api api;
    int64_t at = 1000;
    for (const auto& [name, price] : kPrices) {
        for (const std::string side : {"BUY", "SELL"}) {
            FillSnapshot s;
            s.order_id = side + "-" + name;
            s.symbol = name;
            s.side = side;
            s.cum_quantity = side == "BUY" ? 2 : 1;
            s.cum_amount = s.cum_quantity * std::stod(price) + (side == "BUY" ? 0 : 1);  // sold for $1 more
            s.filled_at = at += 1000;
            s.source = "rest";
            api.store.record_fill_snapshot(A, s);
        }
    }

    for (const std::string query : {"", "?symbol=TQQQ"}) {
        const Answer orders = api.get("/api/orders" + query);
        CHECK(orders.body["orders"].size() == 1 && orders.body["orders"][0]["orderId"] == "open-TQQQ");
        const Answer holdings = api.get("/api/account/holdings" + query);
        CHECK(holdings.body["position"]["quantity"] == 3 && holdings.body["position"]["lastPrice"] == 50);
        const Answer fills = api.get("/api/fills" + query);
        CHECK(fills.body["fills"].size() == 2 && fills.body["fills"][0]["orderId"] == "BUY-TQQQ");
        const Answer stats = api.get("/api/stats" + query);
        CHECK(stats.body["periods"]["all"]["tradeCount"] == 1);
        CHECK(stats.body["position"]["quantity"] == 1 && stats.body["position"]["averagePrice"] == 50);
        CHECK(stats.body["unmatchedSellQuantity"] == 0);
    }

    CHECK(api.get("/api/orders?symbol=ALL").body["orders"].size() == 3);
    const Answer holdings = api.get("/api/account/holdings?symbol=ALL");
    CHECK(holdings.body["positions"].size() == 2);
    CHECK(holdings.body["positions"][0]["symbol"] == "TQQQ" && holdings.body["positions"][1]["symbol"] == "QQQ");
    CHECK(api.get("/api/fills?symbol=ALL").body["fills"].size() == 6);
    const Answer stats = api.get("/api/stats?symbol=ALL");
    CHECK(stats.body["symbol"] == "ALL" && stats.body["periods"]["all"]["tradeCount"] == 3);
    CHECK(stats.body["positions"].size() == 3);
    CHECK(api.get("/api/stats?symbol=QQQ").body["position"]["averagePrice"] == 600);
    CHECK(api.get("/api/stats?symbol=AAPL").status == 400);
}

TEST_CASE("an order has to name its symbol") {
    Api api;
    json order = {{"side", "BUY"}, {"orderType", "LIMIT"}, {"quantity", 1}, {"price", "50"}};
    CHECK(api.post("/api/orders", order).body["error"]["code"] == "bad-request");
    order["symbol"] = "AAPL";
    CHECK(api.post("/api/orders", order).body["error"]["code"] == "symbol-not-allowed");
    order["symbol"] = "QQQ";
    CHECK(api.post("/api/orders", order).body["orderId"] == "placed");
}

TEST_CASE("drawings are kept per symbol, and those without a symbol are TQQQ's") {
    Api api;
    CHECK(api.post("/api/drawings", {{"data", {{"mine", "tqqq"}}}}).body["symbol"] == "TQQQ");
    CHECK(api.post("/api/drawings", {{"symbol", "QQQ"}, {"data", {{"mine", "qqq"}}}}).status == 200);
    CHECK(api.get("/api/drawings").body["data"]["mine"] == "tqqq");
    CHECK(api.get("/api/drawings?symbol=TQQQ").body["data"]["mine"] == "tqqq");
    CHECK(api.get("/api/drawings?symbol=QQQ").body["data"]["mine"] == "qqq");
    CHECK(api.get("/api/drawings?symbol=SQQQ").body["data"].is_null());
}

TEST_MAIN
