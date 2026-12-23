#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <ctime>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "api_error.h"
#include "realtime/event_hub.h"
#include "realtime/sse_server.h"
#include "test_support.h"
#include "util/time.h"

using namespace tqtr;

namespace {

struct ReadResult {
    std::string data;
    bool eof = false;
};

int connect_to(int port, int fd = ::socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    return fd;
}

void send_text(int fd, const std::string& s) { (void)::send(fd, s.data(), s.size(), MSG_NOSIGNAL); }

// Reads until `needle` shows up, the peer closes, or `timeout_ms` passes.
ReadResult read_until(int fd, const std::string& needle, int timeout_ms, ReadResult r = {}) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        if (!needle.empty() && r.data.find(needle) != std::string::npos) return r;
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) return r;
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, static_cast<int>(left)) <= 0) return r;
        char buf[4096];
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            r.eof = true;
            return r;
        }
        r.data.append(buf, static_cast<std::size_t>(n));
    }
}

bool wait_for(const std::function<bool()>& pred, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

std::string header(const std::map<std::string, std::string>& h, const char* name) {
    const auto it = h.find(name);
    return it == h.end() ? std::string() : it->second;
}

// Test authenticator: X-Test-User names the user; X-Test-Exp-Ms sets the credential lifetime.
SseIdentity fake_auth(const std::map<std::string, std::string>& h) {
    const std::string user = header(h, "x-test-user");
    if (user.empty()) throw ApiError(401, "unauthorized", "no user");
    const std::string exp = header(h, "x-test-exp-ms");
    return SseIdentity{user, now_ms() + (exp.empty() ? 3600000 : std::stoll(exp))};
}

struct Fixture {
    EventHub hub;
    std::unique_ptr<SseServer> sse;
    int port = 0;
    std::vector<int> fds;

    explicit Fixture(SseLimits limits = {}, SseServer::Authenticate authenticate = fake_auth) {
        sse = std::make_unique<SseServer>(
            hub, std::move(authenticate),
            [](const std::string& user) { return EventHub::format_event("hello", {{"email", user}}); }, limits);
        port = sse->bind("127.0.0.1", 0);
        sse->start();
    }
    ~Fixture() {
        sse.reset();
        for (const int fd : fds) ::close(fd);
    }
    int open(const std::string& user, const std::string& extra = "", const std::string& query = "") {
        const int fd = connect_to(port);
        fds.push_back(fd);
        send_text(fd, "GET /api/stream" + query + " HTTP/1.1\r\nHost: t\r\nX-Test-User: " + user + "\r\n" + extra + "\r\n");
        return fd;
    }
};

}  // namespace

TEST_CASE("unauthenticated stream is refused with 401") {
    Fixture f;
    const int fd = f.open("");
    const ReadResult r = read_until(fd, "\"unauthorized\"", 3000);
    CHECK(r.data.rfind("HTTP/1.1 401", 0) == 0);
    CHECK(read_until(fd, "never", 3000, r).eof);
    CHECK(f.sse->stream_count() == 0);
}

TEST_CASE("wrong path or method is refused") {
    Fixture f;
    const int a = connect_to(f.port);
    f.fds.push_back(a);
    send_text(a, "GET /api/orders HTTP/1.1\r\nHost: t\r\n\r\n");
    CHECK(read_until(a, "\r\n\r\n", 3000).data.rfind("HTTP/1.1 404", 0) == 0);
    const int b = connect_to(f.port);
    f.fds.push_back(b);
    send_text(b, "POST /api/stream HTTP/1.1\r\nHost: t\r\nContent-Length: 0\r\n\r\n");
    CHECK(read_until(b, "\r\n\r\n", 3000).data.rfind("HTTP/1.1 405", 0) == 0);
}

TEST_CASE("each stream receives only its own user's events") {
    Fixture f;
    const int a = f.open("alice@example.com");
    const int b = f.open("bob@example.com");
    const ReadResult ra = read_until(a, "event: hello", 3000);
    const ReadResult rb = read_until(b, "event: hello", 3000);
    CHECK(ra.data.rfind("HTTP/1.1 200 OK", 0) == 0);
    CHECK(ra.data.find("text/event-stream") != std::string::npos);
    CHECK(rb.data.find("bob@example.com") != std::string::npos);
    f.hub.publish("alice@example.com", "order", {{"orderId", "o-1"}});
    CHECK(read_until(a, "event: order", 3000, ra).data.find("o-1") != std::string::npos);
    CHECK(read_until(b, "event: order", 300, rb).data.find("event: order") == std::string::npos);
}

TEST_CASE("market data goes only to streams that asked for the symbol, TQQQ to those that asked for none") {
    Fixture f;
    const std::string user = "alice@example.com";
    const std::map<std::string, std::string> expected = {{"", "TQQQ "},
                                                         {"?symbols=", "TQQQ "},
                                                         {"?symbols=QQQ", "QQQ "},
                                                         {"?x=1&symbols=tqqq,SQQQ", "TQQQ SQQQ "},
                                                         {"?symbols=QQQ%2CSQQQ", "QQQ SQQQ "}};
    std::map<std::string, std::pair<int, ReadResult>> streams;
    for (const auto& [query, symbols] : expected) {
        const int fd = f.open(user, "", query);
        streams[query] = {fd, read_until(fd, "event: hello", 3000)};
    }
    for (const std::string symbol : {"TQQQ", "QQQ", "SQQQ"}) {
        f.hub.publish_market(user, symbol, "trade", {{"symbol", symbol}});
    }
    f.hub.publish(user, "order", {{"orderId", "o-1"}});  // orders are for every stream
    for (const auto& [query, symbols] : expected) {
        const std::string got = read_until(streams[query].first, "o-1", 3000, streams[query].second).data;
        std::string seen;
        for (const std::string symbol : {"TQQQ", "QQQ", "SQQQ"}) {
            if (got.find("{\"symbol\":\"" + symbol + "\"}") != std::string::npos) seen += symbol + " ";
        }
        CHECK(seen == symbols);
        CHECK(got.find("event: order") != std::string::npos);
    }
}

TEST_CASE("a stream for an unknown symbol is refused") {
    Fixture f;
    const int fd = f.open("alice@example.com", "", "?symbols=TQQQ,AAPL");
    const ReadResult r = read_until(fd, "symbol-not-allowed", 3000);
    CHECK(r.data.rfind("HTTP/1.1 400", 0) == 0);
    CHECK(f.sse->stream_count() == 0);
}

TEST_CASE("hundreds of open streams are served by one event-loop thread") {
    Fixture f;
    std::vector<int> socks;
    for (int i = 0; i < 150; ++i) socks.push_back(f.open("user" + std::to_string(i) + "@example.com"));
    CHECK(wait_for([&] { return f.sse->stream_count() == 150; }, 5000));
    for (int i = 0; i < 150; ++i) f.hub.publish("user" + std::to_string(i) + "@example.com", "fill", {{"n", i}});
    int delivered = 0;
    for (int i = 0; i < 150; ++i) {
        if (read_until(socks[static_cast<std::size_t>(i)], "event: fill", 3000).data.find("event: fill") !=
            std::string::npos) {
            ++delivered;
        }
    }
    CHECK(delivered == 150);
}

TEST_CASE("per-user cap refuses the new stream with 429 and keeps existing ones") {
    SseLimits limits;
    limits.per_user = 2;
    Fixture f(limits);
    const int s1 = f.open("alice@example.com");
    const ReadResult r1 = read_until(s1, "event: hello", 3000);
    const int s2 = f.open("alice@example.com");
    const ReadResult r2 = read_until(s2, "event: hello", 3000);
    const int other = f.open("bob@example.com");
    read_until(other, "event: hello", 3000);

    // A non-200 answer makes EventSource give up auto-reconnect (the web app then backs off), so tabs cannot
    // keep evicting each other.
    const int s3 = f.open("alice@example.com");
    const ReadResult r3 = read_until(s3, "too-many-streams", 3000);
    CHECK(r3.data.rfind("HTTP/1.1 429", 0) == 0);
    CHECK(read_until(s3, "never", 3000, r3).eof);

    // Existing streams were not touched and still receive events.
    CHECK(f.sse->stream_count() == 3);
    f.hub.publish("alice@example.com", "order", {{"x", 1}});
    const ReadResult a1 = read_until(s1, "event: order", 3000, r1);
    CHECK(!a1.eof && a1.data.find("event: order") != std::string::npos);
    CHECK(read_until(s2, "event: order", 3000, r2).data.find("event: order") != std::string::npos);
    CHECK(f.hub.subscriber_count("bob@example.com") == 1);

    // Closing a tab frees its slot for the next connection.
    ::shutdown(s1, SHUT_RDWR);
    CHECK(wait_for([&] { return f.hub.subscriber_count("alice@example.com") == 1; }, 3000));
    const int s4 = f.open("alice@example.com");
    CHECK(read_until(s4, "event: hello", 3000).data.rfind("HTTP/1.1 200 OK", 0) == 0);
}

TEST_CASE("global connection cap answers 503") {
    SseLimits limits;
    limits.total = 2;
    Fixture f(limits);
    read_until(f.open("a@example.com"), "event: hello", 3000);
    read_until(f.open("b@example.com"), "event: hello", 3000);
    const int third = f.open("c@example.com");
    CHECK(read_until(third, "\r\n\r\n", 3000).data.rfind("HTTP/1.1 503", 0) == 0);
    CHECK(f.sse->stream_count() == 2);
}

TEST_CASE("stream is closed when the credentials expire") {
    Fixture f;
    const int fd = f.open("alice@example.com", "X-Test-Exp-Ms: 500\r\n");
    const ReadResult r = read_until(fd, "event: hello", 3000);
    CHECK(r.data.find("event: hello") != std::string::npos);
    const auto started = std::chrono::steady_clock::now();
    CHECK(read_until(fd, "never", 4000, r).eof);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(3000));
    CHECK(wait_for([&] { return f.hub.subscriber_count("alice@example.com") == 0; }, 2000));
}

TEST_CASE("stream lifetime cap forces re-authentication") {
    SseLimits limits;
    limits.max_lifetime_ms = 400;
    Fixture f(limits);
    const int fd = f.open("alice@example.com");
    const ReadResult r = read_until(fd, "event: hello", 3000);
    CHECK(read_until(fd, "never", 4000, r).eof);
}

TEST_CASE("running out of file descriptors does not spin the event loop") {
    Fixture f;
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);  // the lowest free descriptor
    f.fds.push_back(fd);
    rlimit original{};
    CHECK(::getrlimit(RLIMIT_NOFILE, &original) == 0);
    rlimit exhausted = original;
    exhausted.rlim_cur = static_cast<rlim_t>(fd) + 1;  // the server's accept() now fails with EMFILE
    CHECK(::setrlimit(RLIMIT_NOFILE, &exhausted) == 0);
    connect_to(f.port, fd);
    const auto cpu_ms = [] {
        timespec ts{};
        ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
        return static_cast<double>(ts.tv_sec) * 1e3 + static_cast<double>(ts.tv_nsec) / 1e6;
    };
    const double before = cpu_ms();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const double used = cpu_ms() - before;
    CHECK(::setrlimit(RLIMIT_NOFILE, &original) == 0);
    CHECK(used < 200);

    // The waiting connection is served once descriptors are available again.
    send_text(fd, "GET /api/stream HTTP/1.1\r\nHost: t\r\nX-Test-User: alice@example.com\r\n\r\n");
    CHECK(read_until(fd, "event: hello", 3000).data.find("event: hello") != std::string::npos);
}

TEST_CASE("connections that gave up while waiting for authentication are not authenticated") {
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    std::atomic<int> calls{0};
    Fixture f({}, [&calls, released](const std::map<std::string, std::string>& h) {
        ++calls;
        if (header(h, "x-test-user") == "slow@example.com") released.wait();
        return fake_auth(h);
    });
    f.open("slow@example.com");
    CHECK(wait_for([&] { return calls == 1; }, 3000));
    for (int i = 0; i < 20; ++i) ::shutdown(f.open("gone@example.com"), SHUT_RDWR);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));  // let the event loop see the disconnects
    release.set_value();
    CHECK(read_until(f.open("live@example.com"), "event: hello", 3000).data.find("event: hello") != std::string::npos);
    CHECK(calls == 2);
}

TEST_CASE("already expired credentials are refused") {
    Fixture f;
    const int fd = f.open("alice@example.com", "X-Test-Exp-Ms: -1000\r\n");
    CHECK(read_until(fd, "\r\n\r\n", 3000).data.rfind("HTTP/1.1 401", 0) == 0);
}

TEST_MAIN
