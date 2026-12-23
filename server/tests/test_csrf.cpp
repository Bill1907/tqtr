#include <atomic>
#include <string>
#include <thread>

#include <httplib.h>

#include "api/csrf.h"
#include "test_support.h"

using namespace tqtr;

namespace {

const CsrfPolicy kPolicy{{"https://tqtr.example.com"}};
const std::string kSelf = "https://tqtr.example.com";

int status_of(const std::optional<ApiError>& v) { return v ? v->status() : 0; }

// A server with the real guard and stand-in handlers that count how often they were reached.
struct GuardedServer {
    httplib::Server server;
    std::atomic<int> orders{0};
    std::atomic<int> killswitch{0};
    int port = 0;
    std::thread thread;

    GuardedServer() {
        install_csrf_guard(server, kPolicy);
        server.Post("/api/orders", [this](const httplib::Request&, httplib::Response& res) {
            ++orders;
            res.set_content("{}", "application/json");
        });
        server.Post("/api/killswitch", [this](const httplib::Request&, httplib::Response& res) {
            ++killswitch;
            res.set_content("{}", "application/json");
        });
        server.Get("/api/me", [](const httplib::Request&, httplib::Response& res) {
            res.set_content("{}", "application/json");
        });
        port = server.bind_to_any_port("127.0.0.1");
        thread = std::thread([this] { server.listen_after_bind(); });
        server.wait_until_ready();
    }
    ~GuardedServer() {
        server.stop();
        thread.join();
    }
};

}  // namespace

TEST_CASE("csrf rules: content type") {
    CHECK(status_of(csrf_violation("POST", "text/plain", kSelf, "same-origin", kPolicy)) == 415);
    CHECK(status_of(csrf_violation("POST", "application/x-www-form-urlencoded", kSelf, "", kPolicy)) == 415);
    CHECK(status_of(csrf_violation("POST", "multipart/form-data; boundary=x", kSelf, "", kPolicy)) == 415);
    CHECK(status_of(csrf_violation("DELETE", "", kSelf, "same-origin", kPolicy)) == 415);
    CHECK(status_of(csrf_violation("POST", "application/json; charset=utf-8", kSelf, "same-origin", kPolicy)) == 0);
    CHECK(status_of(csrf_violation("POST", "Application/JSON", "", "", kPolicy)) == 0);  // non-browser caller
}

TEST_CASE("csrf rules: origin and fetch metadata") {
    CHECK(status_of(csrf_violation("POST", "application/json", "https://evil.example", "", kPolicy)) == 403);
    CHECK(status_of(csrf_violation("POST", "application/json", "https://other.example.com", "same-site", kPolicy)) ==
          403);
    CHECK(status_of(csrf_violation("POST", "application/json", "null", "", kPolicy)) == 403);
    CHECK(status_of(csrf_violation("DELETE", "application/json", "", "cross-site", kPolicy)) == 403);
    CHECK(status_of(csrf_violation("POST", "application/json", "HTTPS://TQTR.EXAMPLE.COM", "", kPolicy)) == 0);
    CHECK(csrf_violation("POST", "application/json", "https://evil.example", "", kPolicy)->code() == "csrf-rejected");
}

TEST_CASE("csrf rules: safe and preflight methods") {
    CHECK(status_of(csrf_violation("GET", "", "https://evil.example", "cross-site", kPolicy)) == 0);
    CHECK(status_of(csrf_violation("HEAD", "", "", "", kPolicy)) == 0);
    CHECK(status_of(csrf_violation("OPTIONS", "", kSelf, "", kPolicy)) == 405);
}

TEST_CASE("cross-site text/plain form cannot place an order or disable the kill switch") {
    GuardedServer s;
    httplib::Client cli("127.0.0.1", s.port);
    // What <form enctype="text/plain" method="POST"> produces: valid JSON once the field separator is absorbed.
    const std::string order_attack =
        R"({"symbol":"TQQQ","side":"BUY","orderType":"MARKET","quantity":"500","x":"="})"
        "\r\n";
    const httplib::Headers evil{{"Origin", "https://evil.example"}, {"Sec-Fetch-Site", "cross-site"}};
    auto r = cli.Post("/api/orders", evil, order_attack, "text/plain");
    CHECK(r && r->status == 415);
    r = cli.Post("/api/killswitch", evil, R"({"active":false,"x":"="})", "text/plain");
    CHECK(r && r->status == 415);
    r = cli.Post("/api/killswitch", evil, "active=false", "application/x-www-form-urlencoded");
    CHECK(r && r->status == 415);
    // Even with the right content type a foreign or sibling origin is refused.
    r = cli.Post("/api/orders", evil, order_attack, "application/json");
    CHECK(r && r->status == 403);
    const httplib::Headers sibling{{"Origin", "https://evil.example.com"}, {"Sec-Fetch-Site", "same-site"}};
    r = cli.Post("/api/killswitch", sibling, R"({"active":false})", "application/json");
    CHECK(r && r->status == 403);
    CHECK(s.orders.load() == 0);
    CHECK(s.killswitch.load() == 0);
}

TEST_CASE("same-origin JSON requests and reads pass the guard") {
    GuardedServer s;
    httplib::Client cli("127.0.0.1", s.port);
    const httplib::Headers self{{"Origin", kSelf}, {"Sec-Fetch-Site", "same-origin"}};
    auto r = cli.Post("/api/orders", self, R"({"symbol":"TQQQ"})", "application/json");
    CHECK(r && r->status == 200);
    r = cli.Post("/api/killswitch", self, "", "application/json");
    CHECK(r && r->status == 200);
    const httplib::Headers foreign{{"Origin", "https://evil.example"}};
    r = cli.Get("/api/me", foreign);
    CHECK(r && r->status == 200);
    CHECK(s.orders.load() == 1);
    CHECK(s.killswitch.load() == 1);
}

TEST_MAIN
