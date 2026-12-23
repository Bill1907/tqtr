#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>

#include "crypto/secret_box.h"
#include "db/store.h"
#include "realtime/event_hub.h"
#include "test_support.h"
#include "toss/normalize.h"

using namespace tqtr;
using json = nlohmann::json;

namespace {

const std::string A = "alice@example.com";
const std::string B = "bob@example.com";

FillSnapshot snap(const std::string& order_id, const std::string& side, double cum_qty, double cum_amount,
                  int64_t at) {
    FillSnapshot s;
    s.order_id = order_id;
    s.symbol = "TQQQ";
    s.side = side;
    s.cum_quantity = cum_qty;
    s.cum_amount = cum_amount;
    s.filled_at = at;
    s.source = "rest";
    return s;
}

constexpr int64_t kArrival = 9000;  // when a snapshot without filledAt reached the server

FillSnapshot toss_snap(const std::string& source, const json& execution) {
    const json order = {{"orderId", "o1"}, {"symbol", "TQQQ"}, {"side", "BUY"}, {"execution", execution}};
    return fill_snapshot_from(order, kArrival, source).value();
}

}  // namespace

TEST_CASE("migrations apply once and upgrade a v1 database in place") {
    std::mt19937_64 rng(static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto path = std::filesystem::temp_directory_path() / ("tqtr_test_" + std::to_string(rng()) + ".db");
    int latest = 0;
    {
        Store s(path.string());
        latest = s.schema_version();
        CHECK(latest >= 2);
        s.ensure_user(A, 1);
        s.save_drawings(A, "TQQQ", "{\"v\":1}", 5);
        s.record_fill_snapshot(A, snap("o1", "BUY", 5, 500, 100));
        s.save_credentials(A, "client-a", "enc-a", 10);
        s.save_token(A, "enc-a", "tok-a", 999);
        s.save_account_seq(A, "enc-a", 3);
        s.set_last_sync(A, 500);
    }
    {
        Store s(path.string());  // nothing left to apply
        CHECK(s.schema_version() == latest);
        CHECK(s.drawings(A, "TQQQ").has_value());
    }
    {
        Database db(path.string());  // back to what v1 left on disk
        db.exec("DROP TABLE order_replacements");
        db.exec("PRAGMA user_version = 1");
    }
    {
        Store s(path.string());
        CHECK(s.schema_version() == latest);
        CHECK(s.fills(A, "TQQQ").size() == 1);
        // v1 recorded fills without late costs and could pick a non-BROKERAGE account: read both from Toss again.
        CHECK(!s.settings(A).last_sync_at.has_value());
        CHECK(!s.credentials(A)->account_seq.has_value());
        CHECK(s.credentials(A)->client_id == "client-a" && s.credentials(A)->access_token_enc.has_value());
        s.record_replacement(A, "o2", "o1", 200, 10);
    }
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + "-wal");
    std::filesystem::remove(path.string() + "-shm");
}

TEST_CASE("a database that synced only TQQQ reads the whole history again") {
    std::mt19937_64 rng(static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto path = std::filesystem::temp_directory_path() / ("tqtr_test_" + std::to_string(rng()) + ".db");
    // Rolling back to a server of schema v2 takes only this PRAGMA, and after coming back v3 applies again.
    for (int round = 0; round < 2; ++round) {
        {
            Store s(path.string());
            s.ensure_user(A, 1);
            s.save_credentials(A, "client-a", "enc-a", 10);
            CHECK(s.save_account_seq(A, "enc-a", 3));
            s.set_last_sync(A, 500);
        }
        {
            Database db(path.string());
            db.exec("PRAGMA user_version = 2");
        }
        Store s(path.string());
        CHECK(s.schema_version() >= 3);
        CHECK(!s.settings(A).last_sync_at.has_value());
        CHECK(s.credentials(A)->account_seq.value_or(0) == 3);
    }
    for (const char* suffix : {"", "-wal", "-shm"}) std::filesystem::remove(path.string() + suffix);
}

TEST_CASE("credentials are per user") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.ensure_user(B, 1);
    s.save_credentials(A, "client-a", "enc-a", 10);
    CHECK(s.credentials(A).has_value());
    CHECK(!s.credentials(B).has_value());
    CHECK(s.users_with_credentials() == std::vector<std::string>{A});
    s.save_credentials(B, "client-b", "enc-b", 11);
    CHECK(s.save_token(A, "enc-a", "tok-a", 999));
    CHECK(s.save_account_seq(A, "enc-a", 7));
    CHECK(s.credentials(B)->client_id == "client-b");
    CHECK(!s.credentials(B)->access_token_enc.has_value());
    CHECK(!s.credentials(B)->account_seq.has_value());
    s.delete_credentials(A);
    CHECK(!s.credentials(A).has_value());
    CHECK(s.credentials(B).has_value());
}

TEST_CASE("re-saving credentials clears the cached token and account") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.save_credentials(A, "c1", "e1", 1);
    CHECK(s.save_token(A, "e1", "tok", 100));
    CHECK(s.save_account_seq(A, "e1", 3));
    s.save_credentials(A, "c2", "e2", 2);
    // Results obtained with the old credentials arrive late.
    CHECK(!s.save_token(A, "e1", "tok", 100));
    CHECK(!s.save_account_seq(A, "e1", 3));
    const auto c = s.credentials(A);
    CHECK(c->client_id == "c2");
    CHECK(!c->access_token_enc.has_value());
    CHECK(!c->account_seq.has_value());
}

TEST_CASE("settings, kill switch and drawings are per user") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.ensure_user(B, 1);
    s.update_settings(A, false, std::optional<std::string>("12345"), std::string("{\"interval\":\"5m\"}"));
    s.set_kill_switch(A, true, 42);
    s.save_drawings(A, "TQQQ", "{\"a\":1}", 5);

    const Settings a = s.settings(A);
    const Settings b = s.settings(B);
    CHECK(!a.confirm_orders && a.kill_switch && a.kill_switch_at.value_or(0) == 42);
    CHECK(a.telegram_chat_id.value_or("") == "12345");
    CHECK(b.confirm_orders && !b.kill_switch && !b.telegram_chat_id.has_value() && b.ui_json == "{}");
    CHECK(!s.drawings(B, "TQQQ").has_value());

    s.save_drawings(B, "TQQQ", "{\"b\":2}", 6);
    CHECK(s.drawings(A, "TQQQ")->data == "{\"a\":1}");
    CHECK(s.drawings(B, "TQQQ")->data == "{\"b\":2}");

    s.update_settings(A, std::nullopt, std::optional<std::string>(), std::nullopt);  // clear chat id only
    CHECK(!s.settings(A).telegram_chat_id.has_value());
    CHECK(!s.settings(A).confirm_orders);
    s.set_kill_switch(A, false, 50);
    CHECK(!s.settings(A).kill_switch && !s.settings(A).kill_switch_at.has_value());
}

TEST_CASE("drawings are per symbol") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.save_drawings(A, "TQQQ", "{\"a\":1}", 5);
    s.save_drawings(A, "QQQ", "{\"q\":1}", 6);
    CHECK(s.drawings(A, "TQQQ")->data == "{\"a\":1}");
    CHECK(s.drawings(A, "QQQ")->data == "{\"q\":1}");
    CHECK(!s.drawings(A, "SQQQ").has_value());
}

TEST_CASE("orders are per user") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.ensure_user(B, 1);
    OrderRecord o;
    o.order_id = "ord-1";
    o.symbol = "TQQQ";
    o.side = "BUY";
    o.order_type = "LIMIT";
    o.status = "PENDING";
    o.quantity = 10;
    o.ordered_at = 1;
    s.upsert_order(A, o, 1);
    CHECK(s.order(A, "ord-1").has_value());
    CHECK(!s.order(B, "ord-1").has_value());
    o.status = "FILLED";
    o.filled_quantity = 10;
    s.upsert_order(A, o, 2);
    CHECK(s.order(A, "ord-1")->status == "FILLED");
}

TEST_CASE("recording an accepted order keeps the state a faster event stored") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.ensure_user(B, 1);
    OrderRecord o;
    o.order_id = "ord-1";
    o.symbol = "TQQQ";
    o.side = "BUY";
    o.order_type = "LIMIT";
    o.status = "FILLED";
    o.quantity = 10;
    o.ordered_at = 100;
    s.upsert_order(A, o, 1);
    o.status = "PENDING";
    o.client_order_id = "client-1";
    s.record_accepted_order(A, o, 2);
    CHECK(s.order(A, "ord-1")->status == "FILLED");
    CHECK(s.order(A, "ord-1")->client_order_id.value_or("") == "client-1");
    CHECK(s.open_orders(A, "TQQQ", 0).empty());

    o.order_id = "ord-2";
    s.record_accepted_order(A, o, 2);
    CHECK(s.open_orders(A, "TQQQ", 100).size() == 1 && s.open_orders(A, "TQQQ", 100)[0].order_id == "ord-2");
    CHECK(s.open_orders(A, "TQQQ", 101).empty());
    CHECK(s.open_orders(B, "TQQQ", 0).empty());
}

TEST_CASE("fill snapshots record increments once (WS/REST dedupe)") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.ensure_user(B, 1);
    const auto f1 = s.record_fill_snapshot(A, snap("o1", "BUY", 5, 500, 100));
    CHECK(f1.has_value());
    CHECK_NEAR(f1->quantity, 5, 1e-9);
    CHECK_NEAR(f1->price, 100, 1e-9);
    CHECK(!s.record_fill_snapshot(A, snap("o1", "BUY", 5, 500, 200)).has_value());  // same state again

    const auto f2 = s.record_fill_snapshot(A, snap("o1", "BUY", 8, 830, 300));  // +3 @ 110
    CHECK(f2.has_value());
    CHECK_NEAR(f2->quantity, 3, 1e-9);
    CHECK_NEAR(f2->price, 110, 1e-9);
    CHECK(!s.record_fill_snapshot(A, snap("o1", "BUY", 7, 700, 400)).has_value());  // stale snapshot

    CHECK(s.fills(A, "TQQQ").size() == 2);
    CHECK(s.fills(B, "TQQQ").empty());

    // The same order id under another user is a different record.
    CHECK(s.record_fill_snapshot(B, snap("o1", "SELL", 5, 600, 500)).has_value());
    CHECK(s.fills(A, "TQQQ").size() == 2);
    CHECK(s.fills(B, "TQQQ").size() == 1);
}

TEST_CASE("costs reported after the fill are added to it") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    const json ws = {{"filledQuantity", "5"}, {"averageFilledPrice", "100"}, {"filledAmount", nullptr},
                     {"commission", nullptr}, {"tax", nullptr}};
    CHECK(s.record_fill_snapshot(A, toss_snap("ws", ws)).has_value());
    const json settled = {{"filledQuantity", "5"}, {"averageFilledPrice", "100"}, {"filledAmount", "500.10"},
                          {"commission", "1.25"},  {"tax", "0.02"}};
    CHECK(!s.record_fill_snapshot(A, toss_snap("rest", settled)).has_value());  // a correction, not a new fill

    const auto check_settled = [&] {
        const auto fills = s.fills(A, "TQQQ");
        CHECK(fills.size() == 1);
        CHECK_NEAR(fills[0].commission, 1.25, 1e-9);
        CHECK_NEAR(fills[0].tax, 0.02, 1e-9);
        CHECK_NEAR(fills[0].amount, 500.10, 1e-9);
        CHECK_NEAR(fills[0].price, 100.02, 1e-9);
    };
    check_settled();
    // A late snapshot without costs, or with a zero placeholder, does not erase them.
    s.record_fill_snapshot(A, toss_snap("ws", ws));
    json zero = settled;
    zero["commission"] = "0";
    zero["tax"] = "0";
    s.record_fill_snapshot(A, toss_snap("rest", zero));
    check_settled();
}

TEST_CASE("final costs below the provisional ones are spread without going negative") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    const auto rest = [](const char* qty, const char* amount, const char* commission) {
        return toss_snap("rest", {{"filledQuantity", qty}, {"filledAmount", amount}, {"commission", commission}});
    };
    s.record_fill_snapshot(A, rest("5", "500", "1.0"));
    s.record_fill_snapshot(A, rest("10", "1000", "1.5"));
    s.record_fill_snapshot(A, rest("10", "1000", "0.9"));
    const auto fills = s.fills(A, "TQQQ");
    CHECK(fills.size() == 2);
    CHECK_NEAR(fills[0].commission + fills[1].commission, 0.9, 1e-9);
    CHECK(fills[0].commission >= 0 && fills[1].commission >= 0);
}

TEST_CASE("Toss's fill time replaces arrival times and bounds the order's earlier fills") {
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.record_fill_snapshot(A, toss_snap("ws", {{"filledQuantity", "4"}, {"filledAmount", "400"}}));
    s.record_fill_snapshot(A, toss_snap("ws", {{"filledQuantity", "5"}, {"filledAmount", "500"}}));
    s.record_fill_snapshot(
        A, toss_snap("rest", {{"filledQuantity", "5"}, {"filledAmount", "500"}, {"filledAt", "1970-01-01T09:00:05+09:00"}}));
    const auto fills = s.fills(A, "TQQQ");
    CHECK(fills.size() == 2);
    CHECK(fills[0].filled_at == 5000 && fills[1].filled_at == 5000);
    CHECK_NEAR(fills[0].quantity, 4, 1e-9);  // still in fill order
}

TEST_CASE("encrypted secrets cannot be opened as another user") {
    SecretBox box(std::string(32, 'k'));
    Store s(":memory:");
    s.ensure_user(A, 1);
    s.ensure_user(B, 1);
    s.save_credentials(A, "cid", box.seal("alice-secret", "secret:" + A), 1);
    const auto row = s.credentials(A);
    CHECK(box.open(row->client_secret_enc, "secret:" + A).value_or("") == "alice-secret");
    CHECK(!box.open(row->client_secret_enc, "secret:" + B).has_value());
}

TEST_CASE("realtime events reach only the owner's subscribers") {
    EventHub hub;
    auto a = hub.subscribe(A);
    auto b = hub.subscribe(B);
    hub.publish(A, "order", {{"orderId", "x"}});
    const auto got_a = a->drain(std::chrono::milliseconds(50));
    CHECK(got_a.has_value() && got_a->find("event: order") != std::string::npos);
    CHECK(!b->drain(std::chrono::milliseconds(20)).has_value());
    hub.set_status(B, "open", "");
    CHECK(hub.status(B)["state"] == "open");
    CHECK(hub.status(A)["state"] == "idle");
    CHECK(!a->drain(std::chrono::milliseconds(20)).has_value());
    hub.unsubscribe(A, a);
    CHECK(hub.subscriber_count(A) == 0);
    CHECK(hub.subscriber_count(B) == 1);
}

TEST_CASE("a slow subscriber loses market data, never order events") {
    EventHub hub;
    auto sub = hub.subscribe(A);
    hub.publish(A, "killswitch", {{"active", true}});
    hub.publish(A, "fill", {{"orderId", "f-1"}});
    for (std::size_t i = 0; i < Subscriber::kMaxQueued * 2; ++i) hub.publish_market(A, "TQQQ", "trade", {{"n", i}});
    hub.publish(A, "order", {{"orderId", "o-1"}});
    const std::string got = sub->take_all();
    CHECK(got.find("event: killswitch") != std::string::npos);
    CHECK(got.find("event: fill") != std::string::npos);
    CHECK(got.find("event: order") != std::string::npos);
    CHECK(got.find("{\"n\":" + std::to_string(Subscriber::kMaxQueued * 2 - 1) + "}") != std::string::npos);
    CHECK(got.find("{\"n\":0}") == std::string::npos);
}

TEST_CASE("a subscriber that cannot take order events is closed so the browser resyncs") {
    EventHub hub;
    auto sub = hub.subscribe(A);
    for (std::size_t i = 0; i <= Subscriber::kMaxQueued; ++i) hub.publish(A, "order", {{"n", i}});
    CHECK(sub->closed());
}

TEST_MAIN
