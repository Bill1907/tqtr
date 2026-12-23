// Order flow against a stateful Toss simulator: kill-switch sweep, modify, fill ingestion, credential swaps.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "crypto/secret_box.h"
#include "db/store.h"
#include "notify/telegram.h"
#include "realtime/event_hub.h"
#include "service/trading.h"
#include "test_support.h"
#include "toss/client.h"
#include "toss/normalize.h"
#include "toss/transport.h"
#include "util/time.h"

using namespace tqtr;
using namespace std::chrono_literals;
using json = nlohmann::json;

namespace {

const std::string A = "alice@example.com";
constexpr int64_t kMinute = 60 * 1000;

struct SimOrder {
    std::string id;
    std::string symbol = "TQQQ";
    std::string side = "BUY";
    std::string status = "PENDING";
    std::string price = "50.00";
    int quantity = 10;
    int filled = 0;
    double amount = 0;
    std::optional<int64_t> filled_at;
    int64_t ordered_at = 0;
    bool listed = true;  // false: accepted, but GET /orders does not show it yet
    bool ended = false;  // closed although the status is PARTIAL_FILLED, e.g. a day order that expired

    bool open() const {
        return !ended && (status == "PENDING" || status == "PARTIAL_FILLED" || status == "PENDING_CANCEL" ||
                          status == "PENDING_REPLACE");
    }
    void fill(int qty, double at_price, int64_t at_ms) {
        filled += qty;
        amount += qty * at_price;
        filled_at = at_ms;
        status = filled >= quantity ? "FILLED" : "PARTIAL_FILLED";
    }
    json to_json() const {
        json none = nullptr;
        return {{"orderId", id},
                {"symbol", symbol},
                {"side", side},
                {"orderType", "LIMIT"},
                {"timeInForce", "DAY"},
                {"status", status},
                {"price", price},
                {"quantity", std::to_string(quantity)},
                {"currency", "USD"},
                {"orderedAt", utc_iso(ordered_at)},
                {"canceledAt", nullptr},
                {"execution",
                 {{"filledQuantity", std::to_string(filled)},
                  {"averageFilledPrice", filled ? json(std::to_string(amount / filled)) : none},
                  {"filledAmount", filled ? json(std::to_string(amount)) : none},
                  {"commission", nullptr},
                  {"tax", nullptr},
                  {"filledAt", filled_at ? json(utc_iso(*filled_at)) : none},
                  {"settlementDate", nullptr}}}};
    }
    // personal:order frames carry the REST order without execution.filledAt.
    json ws_event(const std::string& event) const {
        json order = to_json();
        order["execution"].erase("filledAt");
        return {{"event", event}, {"accountSeq", 7}, {"order", order}};
    }
};

HttpResponse ok(const json& body) { return {200, body.dump(), {}}; }

HttpResponse error(int status, const std::string& code) {
    return {status, json{{"error", {{"code", code}, {"message", ""}}}}.dump(), {}};
}

class TossSim : public HttpTransport {
public:
    std::map<std::string, SimOrder> orders;
    json accounts = json::array({{{"accountNo", "123"}, {"accountSeq", 7}, {"accountType", "BROKERAGE"}}});
    int expires_in = 86400;
    bool list_new_orders = true;
    bool carry_fills = false;  // a replacement order reports the original's fills as its own

    std::function<void(const HttpRequest&)> before;                                // runs while the call is in flight
    std::function<std::optional<HttpResponse>(const HttpRequest&)> respond;  // overrides the simulated answer

    HttpResponse send(const HttpRequest& req) override {
        {
            std::lock_guard<std::mutex> lock(mu_);
            requests_.push_back(req.method + " " + req.path);
        }
        if (before) before(req);
        if (respond) {
            if (auto r = respond(req)) return *r;
        }
        std::lock_guard<std::mutex> lock(mu_);
        return handle(req);
    }

    int count(const std::string& prefix) {
        std::lock_guard<std::mutex> lock(mu_);
        return static_cast<int>(std::count_if(requests_.begin(), requests_.end(),
                                              [&](const std::string& r) { return r.rfind(prefix, 0) == 0; }));
    }
    std::string last(const std::string& prefix) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto it = requests_.rbegin(); it != requests_.rend(); ++it) {
            if (it->rfind(prefix, 0) == 0) return *it;
        }
        return {};
    }
    std::vector<std::string> open_ids() {
        std::lock_guard<std::mutex> lock(mu_);
        std::vector<std::string> out;
        for (const auto& [id, o] : orders) {
            if (o.open()) out.push_back(id);
        }
        return out;
    }

private:
    HttpResponse handle(const HttpRequest& req) {
        const std::string path = req.path.substr(0, req.path.find('?'));
        if (path == "/oauth2/token") {
            return ok({{"access_token", "tok-" + std::to_string(++tokens_)},
                       {"token_type", "Bearer"},
                       {"expires_in", expires_in}});
        }
        if (path == "/api/v1/accounts") return ok({{"result", accounts}});
        if (path == "/api/v1/buying-power") return ok({{"result", {{"currency", "USD"}, {"cashBuyingPower", "1"}}}});
        if (path == "/api/v1/orders" && req.method == "GET") {
            const bool want_open = req.path.find("status=OPEN") != std::string::npos;
            const std::size_t filter = req.path.find("&symbol=");
            const std::string symbol =
                filter == std::string::npos ? "" : req.path.substr(filter + 8, req.path.find('&', filter + 1) - filter - 8);
            json list = json::array();
            for (const auto& [id, o] : orders) {
                if (o.listed && o.open() == want_open && (symbol.empty() || o.symbol == symbol)) list.push_back(o.to_json());
            }
            return ok({{"result", {{"orders", list}, {"nextCursor", nullptr}, {"hasNext", false}}}});
        }
        if (path == "/api/v1/orders") {
            SimOrder o;
            o.id = "new-" + std::to_string(++created_);
            o.symbol = json::parse(req.body)["symbol"].get<std::string>();
            o.ordered_at = now_ms();
            o.listed = list_new_orders;
            orders[o.id] = o;
            return ok({{"result", {{"orderId", o.id}}}});
        }
        const std::string rest = path.substr(std::string("/api/v1/orders/").size());
        const std::string id = rest.substr(0, rest.find('/'));
        const auto it = orders.find(id);
        if (it == orders.end()) return error(404, "order-not-found");
        SimOrder& target = it->second;
        if (!target.open()) return error(409, target.status == "FILLED" ? "already-filled" : "already-canceled");
        if (rest.substr(rest.find('/')) == "/cancel") {
            target.status = "CANCELED";
            target.listed = true;
            return ok({{"result", {{"orderId", "cxl-" + id}}}});
        }
        SimOrder next;
        next.id = id + "-mod";
        next.symbol = target.symbol;
        next.side = target.side;
        next.price = json::parse(req.body)["price"].get<std::string>();
        next.quantity = target.quantity - target.filled;
        next.ordered_at = now_ms();
        next.listed = list_new_orders;
        if (carry_fills) {
            next.quantity = target.quantity;
            next.filled = target.filled;
            next.amount = target.amount;
            next.filled_at = target.filled_at;
            if (next.filled) next.status = "PARTIAL_FILLED";
        }
        target.status = "REPLACED";
        orders[next.id] = next;
        return ok({{"result", {{"orderId", next.id}}}});
    }

    std::mutex mu_;
    std::vector<std::string> requests_;
    int tokens_ = 0;
    int created_ = 0;
};

struct World {
    SecretBox box{std::string(32, 'k')};
    Store store{":memory:"};
    TossSim toss;
    TossRegistry registry{toss, store, box};
    EventHub hub;
    Telegram telegram{"", nullptr};
    TradingService trading;

    explicit World(SweepTiming timing = {1ms, 30s}) : trading(store, registry, hub, telegram, timing) {
        store.ensure_user(A, 1);
        save_credentials("client-1", 1);
    }
    void save_credentials(const std::string& client_id, int64_t now) {
        store.save_credentials(A, client_id, box.seal("secret-of-" + client_id, "secret:" + A), now);
    }
    SimOrder& add(const std::string& id, const std::string& symbol = "TQQQ") {
        SimOrder o;
        o.id = id;
        o.symbol = symbol;
        o.ordered_at = now_ms() - 60 * kMinute;
        return toss.orders[id] = o;
    }
    double held(const std::string& symbol = "TQQQ") {
        double sum = 0;
        for (const auto& f : store.fills(A, symbol)) sum += f.side == "BUY" ? f.quantity : -f.quantity;
        return sum;
    }
    double filled_amount() {
        double sum = 0;
        for (const auto& f : store.fills(A, "TQQQ")) sum += f.amount;
        return sum;
    }
};

bool is_cancel_of(const HttpRequest& r, const std::string& id) { return r.path == "/api/v1/orders/" + id + "/cancel"; }

bool is_list(const HttpRequest& r, const std::string& status) {
    return r.path.find("?status=" + status) != std::string::npos;
}

// Keeps the first request to `path` in flight until release().
class Hold {
public:
    Hold(TossSim& toss, std::string path) : path_(std::move(path)) {
        toss.before = [this](const HttpRequest& r) {
            if (r.path != path_ || started_.exchange(true)) return;
            in_flight_.set_value();
            released_.get_future().wait();
        };
    }
    void wait_in_flight() { in_flight_.get_future().wait(); }
    void release() { released_.set_value(); }

private:
    std::string path_;
    std::atomic<bool> started_{false};
    std::promise<void> in_flight_;
    std::promise<void> released_;
};

// Runs a call whose outcome does not matter to the test.
template <typename F>
std::thread in_background(F call) {
    return std::thread([call] {
        try {
            call();
        } catch (const std::exception&) {
        }
    });
}

bool switched_on(World& w) {
    for (int i = 0; i < 100 && !w.store.settings(A).kill_switch; ++i) std::this_thread::sleep_for(10ms);
    return w.store.settings(A).kill_switch;
}

std::string str(const json& v) { return v.is_string() ? v.get<std::string>() : v.dump(); }

// "id symbol code" of each entry, sorted by id.
std::vector<std::string> outcomes(const json& list) {
    std::vector<std::string> out;
    for (const auto& o : list) {
        out.push_back(str(o["orderId"]) + " " + str(o["symbol"]) + (o.contains("code") ? " " + str(o["code"]) : ""));
    }
    std::sort(out.begin(), out.end());
    return out;
}

const std::vector<std::string> kThree = {"TQQQ", "QQQ", "SQQQ"};

const json kNewPrice = {{"price", "51.00"}};
const json kLimitBuy = {{"symbol", "TQQQ"}, {"side", "BUY"}, {"orderType", "LIMIT"}, {"quantity", 2}, {"price", "55.12"}};

}  // namespace

// ---- kill switch sweep ----------------------------------------------------------------------------

TEST_CASE("kill switch waits for an in-flight modify and cancels the replacement order") {
    World w;
    w.add("x");
    w.trading.list_orders(A, "OPEN", "");

    std::promise<void> modify_started;
    std::atomic<bool> modifying{false};
    std::atomic<bool> swept_during_modify{false};
    w.toss.before = [&](const HttpRequest& r) {
        if (r.path == "/api/v1/orders/x/modify") {
            modifying = true;
            modify_started.set_value();
            std::this_thread::sleep_for(300ms);
            modifying = false;
        } else if (modifying) {
            swept_during_modify = true;
        }
    };
    std::string replacement;
    std::thread modify([&] {
        try {
            replacement = w.trading.modify_order(A, "x", kNewPrice)["orderId"].get<std::string>();
        } catch (const std::exception&) {
        }
    });
    modify_started.get_future().wait();
    const json state = w.trading.set_kill_switch(A, true, true);
    modify.join();

    CHECK(!swept_during_modify);
    CHECK(replacement == "x-mod");
    CHECK(state["canceled"] == json::array({"x-mod"}));
    CHECK(state["failed"].empty());
    CHECK(w.toss.open_ids().empty());
}

TEST_CASE("kill switch re-reads the OPEN list when a cancel fails and cancels what is left") {
    World w;
    w.add("x");
    // The Toss app replaced x with y after the first OPEN list was read.
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (!is_cancel_of(r, "x")) return std::nullopt;
        w.toss.orders["x"].status = "REPLACED";
        w.add("y");
        return error(409, "already-modified");
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["canceled"] == json::array({"y"}));
    CHECK(state["failed"].empty());
    CHECK(w.toss.open_ids().empty());
}

TEST_CASE("kill switch retries are bounded and report orders that survived") {
    World w;
    w.add("x");
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (!is_cancel_of(r, "x")) return std::nullopt;
        return error(422, "cancel-restricted");
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["active"] == true);
    CHECK(state["canceled"].empty());
    CHECK(state["failed"].size() == 1 && state["failed"][0]["orderId"] == "x" &&
          state["failed"][0]["code"] == "cancel-restricted");
    const int attempts = w.toss.count("POST /api/v1/orders/x/cancel");
    CHECK(attempts > 1 && attempts < 10);
}

TEST_CASE("kill switch waits for a pending cancel to settle without canceling again") {
    World w;
    w.add("x");
    int open_lists = 0;
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (is_cancel_of(r, "x")) {
            w.toss.orders["x"].status = "PENDING_CANCEL";
            return ok({{"result", {{"orderId", "cxl-x"}}}});
        }
        if (r.path.find("status=OPEN") != std::string::npos && ++open_lists == 3) {
            w.toss.orders["x"].status = "CANCELED";
        }
        return std::nullopt;
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(open_lists >= 3);
    CHECK(state["canceled"] == json::array({"x"}));
    CHECK(state["failed"].empty());
    CHECK(w.toss.count("POST /api/v1/orders/x/cancel") == 1);
}

TEST_CASE("a cancel that never settles is reported instead of counted as canceled") {
    World w;
    w.add("x");
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (!is_cancel_of(r, "x")) return std::nullopt;
        w.toss.orders["x"].status = "PENDING_CANCEL";
        return ok({{"result", {{"orderId", "cxl-x"}}}});
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["canceled"].empty());
    CHECK(state["failed"].size() == 1 && state["failed"][0]["orderId"] == "x" &&
          state["failed"][0]["code"] == "cancel-pending");
}

TEST_CASE("kill switch cancels just-accepted orders the OPEN list does not show yet") {
    World w;
    w.add("x");
    w.trading.list_orders(A, "OPEN", "");
    w.toss.list_new_orders = false;
    const std::string placed = w.trading.place_order(A, kLimitBuy)["orderId"].get<std::string>();
    w.trading.modify_order(A, "x", kNewPrice);
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["canceled"] == json::array({placed, "x-mod"}));
    CHECK(state["failed"].empty());
    CHECK(w.toss.open_ids().empty());
}

TEST_CASE("kill switch retries a failing OPEN list") {
    World w;
    w.add("x");
    bool failed_once = false;
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (failed_once || r.path.find("status=OPEN") == std::string::npos) return std::nullopt;
        failed_once = true;
        return error(500, "internal-error");
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["canceled"] == json::array({"x"}));
    CHECK(state["failed"].empty());
}

// ---- kill switch: takes effect at once, always tries, reports final states ------------------------

TEST_CASE("turning the kill switch on blocks new orders while an earlier one is still in flight") {
    World w;
    const auto sub = w.hub.subscribe(A);
    Hold slow(w.toss, "/api/v1/orders");
    std::thread earlier = in_background([&] { w.trading.place_order(A, kLimitBuy); });
    slow.wait_in_flight();
    json state;
    std::thread kill = in_background([&] { state = w.trading.set_kill_switch(A, true, true); });

    CHECK(switched_on(w));
    CHECK(sub->drain(1000ms).value_or("").find("\"active\":true") != std::string::npos);
    CHECK_API_ERROR(w.trading.place_order(A, kLimitBuy), 423, "kill-switch-active");
    CHECK(w.toss.count("POST /api/v1/orders") == 1);

    slow.release();
    earlier.join();
    kill.join();
    CHECK(state["canceled"] == json::array({"new-1"}));  // the earlier order was accepted, then swept
    CHECK(w.toss.open_ids().empty());
}

TEST_CASE("new orders are refused at once during the sweep, not after it") {
    World w;
    w.add("x");
    Hold slow(w.toss, "/api/v1/orders/x/cancel");
    std::thread kill = in_background([&] { w.trading.set_kill_switch(A, true, true); });
    slow.wait_in_flight();
    auto refused = std::async(std::launch::async, [&] {
        try {
            w.trading.place_order(A, kLimitBuy);
        } catch (const ApiError& e) {
            return e.code();
        }
        return std::string("accepted");
    });
    CHECK(refused.wait_for(2s) == std::future_status::ready);
    slow.release();
    kill.join();
    CHECK(refused.get() == "kill-switch-active");
}

TEST_CASE("a modify that arrives after the kill switch waits until the sweep is over") {
    World w;
    w.add("x");
    w.add("y");
    w.trading.list_orders(A, "OPEN", "");
    Hold slow(w.toss, "/api/v1/orders/x/modify");
    std::thread first = in_background([&] { w.trading.modify_order(A, "x", kNewPrice); });
    slow.wait_in_flight();
    std::thread kill = in_background([&] { w.trading.set_kill_switch(A, true, true); });
    CHECK(switched_on(w));
    std::thread second = in_background([&] { w.trading.modify_order(A, "y", kNewPrice); });
    std::this_thread::sleep_for(200ms);
    CHECK(w.toss.count("POST /api/v1/orders/y/modify") == 0);
    slow.release();
    first.join();
    kill.join();
    second.join();
    CHECK(w.toss.open_ids().empty());
}

TEST_CASE("turning off waits for the sweep, and a later turn-on wins over it") {
    for (const bool on_again : {false, true}) {
        World w;
        w.add("x");
        Hold slow(w.toss, "/api/v1/orders/x/cancel");
        std::thread on = in_background([&] { w.trading.set_kill_switch(A, true, true); });
        slow.wait_in_flight();
        std::thread off = in_background([&] { w.trading.set_kill_switch(A, false, false); });
        std::this_thread::sleep_for(200ms);
        CHECK(w.store.settings(A).kill_switch);
        std::thread again = in_background([&] {
            if (on_again) w.trading.set_kill_switch(A, true, false);
        });
        std::this_thread::sleep_for(200ms);
        slow.release();
        on.join();
        off.join();
        again.join();
        CHECK(w.store.settings(A).kill_switch == on_again);
    }
}

TEST_CASE("known orders are canceled even when the OPEN list keeps failing") {
    World w;
    w.add("x");  // an hour old
    w.trading.list_orders(A, "OPEN", "");
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (is_list(r, "OPEN")) return error(500, "internal-error");
        return std::nullopt;
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(w.toss.open_ids().empty());
    CHECK(state["canceled"] == json::array({"x"}));
    // Orders this server does not know may still be open.
    CHECK(state["failed"].size() == 1 && state["failed"][0]["orderId"] == "" &&
          state["failed"][0]["code"] == "internal-error");
}

TEST_CASE("orders that ended partly filled are not taken for open ones when the OPEN list fails") {
    World w;
    w.add("live");
    for (const auto& [id, days] : std::map<std::string, int>{{"last-month", 30}, {"yesterday", 1}}) {
        SimOrder& o = w.add(id);
        o.ordered_at = now_ms() - days * 24 * 60 * kMinute;
        o.fill(4, 50, o.ordered_at);
        o.ended = true;
    }
    w.trading.sync(A);
    bool failed_once = false;
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (is_cancel_of(r, "yesterday")) return error(422, "cancel-restricted");  // says nothing about its state
        if (failed_once || !is_list(r, "OPEN")) return std::nullopt;
        failed_once = true;
        return error(500, "internal-error");
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(w.toss.count("POST /api/v1/orders/last-month/cancel") == 0);
    CHECK(state["canceled"] == json::array({"live"}));
    CHECK(state["failed"].empty());
}

TEST_CASE("a partly filled order that ends after its cancel is reported as canceled") {
    World w;
    w.add("x").fill(4, 50, now_ms() - kMinute);
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (!is_cancel_of(r, "x")) return std::nullopt;
        w.toss.orders["x"].ended = true;  // still PARTIAL_FILLED, now in the CLOSED list
        return ok({{"result", {{"orderId", "cxl-x"}}}});
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["canceled"] == json::array({"x"}));
    CHECK(state["failed"].empty());
}

TEST_CASE("every listed order gets a cancel even when the list used up the time budget") {
    World w(SweepTiming{1ms, 0ms});
    w.add("x");
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(w.toss.count("POST /api/v1/orders/x/cancel") == 1);
    CHECK(state["canceled"] == json::array({"x"}));
    CHECK(state["failed"].empty());
}

TEST_CASE("an order that fills before its cancel takes effect is not reported as canceled") {
    World w;
    w.add("x");
    int open_lists = 0;
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (is_cancel_of(r, "x")) {
            w.toss.orders["x"].status = "PENDING_CANCEL";
            return ok({{"result", {{"orderId", "cxl-x"}}}});
        }
        if (is_list(r, "OPEN") && ++open_lists == 2) w.toss.orders["x"].fill(10, 50, now_ms());
        return std::nullopt;
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["canceled"].empty());
    CHECK(state["failed"].size() == 1 && state["failed"][0]["orderId"] == "x" &&
          state["failed"][0]["code"] == "already-filled");
}

TEST_CASE("a cancel whose answer was lost is reported as canceled once Toss shows it") {
    World w;
    w.add("x");
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (!is_cancel_of(r, "x") || w.toss.orders["x"].status != "PENDING") return std::nullopt;
        w.toss.orders["x"].status = "CANCELED";
        return error(500, "internal-error");
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["canceled"] == json::array({"x"}));
    CHECK(state["failed"].empty());
}

TEST_CASE("an accepted cancel is not reported as canceled while no list shows the order") {
    World w;
    w.toss.list_new_orders = false;
    const std::string placed = w.trading.place_order(A, kLimitBuy)["orderId"].get<std::string>();
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (!is_cancel_of(r, placed)) return std::nullopt;
        return ok({{"result", {{"orderId", "cxl"}}}});  // accepted, but the broker may still refuse it
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(state["canceled"].empty());
    CHECK(state["failed"].size() == 1 && state["failed"][0]["orderId"] == placed &&
          state["failed"][0]["code"] == "cancel-pending");
}

// ---- several symbols ------------------------------------------------------------------------------

TEST_CASE("the kill switch covers all three symbols, reading the OPEN list once per pass") {
    World w;
    w.add("t", "TQQQ");
    w.add("q", "QQQ");
    w.add("s", "SQQQ");
    w.add("apple", "AAPL");
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK((outcomes(state["canceledOrders"]) == std::vector<std::string>{"q QQQ", "s SQQQ", "t TQQQ"}));
    CHECK((state["canceled"] == json::array({"q", "s", "t"})));
    CHECK(state["failed"].empty());
    // The order of another stock in the same account stays.
    CHECK((w.toss.open_ids() == std::vector<std::string>{"apple"}));
    CHECK(w.toss.count("GET /api/v1/orders?status=OPEN") == 2);
    CHECK(w.toss.count("GET /api/v1/orders?status=OPEN&limit=100&symbol=") == 0);
    for (const std::string& symbol : kThree) {
        json order = kLimitBuy;
        order["symbol"] = symbol;
        CHECK_API_ERROR(w.trading.place_order(A, order), 423, "kill-switch-active");
    }
    CHECK(w.toss.count("POST /api/v1/orders/apple") == 0);
}

TEST_CASE("an order that cannot be canceled does not keep the other symbols from being canceled") {
    World w;
    w.add("t", "TQQQ");
    w.add("q", "QQQ");
    w.add("s", "SQQQ");
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (is_cancel_of(r, "q")) return error(422, "cancel-restricted");
        if (is_cancel_of(r, "s")) w.toss.orders["s"].fill(10, 15, now_ms());
        return std::nullopt;
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK((outcomes(state["canceledOrders"]) == std::vector<std::string>{"t TQQQ"}));
    CHECK((outcomes(state["failed"]) == std::vector<std::string>{"q QQQ cancel-restricted", "s SQQQ already-filled"}));
    CHECK((w.toss.open_ids() == std::vector<std::string>{"q"}));
}

TEST_CASE("without an OPEN list the known orders of every symbol are canceled") {
    World w;
    w.add("t", "TQQQ");
    w.add("q", "QQQ");
    w.add("s", "SQQQ");
    w.trading.list_orders(A, "OPEN", "");
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (is_list(r, "OPEN")) return error(500, "internal-error");
        return std::nullopt;
    };
    const json state = w.trading.set_kill_switch(A, true, true);
    CHECK(w.toss.open_ids().empty());
    CHECK((outcomes(state["canceledOrders"]) == std::vector<std::string>{"q QQQ", "s SQQQ", "t TQQQ"}));
    CHECK((outcomes(state["failed"]) == std::vector<std::string>{" null internal-error"}));
}

TEST_CASE("modify and cancel go by the symbol recorded for the order") {
    World w;
    w.add("q", "QQQ");
    w.add("apple", "AAPL");
    CHECK(w.trading.modify_order(A, "q", kNewPrice)["orderId"] == "q-mod");
    CHECK(w.store.order(A, "q-mod")->symbol == "QQQ");
    CHECK(w.trading.cancel_order(A, "q-mod")["orderId"] == "cxl-q-mod");

    CHECK_API_ERROR(w.trading.modify_order(A, "apple", kNewPrice), 404, "not-found");
    CHECK_API_ERROR(w.trading.cancel_order(A, "apple"), 404, "not-found");
    // Even one that got into the records.
    OrderRecord recorded = order_record_from(w.toss.orders["apple"].to_json());
    w.store.upsert_order(A, recorded, 1);
    CHECK_API_ERROR(w.trading.cancel_order(A, "apple"), 404, "not-found");
    CHECK((w.toss.open_ids() == std::vector<std::string>{"apple"}));
}

TEST_CASE("orders are listed for one symbol or for all three") {
    World w;
    w.add("t", "TQQQ");
    w.add("q", "QQQ");
    w.add("apple", "AAPL");
    CHECK(w.trading.list_orders(A, "OPEN", "")["orders"].size() == 2);
    const json tqqq = w.trading.list_orders(A, "OPEN", "TQQQ")["orders"];
    CHECK(tqqq.size() == 1 && tqqq[0]["orderId"] == "t" && tqqq[0]["symbol"] == "TQQQ");
    CHECK(!w.store.order(A, "apple").has_value());
}

TEST_CASE("closed orders of other symbols do not crowd those of the three symbols out of the list") {
    World w;
    for (const std::string& symbol : kThree) w.add("done-" + symbol, symbol).fill(10, 50, now_ms());
    // The first page of the whole account holds other symbols only.
    w.toss.respond = [](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (r.path.find("status=CLOSED") == std::string::npos || r.path.find("&symbol=") != std::string::npos) {
            return std::nullopt;
        }
        return ok({{"result", {{"orders", json::array()}, {"nextCursor", "more"}, {"hasNext", true}}}});
    };
    CHECK(w.trading.list_orders(A, "CLOSED", "")["orders"].size() == 3);
    const json qqq = w.trading.list_orders(A, "CLOSED", "QQQ")["orders"];
    CHECK(qqq.size() == 1 && qqq[0]["orderId"] == "done-QQQ");
}

TEST_CASE("a sync records each symbol's fills under that symbol, from the whole history the first time") {
    World w;
    for (const std::string& symbol : kThree) {
        SimOrder& o = w.add("old-" + symbol, symbol);
        o.ordered_at = now_ms() - 400LL * 24 * 60 * kMinute;
        o.fill(10, symbol == "QQQ" ? 600 : 50, o.ordered_at);
    }
    w.add("apple", "AAPL").fill(10, 200, now_ms() - kMinute);
    w.trading.sync(A);
    for (const std::string& symbol : kThree) {
        CHECK_NEAR(w.held(symbol), 10, 1e-9);
        const std::string asked = w.toss.last("GET /api/v1/orders?status=CLOSED&limit=100&symbol=" + symbol);
        CHECK(!asked.empty() && asked.find("from=") == std::string::npos);
    }
    CHECK_NEAR(w.held("AAPL"), 0, 1e-9);
    w.trading.sync(A);
    for (const std::string& symbol : kThree) {
        CHECK_NEAR(w.held(symbol), 10, 1e-9);
        CHECK(w.toss.last("GET /api/v1/orders?status=CLOSED&limit=100&symbol=" + symbol).find("from=") != std::string::npos);
    }
}

TEST_CASE("a history that cannot be read does not lose the other symbols' and is read in full next time") {
    World w;
    for (const std::string& symbol : kThree) w.add("x-" + symbol, symbol).fill(10, 50, now_ms() - kMinute);
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (is_list(r, "CLOSED") && r.path.find("&symbol=QQQ") != std::string::npos) return error(500, "internal-error");
        return std::nullopt;
    };
    CHECK_API_ERROR(w.trading.sync(A), 502, "internal-error");
    CHECK_NEAR(w.held("TQQQ"), 10, 1e-9);
    CHECK_NEAR(w.held("QQQ"), 0, 1e-9);
    CHECK_NEAR(w.held("SQQQ"), 10, 1e-9);
    CHECK(!w.store.settings(A).last_sync_at.has_value());
    w.toss.respond = nullptr;
    w.trading.sync(A);
    CHECK_NEAR(w.held("QQQ"), 10, 1e-9);
    CHECK_NEAR(w.held("TQQQ"), 10, 1e-9);
}

TEST_CASE("inherited fills are counted once for every symbol, even when several orders are modified at a time") {
    World w;
    w.toss.carry_fills = true;
    for (const std::string& symbol : kThree) w.add("x-" + symbol, symbol).fill(4, 50, now_ms() - 30 * kMinute);
    w.trading.list_orders(A, "OPEN", "");
    for (const std::string& symbol : kThree) w.trading.modify_order(A, "x-" + symbol, kNewPrice);
    for (const std::string& symbol : kThree) {
        SimOrder& y = w.toss.orders["x-" + symbol + "-mod"];
        y.fill(6, 51, now_ms());
        w.trading.on_order_event(A, y.ws_event("FILL"));
    }
    w.trading.sync(A);
    for (const std::string& symbol : kThree) CHECK_NEAR(w.held(symbol), 10, 1e-9);
}

// ---- fills of replacement orders ------------------------------------------------------------------

TEST_CASE("fills a replacement order inherits from the original are not counted twice") {
    World w;
    w.toss.carry_fills = true;
    w.add("x").fill(4, 50, now_ms() - 30 * kMinute);
    w.trading.list_orders(A, "OPEN", "");
    CHECK_NEAR(w.held(), 4, 1e-9);

    w.trading.modify_order(A, "x", kNewPrice);
    w.trading.list_orders(A, "OPEN", "");
    CHECK_NEAR(w.held(), 4, 1e-9);

    // A second modify keeps the chain intact, and the replacement's own fills still count.
    w.trading.modify_order(A, "x-mod", kNewPrice);
    w.trading.list_orders(A, "OPEN", "");
    CHECK_NEAR(w.held(), 4, 1e-9);
    w.toss.orders["x-mod-mod"].fill(6, 51, now_ms());
    w.trading.sync(A);
    CHECK_NEAR(w.held(), 10, 1e-9);
    CHECK_NEAR(w.filled_amount(), 4 * 50 + 6 * 51, 1e-3);
}

TEST_CASE("an inherited fill first seen over WS is corrected once REST proves when it happened") {
    World w;
    w.toss.carry_fills = true;
    w.add("x").fill(4, 50, now_ms() - 30 * kMinute);
    w.trading.list_orders(A, "OPEN", "");
    w.trading.modify_order(A, "x", kNewPrice);
    w.trading.on_order_event(A, w.toss.orders["x-mod"].ws_event("PENDING"));  // no filledAt: cannot be told apart
    w.trading.list_orders(A, "OPEN", "");
    CHECK_NEAR(w.held(), 4, 1e-9);
}

// Filling the rest right after the modify leaves no snapshot whose quantity equals the original's, but the total
// then exceeds what was ordered.
TEST_CASE("inherited fills are recognized when the total exceeds the ordered quantity") {
    for (const bool partial_event_first : {false, true}) {
        World w;
        w.toss.carry_fills = true;
        w.add("x").fill(4, 50, now_ms() - 30 * kMinute);
        w.trading.list_orders(A, "OPEN", "");
        w.trading.modify_order(A, "x", kNewPrice);
        SimOrder& y = w.toss.orders["x-mod"];
        y.fill(1, 51, now_ms());
        if (partial_event_first) w.trading.on_order_event(A, y.ws_event("PARTIAL_FILL"));  // 4 + 5: undecided
        y.fill(5, 51, now_ms());
        w.trading.on_order_event(A, y.ws_event("FILL"));
        CHECK_NEAR(w.held(), 10, 1e-9);
        CHECK_NEAR(w.filled_amount(), 4 * 50 + 6 * 51, 1e-3);
        for (const auto& f : w.store.fills(A, "TQQQ")) CHECK_NEAR(f.price, f.order_id == "x" ? 50 : 51, 1e-3);
        w.trading.sync(A);
        CHECK_NEAR(w.held(), 10, 1e-9);
        CHECK_NEAR(w.filled_amount(), 4 * 50 + 6 * 51, 1e-3);
    }
}

TEST_CASE("a chain of modifies is measured against the first order's quantity") {
    for (const bool middle_seen : {false, true}) {
        World w;
        w.toss.carry_fills = true;
        w.add("x").fill(4, 50, now_ms() - 30 * kMinute);
        w.trading.list_orders(A, "OPEN", "");
        w.trading.modify_order(A, "x", kNewPrice);
        if (middle_seen) w.trading.on_order_event(A, w.toss.orders["x-mod"].ws_event("PENDING"));
        w.trading.modify_order(A, "x-mod", kNewPrice);
        SimOrder& z = w.toss.orders["x-mod-mod"];
        z.fill(6, 51, now_ms());
        w.trading.on_order_event(A, z.ws_event("FILL"));
        CHECK_NEAR(w.held(), 10, 1e-9);
        CHECK_NEAR(w.filled_amount(), 4 * 50 + 6 * 51, 1e-3);
    }
}

TEST_CASE("the record of a refused modify does not take fills away from the orders before it") {
    World w;  // Toss does not carry fills over
    w.add("x").fill(3, 50, now_ms() - 30 * kMinute);
    w.trading.list_orders(A, "OPEN", "");
    w.trading.modify_order(A, "x", kNewPrice);
    SimOrder& y = w.toss.orders["x-mod"];
    y.fill(4, 51, now_ms() - 10 * kMinute);
    w.trading.on_order_event(A, y.ws_event("PARTIAL_FILL"));

    // The next modify is refused. Its record shows y's fills, and y stays open.
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (r.path != "/api/v1/orders/x-mod/modify") return std::nullopt;
        SimOrder refused = w.toss.orders["x-mod"];
        refused.id = "refused";
        refused.status = "REPLACE_REJECTED";
        w.toss.orders["refused"] = refused;
        return ok({{"result", {{"orderId", "refused"}}}});
    };
    w.trading.modify_order(A, "x-mod", kNewPrice);
    const auto filled = [&w](const std::string& id) {
        double sum = 0;
        for (const auto& f : w.store.fills(A, "TQQQ")) sum += f.order_id == id ? f.quantity : 0;
        return sum;
    };
    w.trading.on_order_event(A, w.toss.orders["refused"].ws_event("REPLACE_REJECTED"));  // 3 + 4 + 4 > 10
    CHECK_NEAR(filled("x"), 3, 1e-9);
    CHECK_NEAR(filled("x-mod"), 4, 1e-9);
    // REST shows that the refused record's fills are older than the modify itself.
    w.trading.sync(A);
    CHECK_NEAR(filled("x"), 3, 1e-9);
    CHECK_NEAR(filled("x-mod"), 4, 1e-9);
    CHECK_NEAR(w.held(), 7, 1e-9);
}

TEST_CASE("fills of a chain that add up to the ordered quantity are all kept") {
    World w;
    w.add("x").fill(4, 50, now_ms() - 30 * kMinute);
    w.trading.list_orders(A, "OPEN", "");
    w.trading.modify_order(A, "x", kNewPrice);  // the replacement is for the remaining 6
    SimOrder& y = w.toss.orders["x-mod"];
    y.fill(3, 51, now_ms());
    w.trading.on_order_event(A, y.ws_event("PARTIAL_FILL"));
    w.trading.modify_order(A, "x-mod", kNewPrice);
    SimOrder& z = w.toss.orders["x-mod-mod"];
    z.fill(3, 51, now_ms());
    w.trading.on_order_event(A, z.ws_event("FILL"));
    w.trading.sync(A);
    CHECK_NEAR(w.held(), 10, 1e-9);
    CHECK(w.store.fills(A, "TQQQ").size() == 3);
}

TEST_CASE("a fill of the original that arrives late is not added on top of the inherited one") {
    World w;
    w.toss.carry_fills = true;
    SimOrder& x = w.add("x");
    x.fill(3, 50, now_ms() - 30 * kMinute);
    w.trading.list_orders(A, "OPEN", "");
    x.fill(1, 50, now_ms() - 20 * kMinute);  // its event was lost
    w.trading.modify_order(A, "x", kNewPrice);
    SimOrder& y = w.toss.orders["x-mod"];
    y.fill(6, 51, now_ms());
    w.trading.on_order_event(A, y.ws_event("FILL"));
    CHECK_NEAR(w.held(), 10, 1e-9);
    w.trading.sync(A);  // now the original reports all 4
    CHECK_NEAR(w.held(), 10, 1e-9);
    CHECK_NEAR(w.filled_amount(), 4 * 50 + 6 * 51, 1e-3);
}

TEST_CASE("a replacement order's own fills are kept even when they equal the original's") {
    World w;
    w.add("x").fill(4, 50, now_ms() - 30 * kMinute);
    w.trading.list_orders(A, "OPEN", "");
    w.trading.modify_order(A, "x", kNewPrice);
    w.toss.orders["x-mod"].fill(4, 50, now_ms());
    w.trading.on_order_event(A, w.toss.orders["x-mod"].ws_event("PARTIAL_FILL"));
    w.trading.sync(A);
    CHECK_NEAR(w.held(), 8, 1e-9);
}

// ---- credential swaps -----------------------------------------------------------------------------

TEST_CASE("a token issued for replaced credentials is not stored for the new ones") {
    World w;
    const auto stale = w.registry.get(A);
    bool swapped = false;
    w.toss.before = [&](const HttpRequest& r) {
        if (r.path != "/oauth2/token" || swapped) return;
        swapped = true;  // another account's credentials are saved while this token request is in flight
        w.save_credentials("client-2", 2);
        w.registry.reset(A);
    };
    CHECK_API_ERROR(stale->auth(), 409, "credentials-changed");
    CHECK(!w.store.credentials(A)->access_token_enc.has_value());
    CHECK(!w.store.credentials(A)->account_seq.has_value());
    CHECK(w.registry.get(A)->auth().access_token == "tok-2");
}

TEST_CASE("an account resolved for replaced credentials is not stored for the new ones") {
    World w;
    const auto stale = w.registry.get(A);
    bool swapped = false;
    w.toss.before = [&](const HttpRequest& r) {
        if (r.path != "/api/v1/accounts" || swapped) return;
        swapped = true;
        w.save_credentials("client-2", 2);
        w.registry.reset(A);
    };
    CHECK_API_ERROR(stale->auth(), 409, "credentials-changed");
    CHECK(!w.store.credentials(A)->account_seq.has_value());
}

TEST_CASE("a client of replaced credentials does not re-issue the new credentials' token") {
    World w;
    const auto stale = w.registry.get(A);
    CHECK(stale->auth().access_token == "tok-1");
    w.save_credentials("client-2", 2);
    w.registry.reset(A);
    CHECK_API_ERROR(stale->auth("tok-1"), 409, "credentials-changed");
    CHECK(w.toss.count("POST /oauth2/token") == 1);
}

// ---- history sync ---------------------------------------------------------------------------------

TEST_CASE("Toss fill times replace WS arrival times, so a quick round trip replays in order") {
    World w;
    SimOrder& buy = w.add("buy");
    buy.fill(10, 50, now_ms() - 2 * kMinute);
    w.trading.on_order_event(A, buy.ws_event("FILL"));  // recorded at arrival time: now
    SimOrder& sell = w.add("sell");
    sell.side = "SELL";
    sell.fill(10, 51, now_ms() - kMinute);
    w.trading.sync(A);
    const auto fills = w.store.fills(A, "TQQQ");
    CHECK(fills.size() == 2 && fills[0].side == "BUY" && fills[1].side == "SELL");
}

TEST_CASE("fills in the same second are recorded in order-time order") {
    World w;
    const int64_t at = now_ms() - kMinute;
    SimOrder& sell = w.add("a-sell");  // listed first, like a newest-first page
    sell.side = "SELL";
    sell.ordered_at = at;
    sell.fill(10, 51, at);
    SimOrder& buy = w.add("b-buy");
    buy.ordered_at = at - 5000;
    buy.fill(10, 50, at);
    w.trading.sync(A);
    const auto fills = w.store.fills(A, "TQQQ");
    CHECK(fills.size() == 2 && fills[0].side == "BUY" && fills[1].side == "SELL");
}

TEST_CASE("the first sync asks for the whole history, later ones overlap by a week") {
    World w;
    w.trading.sync(A);
    CHECK(w.toss.last("GET /api/v1/orders?status=CLOSED").find("from=") == std::string::npos);
    const int64_t last = w.store.settings(A).last_sync_at.value();
    w.trading.sync(A);
    CHECK(w.toss.last("GET /api/v1/orders?status=CLOSED").find("from=" + kst_date(last - 7 * 24 * 60 * kMinute)) !=
          std::string::npos);
}

TEST_CASE("a truncated history is an error and is requested again from the start") {
    World w;
    w.add("x").fill(10, 50, now_ms() - kMinute);
    w.toss.respond = [&](const HttpRequest& r) -> std::optional<HttpResponse> {
        if (r.path.find("status=CLOSED") == std::string::npos) return std::nullopt;
        return ok({{"result",
                    {{"orders", json::array({w.toss.orders["x"].to_json()})}, {"nextCursor", nullptr}, {"hasNext", true}}}});
    };
    CHECK_API_ERROR(w.trading.sync(A), 502, "upstream-invalid");
    CHECK(!w.store.settings(A).last_sync_at.has_value());
    CHECK_NEAR(w.held(), 10, 1e-9);  // what did arrive is kept
}

// ---- account and token ----------------------------------------------------------------------------

TEST_CASE("only a BROKERAGE account is used for trading") {
    World w;
    const json pension = {{"accountNo", "1"}, {"accountSeq", 3}, {"accountType", "PENSION_SAVINGS"}};
    w.toss.accounts = json::array({pension});
    CHECK_API_ERROR(w.registry.get(A)->auth(), 502, "account-not-found");
    CHECK(!w.store.credentials(A)->account_seq.has_value());
    w.toss.accounts = json::array({pension, {{"accountNo", "2"}, {"accountSeq", 9}, {"accountType", "BROKERAGE"}}});
    CHECK(w.registry.get(A)->auth().account_seq == 9);
}

TEST_CASE("a short-lived token is reused instead of re-issued on every call") {
    World w;
    w.toss.expires_in = 60;
    for (int i = 0; i < 3; ++i) w.registry.get(A)->buying_power_usd();
    CHECK(w.toss.count("POST /oauth2/token") == 1);
}

TEST_MAIN
