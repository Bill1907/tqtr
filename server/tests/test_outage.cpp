#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "crypto/secret_box.h"
#include "db/store.h"
#include "notify/outage.h"
#include "notify/telegram.h"
#include "realtime/event_hub.h"
#include "service/streams.h"
#include "service/trading.h"
#include "test_support.h"
#include "toss/client.h"
#include "toss/transport.h"

using namespace tqtr;

namespace {

const std::string A = "alice@example.com";
const std::string B = "bob@example.com";
constexpr int64_t kSecond = 1000;
constexpr int64_t kMinute = 60 * kSecond;

bool has(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }

// OutageMonitor with the production policy (alert after 3 min down, ended after 60 s connected) on a fake clock.
struct Rig {
    int64_t now = 1000000;
    std::vector<std::pair<std::string, std::string>> sent;
    OutageMonitor monitor{[this](const std::string& user, const std::string& text) { sent.emplace_back(user, text); },
                          OutagePolicy{}, [this] { return now; }};

    void status(const std::string& state, const std::string& message = "", const std::string& user = A) {
        monitor.on_status(user, state, message);
    }
    // Passes time the way the background thread does: a poll every 5 s.
    void pass(int64_t ms) {
        const int64_t end = now + ms;
        while (now < end) {
            now += std::min<int64_t>(5 * kSecond, end - now);
            monitor.poll();
        }
    }
};

}  // namespace

TEST_CASE("a short reconnect sends nothing") {
    Rig r;
    r.status("connecting");
    r.status("open");
    r.pass(10 * kMinute);
    r.status("error", "토스 실시간 연결이 끊겼습니다 — 재연결 중");
    r.pass(20 * kSecond);
    r.status("connecting");
    r.status("open");
    r.pass(30 * kMinute);
    CHECK(r.sent.empty());
}

TEST_CASE("an outage is announced once, at the threshold, with the last error") {
    Rig r;
    r.status("open");
    r.pass(10 * kMinute);
    r.status("error", "토스 실시간 연결 실패 (HTTP 503)");
    r.pass(3 * kMinute - kSecond);
    CHECK(r.sent.empty());
    r.pass(kSecond);
    CHECK(r.sent.size() == 1);
    CHECK(!r.sent.empty() && r.sent[0].first == A && has(r.sent[0].second, "HTTP 503"));
    for (int i = 0; i < 60; ++i) {
        r.status("connecting");
        r.pass(20 * kSecond);
        r.status("error", "토스 실시간 연결 실패");
        r.pass(40 * kSecond);
    }
    CHECK(r.sent.size() == 1);
}

TEST_CASE("a stream that never connects after startup is announced") {
    Rig r;
    r.status("connecting");
    r.pass(3 * kMinute);
    CHECK(r.sent.size() == 1);
}

TEST_CASE("recovery is announced once, after the connection has held, with the outage length") {
    Rig r;
    r.status("error", "x");
    r.pass(12 * kMinute);
    r.status("connecting");
    r.status("open");
    r.pass(kMinute - kSecond);
    CHECK(r.sent.size() == 1);
    r.pass(kSecond);
    CHECK(r.sent.size() == 2);
    CHECK(r.sent.size() == 2 && has(r.sent[1].second, "복구") && has(r.sent[1].second, "12분"));
    r.pass(60 * kMinute);
    CHECK(r.sent.size() == 2);
}

TEST_CASE("a new outage after a recovery is announced again") {
    Rig r;
    r.status("error", "x");
    r.pass(5 * kMinute);
    r.status("open");
    r.pass(5 * kMinute);
    r.status("error", "y");
    r.pass(5 * kMinute);
    CHECK(r.sent.size() == 3);
    r.status("open");
    r.pass(5 * kMinute);
    CHECK(r.sent.size() == 4);
}

TEST_CASE("a connection that came back just before the threshold is not reported as down") {
    Rig r;
    r.status("error", "x");
    r.pass(3 * kMinute - 10 * kSecond);
    r.status("open");
    r.pass(30 * kMinute);
    CHECK(r.sent.empty());
}

TEST_CASE("a stream that keeps dropping right after it opens is one outage") {
    Rig r;
    for (int i = 0; i < 30; ++i) {
        r.status("connecting");
        r.status("open");
        r.pass(5 * kSecond);
        r.status("error", "토스 실시간 연결이 끊겼습니다");
        r.pass(55 * kSecond);
    }
    CHECK(r.sent.size() == 1);
    r.status("open");
    r.pass(2 * kMinute);
    CHECK(r.sent.size() == 2);
}

TEST_CASE("a drop between two polls still counts") {
    Rig r;
    // Opens and drops within one poll interval, so poll() never sees it down.
    for (int i = 0; i < 60; ++i) {
        r.status("connecting");
        r.status("open");
        r.pass(5 * kSecond);
    }
    CHECK(r.sent.size() == 1);
}

TEST_CASE("each user is told about their own stream only") {
    Rig r;
    r.status("open", "", A);
    r.status("open", "", B);
    r.pass(5 * kMinute);
    r.status("error", "x", B);
    r.pass(5 * kMinute);
    CHECK(r.sent.size() == 1);
    CHECK(!r.sent.empty() && r.sent[0].first == B);
}

TEST_CASE("deleting the credentials ends the outage silently") {
    Rig r;
    r.status("error", "x");
    r.pass(5 * kMinute);
    CHECK(r.sent.size() == 1);
    r.monitor.forget(A);
    r.pass(30 * kMinute);
    r.status("connecting");
    r.status("open");
    r.pass(30 * kMinute);
    CHECK(r.sent.size() == 1);
}

TEST_CASE("a failing sender does not take down the stream thread") {
    int64_t now = 0;
    int calls = 0;
    OutageMonitor monitor(
        [&calls](const std::string&, const std::string&) {
            ++calls;
            throw std::runtime_error("database is locked");
        },
        OutagePolicy{}, [&now] { return now; });
    monitor.on_status(A, "error", "x");
    now += 5 * kMinute;
    monitor.on_status(A, "error", "x");
    monitor.poll();
    CHECK(calls == 1);
}

namespace {

struct Outbox {
    std::mutex mu;
    std::vector<std::string> bodies;
    std::size_t size() {
        std::lock_guard<std::mutex> lock(mu);
        return bodies.size();
    }
};

class FakeTelegramHttp : public HttpTransport {
public:
    explicit FakeTelegramHttp(Outbox& outbox) : outbox_(outbox) {}
    HttpResponse send(const HttpRequest& req) override {
        std::lock_guard<std::mutex> lock(outbox_.mu);
        outbox_.bodies.push_back(req.body);
        return {200, "{}", {}};
    }

private:
    Outbox& outbox_;
};

class NoNetwork : public HttpTransport {
public:
    HttpResponse send(const HttpRequest&) override { throw TransportError("no network in tests"); }
};

bool wait_for(const std::function<bool()>& pred, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

}  // namespace

TEST_CASE("a user whose stream cannot start gets one Telegram message, also across a credential change") {
    SecretBox box{std::string(32, 'k')};
    Store store(":memory:");
    store.ensure_user(A, 1);
    store.update_settings(A, std::nullopt, std::optional<std::string>("4242"), std::nullopt);
    NoNetwork toss_http;
    TossRegistry registry(toss_http, store, box);
    EventHub hub;
    Outbox outbox;
    Telegram telegram("1:test", std::make_unique<FakeTelegramHttp>(outbox));
    TradingService trading(store, registry, hub, telegram);
    OutageMonitor outage([&trading](const std::string& user, const std::string& text) { trading.notify(user, text); },
                         OutagePolicy{200, 100, 20});
    // No credentials are stored, so the stream reports "error" and never connects.
    StreamManager streams("ws://127.0.0.1:1", registry, trading, hub, outage);
    outage.start();
    streams.ensure(A);
    CHECK(wait_for([&] { return outbox.size() == 1; }, 5000));
    {
        std::lock_guard<std::mutex> lock(outbox.mu);
        CHECK(!outbox.bodies.empty() && has(outbox.bodies[0], "4242"));
    }

    // restart() replaces the stream but the outage goes on: no second message.
    streams.restart(A);
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    CHECK(outbox.size() == 1);

    // remove() forgets it, so a stream added later is a new outage.
    streams.remove(A);
    streams.ensure(A);
    CHECK(wait_for([&] { return outbox.size() == 2; }, 5000));
}

TEST_MAIN
