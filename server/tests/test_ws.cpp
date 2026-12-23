#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <httplib.h>
#include <ixwebsocket/IXWebSocketServer.h>

#include "test_support.h"
#include "toss/normalize.h"
#include "toss/ws_stream.h"
#include "util/time.h"

using namespace tqtr;
using namespace std::chrono_literals;

namespace {

constexpr int64_t kDay = 24LL * 3600 * 1000;
const StreamTiming kFastPing{1s, 1s};

int free_port() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
    ::close(fd);
    return ntohs(addr.sin_port);
}

// Accepts every WS connection, sends `greeting` and optionally answers text PINGs. Sends nothing else, like Toss
// while the market is closed.
class WsServer {
public:
    explicit WsServer(const std::string& greeting = "", bool answers_ping = true)
        : port(free_port()), server_(port, "127.0.0.1") {
        server_.disablePerMessageDeflate();
        server_.setOnClientMessageCallback([this, greeting, answers_ping](std::shared_ptr<ix::ConnectionState>,
                                                                          ix::WebSocket& ws,
                                                                          const ix::WebSocketMessagePtr& msg) {
            if (msg->type == ix::WebSocketMessageType::Open) {
                ++connections;
                if (!greeting.empty()) ws.sendText(greeting);
            } else if (msg->type == ix::WebSocketMessageType::Message && msg->str == "PING" && answers_ping) {
                ws.sendText(R"({"type":"pong"})");
            }
        });
        const auto listening = server_.listen();
        CHECK(listening.first);
        server_.start();
    }
    ~WsServer() { server_.stop(); }

    const int port;
    std::atomic<int> connections{0};

private:
    ix::WebSocketServer server_;
};

// Refuses every WS handshake with `status`.
class RefusingServer {
public:
    explicit RefusingServer(int status) {
        server_.Get("/ws/v1", [status](const httplib::Request&, httplib::Response& res) { res.status = status; });
        port = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this] { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }
    ~RefusingServer() {
        server_.stop();
        thread_.join();
    }

    int port = 0;

private:
    httplib::Server server_;
    std::thread thread_;
};

struct Run {
    std::vector<std::string> rejected;  // the rejected token passed to each auth() call
    std::vector<std::string> states;
};

// Runs a TossStream for `duration`. auth() issues tok-1, tok-2, ...; its call number `failing_call` (1-based) throws.
Run run_stream(int port, int64_t token_lifetime_ms, std::chrono::milliseconds duration, StreamTiming timing = {},
               std::size_t failing_call = 0) {
    Run run;
    StreamHooks hooks;
    hooks.auth = [&](const std::string& rejected) {
        run.rejected.push_back(rejected);
        if (run.rejected.size() == failing_call) throw std::runtime_error("token endpoint unavailable");
        TossAuth a;
        a.access_token = "tok-" + std::to_string(run.rejected.size());
        a.expires_at_ms = now_ms() + token_lifetime_ms;
        a.refresh_at_ms = now_ms() + token_lifetime_ms / 2;
        a.account_seq = 7;
        return a;
    };
    hooks.on_data = [](const nlohmann::json&) {};
    hooks.on_status = [&](const std::string& state, const std::string&) { run.states.push_back(state); };
    hooks.on_connected = [] {};
    TossStream stream("ws://127.0.0.1:" + std::to_string(port) + "/ws/v1", {"TQQQ"}, hooks, timing);
    stream.start();
    std::this_thread::sleep_for(duration);
    stream.stop();
    return run;
}

}  // namespace

TEST_CASE("one connection subscribes to every symbol") {
    const auto declared = nlohmann::json::parse(TossStream::declaration({"TQQQ", "QQQ", "SQQQ"}, 7));
    const auto codes = nlohmann::json::array({"TQQQ", "QQQ", "SQQQ"});
    CHECK(declared.size() == 3);
    CHECK(declared[0]["type"] == "trade:us" && declared[0]["codes"] == codes);
    CHECK(declared[1]["type"] == "orderbook:us" && declared[1]["codes"] == codes);
    CHECK(declared[2]["type"] == "personal:order" && declared[2]["codes"] == nlohmann::json::array({"7"}));
}

TEST_CASE("market frames carry the symbol of their topic, other symbols are ignored") {
    const nlohmann::json data = {{"price", "612.34"}, {"volume", "5"}, {"timestamp", "2026-12-16T23:31:00.000+09:00"}};
    const auto frame = [&data](const std::string& topic) {
        return nlohmann::json{{"type", "message"}, {"topic", topic}, {"data", data}};
    };
    const auto trade = market_event(frame("trade:us:QQQ"));
    CHECK(trade.has_value() && trade->name == "trade" && trade->symbol == "QQQ");
    CHECK(trade.has_value() && trade->data["symbol"] == "QQQ" && trade->data["price"] == 612.34);
    const auto book = market_event(frame("orderbook:us:SQQQ"));
    CHECK(book.has_value() && book->name == "orderbook" && book->data["symbol"] == "SQQQ");
    CHECK(!market_event(frame("trade:us:AAPL")).has_value());
    CHECK(!market_event(frame("personal:order:7")).has_value());
}

// Without a delay the stream reconnects about once per second (5 times here).
TEST_CASE("tokens that expire at once do not cause a re-issue loop") {
    WsServer server;
    const Run r = run_stream(server.port, 1000, 4500ms);
    CHECK(server.connections >= 1);
    CHECK(r.rejected.size() >= 2 && r.rejected.size() <= 3);
}

TEST_CASE("repeated auth-revoked right after connecting backs off") {
    WsServer server(R"({"type":"error","error":{"code":"auth-revoked"}})");
    const Run r = run_stream(server.port, kDay, 4500ms);
    CHECK(server.connections >= 1);
    CHECK(r.rejected.size() >= 2 && r.rejected.size() <= 3);
    CHECK(r.rejected.size() >= 2 && r.rejected[1] == "tok-1");
}

TEST_CASE("a connection that stops answering PING is dropped and replaced") {
    WsServer server("", false);
    const Run r = run_stream(server.port, kDay, 4500ms, kFastPing);
    CHECK(server.connections == 2);
    CHECK(std::count(r.states.begin(), r.states.end(), "error") >= 1);
}

TEST_CASE("a quiet market with answered PINGs keeps the connection") {
    WsServer server;
    const Run r = run_stream(server.port, kDay, 4500ms, kFastPing);
    CHECK(server.connections == 1);
    CHECK((r.states == std::vector<std::string>{"connecting", "open"}));
}

TEST_CASE("a token refused in the WS handshake is reported as rejected, with a growing delay") {
    RefusingServer server(401);
    const Run r = run_stream(server.port, kDay, 4500ms);
    CHECK(r.rejected.size() >= 2 && r.rejected.size() <= 3);
    CHECK(r.rejected.size() >= 2 && r.rejected[0].empty() && r.rejected[1] == "tok-1");
}

TEST_CASE("a refused token stays rejected when replacing it fails") {
    RefusingServer server(401);
    const Run r = run_stream(server.port, kDay, 4500ms, {}, 2);
    CHECK(r.rejected.size() == 3 && r.rejected[1] == "tok-1" && r.rejected[2] == "tok-1");
}

TEST_CASE("other handshake failures do not replace the token") {
    RefusingServer server(403);
    const Run r = run_stream(server.port, kDay, 2000ms);
    CHECK(r.rejected == std::vector<std::string>(2));
}

TEST_MAIN
