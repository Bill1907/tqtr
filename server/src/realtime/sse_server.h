#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "realtime/event_hub.h"

namespace tqtr {

struct SseIdentity {
    std::string user;
    int64_t expires_at_ms = 0;  // the stream is closed at this time; the browser reconnects and re-authenticates
};

struct SseLimits {
    std::size_t per_user = 10;         // a user's streams beyond this are refused with 429
    std::size_t total = 200;           // connections beyond this get 503
    int64_t max_lifetime_ms = 15 * 60 * 1000;  // forces periodic re-authentication even with long-lived JWTs
    int64_t heartbeat_ms = 15000;
    int64_t request_timeout_ms = 10000;
    std::size_t max_request_bytes = 16 * 1024;
    std::size_t max_buffered_bytes = 1024 * 1024;  // slower consumers are disconnected
};

// Event-loop SSE server (docs/DESIGN.md section 3): one poll() thread serves every `GET /api/stream[?symbols=QQQ]`
// connection with non-blocking sockets, so open streams never hold HTTP worker threads. Authentication runs on
// one helper thread because it may fetch JWKS.
class SseServer {
public:
    // Receives lower-cased request header names. Throws ApiError to reject.
    using Authenticate = std::function<SseIdentity(const std::map<std::string, std::string>& headers)>;
    // SSE text sent right after the response headers (hello/status/killswitch snapshots).
    using InitialEvents = std::function<std::string(const std::string& user)>;

    SseServer(EventHub& hub, Authenticate authenticate, InitialEvents initial_events, SseLimits limits = {});
    ~SseServer();
    SseServer(const SseServer&) = delete;
    SseServer& operator=(const SseServer&) = delete;

    // Binds and listens; returns the bound port (pass 0 for an ephemeral port). Throws std::runtime_error.
    int bind(const std::string& host, int port);
    void start();
    void stop();

    std::size_t stream_count() const { return streams_.load(); }

private:
    struct Conn;
    struct AuthJob {
        uint64_t conn_id;
        std::map<std::string, std::string> headers;
    };
    struct AuthResult {
        uint64_t conn_id;
        bool ok = false;
        SseIdentity identity;
        int status = 0;
        std::string code;
        std::string message;
    };
    class Wake;

    void loop();
    void auth_worker();
    void accept_all(int64_t now);
    void on_readable(Conn& c, int64_t now);
    void on_request(Conn& c, int64_t now);
    void apply_auth_results(int64_t now);
    void start_stream(Conn& c, const SseIdentity& id, int64_t now);
    void respond_error(Conn& c, int status, const std::string& code, const std::string& message);
    bool flush(Conn& c);  // false when the connection failed
    void close_conn(uint64_t id);

    EventHub& hub_;
    Authenticate authenticate_;
    InitialEvents initial_events_;
    SseLimits limits_;

    int listen_fd_ = -1;
    std::shared_ptr<Wake> wake_;
    std::atomic<bool> stop_{false};
    std::atomic<std::size_t> streams_{0};
    std::thread loop_thread_;
    std::thread auth_thread_;

    // Loop thread only.
    std::map<uint64_t, std::unique_ptr<Conn>> conns_;
    uint64_t next_id_ = 1;
    int64_t accept_paused_until_ms_ = 0;
    int64_t last_accept_warning_ms_ = 0;

    std::mutex auth_mu_;
    std::condition_variable auth_cv_;
    std::deque<AuthJob> auth_jobs_;  // only of connections that are still open, so at most limits_.total
    std::deque<AuthResult> auth_results_;
};

}  // namespace tqtr
