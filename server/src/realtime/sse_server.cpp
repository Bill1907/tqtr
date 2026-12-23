#include "realtime/sse_server.h"

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

#include "api_error.h"
#include "market/symbols.h"
#include "util/log.h"
#include "util/text.h"
#include "util/time.h"

namespace tqtr {

class SseServer::Wake {
public:
    Wake() {
        int fds[2];
        if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) throw std::runtime_error("pipe2 failed");
        read_fd = fds[0];
        write_fd = fds[1];
    }
    ~Wake() {
        ::close(read_fd);
        ::close(write_fd);
    }
    void notify() const {
        const char b = 1;
        const ssize_t n = ::write(write_fd, &b, 1);  // EAGAIN means a wake-up is already pending
        (void)n;
    }
    void drain() const {
        char buf[256];
        while (::read(read_fd, buf, sizeof(buf)) > 0) {
        }
    }
    int read_fd = -1;
    int write_fd = -1;
};

struct SseServer::Conn {
    enum class State { Reading, Authenticating, Streaming, Closing };
    uint64_t id = 0;
    int fd = -1;
    State state = State::Reading;
    std::string in;
    std::string out;
    int64_t deadline_ms = 0;  // Reading/Authenticating/Closing give-up time
    std::string user;
    SymbolSet symbols;
    std::shared_ptr<Subscriber> sub;
    int64_t opened_ms = 0;
    int64_t close_at_ms = 0;
    int64_t next_heartbeat_ms = 0;
};

namespace {

constexpr int64_t kAuthTimeoutMs = 15000;
constexpr int64_t kClosingTimeoutMs = 5000;
constexpr int64_t kAcceptPauseMs = 100;
constexpr int64_t kAcceptWarningIntervalMs = 60000;

const char* reason_phrase(int status) {
    switch (status) {
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        default: return "Error";
    }
}

// `symbols=QQQ,SQQQ` of a query string (the comma may be percent-encoded). Throws ApiError(400).
SymbolSet requested_symbols(const std::string& query) {
    static const std::string kName = "symbols=";
    SymbolSet out;
    std::size_t start = 0;
    while (start < query.size()) {
        const std::size_t end = std::min(query.find('&', start), query.size());
        if (query.compare(start, kName.size(), kName) == 0) {
            std::string value = query.substr(start + kName.size(), end - start - kName.size());
            for (const char* comma : {"%2C", "%2c"}) {
                for (std::size_t at; (at = value.find(comma)) != std::string::npos;) value.replace(at, 3, ",");
            }
            for (const std::string& symbol : split_csv(value)) out.insert(requested_symbol(symbol));
        }
        start = end + 1;
    }
    return out.empty() ? default_symbols() : out;
}

}  // namespace

SseServer::SseServer(EventHub& hub, Authenticate authenticate, InitialEvents initial_events, SseLimits limits)
    : hub_(hub),
      authenticate_(std::move(authenticate)),
      initial_events_(std::move(initial_events)),
      limits_(limits),
      wake_(std::make_shared<Wake>()) {}

SseServer::~SseServer() {
    stop();
    if (listen_fd_ >= 0) ::close(listen_fd_);
}

int SseServer::bind(const std::string& host, int port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || res == nullptr) {
        throw std::runtime_error("SSE: cannot resolve bind address " + host);
    }
    int fd = -1;
    for (addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        const int yes = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (::bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && ::listen(fd, 128) == 0) break;
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(res);
    if (fd < 0) throw std::runtime_error("SSE: cannot bind " + host + ":" + std::to_string(port));

    sockaddr_storage addr{};
    socklen_t len = sizeof(addr);
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
    int bound = port;
    if (addr.ss_family == AF_INET) bound = ntohs(reinterpret_cast<sockaddr_in*>(&addr)->sin_port);
    if (addr.ss_family == AF_INET6) bound = ntohs(reinterpret_cast<sockaddr_in6*>(&addr)->sin6_port);
    listen_fd_ = fd;
    return bound;
}

void SseServer::start() {
    if (loop_thread_.joinable()) return;
    stop_ = false;
    loop_thread_ = std::thread([this] { loop(); });
    auth_thread_ = std::thread([this] { auth_worker(); });
}

void SseServer::stop() {
    stop_ = true;
    {
        std::lock_guard<std::mutex> lock(auth_mu_);
    }
    auth_cv_.notify_all();
    wake_->notify();
    if (loop_thread_.joinable()) loop_thread_.join();
    if (auth_thread_.joinable()) auth_thread_.join();
}

void SseServer::auth_worker() {
    while (true) {
        AuthJob job;
        {
            std::unique_lock<std::mutex> lock(auth_mu_);
            auth_cv_.wait(lock, [this] { return stop_.load() || !auth_jobs_.empty(); });
            if (stop_) return;
            job = std::move(auth_jobs_.front());
            auth_jobs_.pop_front();
        }
        AuthResult r;
        r.conn_id = job.conn_id;
        try {
            r.identity = authenticate_(job.headers);
            r.ok = true;
        } catch (const ApiError& e) {
            r.status = e.status();
            r.code = e.code();
            r.message = e.what();
        } catch (const std::exception& e) {
            log_error(std::string("SSE authentication failed: ") + e.what());
            r.status = 500;
            r.code = "internal-error";
            r.message = "서버 내부 오류가 발생했습니다.";
        }
        {
            std::lock_guard<std::mutex> lock(auth_mu_);
            auth_results_.push_back(std::move(r));
        }
        wake_->notify();
    }
}

void SseServer::loop() {
    std::vector<pollfd> fds;
    std::vector<uint64_t> ids;
    while (!stop_) {
        const int64_t now = now_ms();
        fds.clear();
        ids.clear();
        fds.push_back({wake_->read_fd, POLLIN, 0});
        const bool accept_paused = now < accept_paused_until_ms_;
        fds.push_back({listen_fd_, static_cast<short>(listen_fd_ >= 0 && !accept_paused ? POLLIN : 0), 0});
        int64_t next = accept_paused ? accept_paused_until_ms_ : now + 1000;
        for (const auto& [id, c] : conns_) {
            short events = POLLIN;
            if (!c->out.empty()) events |= POLLOUT;
            fds.push_back({c->fd, events, 0});
            ids.push_back(id);
            if (c->state == Conn::State::Streaming) {
                next = std::min({next, c->next_heartbeat_ms, c->close_at_ms});
            } else {
                next = std::min(next, c->deadline_ms);
            }
        }
        const int timeout = static_cast<int>(std::clamp<int64_t>(next - now, 0, 1000));
        if (::poll(fds.data(), fds.size(), timeout) < 0 && errno != EINTR) {
            log_error(std::string("SSE poll failed: ") + std::strerror(errno));
            continue;
        }
        const int64_t t = now_ms();
        if (fds[0].revents & POLLIN) wake_->drain();
        if (fds[1].revents & POLLIN) accept_all(t);

        for (std::size_t i = 0; i < ids.size(); ++i) {
            const auto it = conns_.find(ids[i]);
            if (it == conns_.end()) continue;
            Conn& c = *it->second;
            const short re = fds[i + 2].revents;
            if (re & (POLLERR | POLLNVAL)) {
                close_conn(ids[i]);
                continue;
            }
            if (re & (POLLIN | POLLHUP)) {
                on_readable(c, t);
                if (conns_.find(ids[i]) == conns_.end()) continue;
            }
            if ((re & POLLOUT) && !flush(c)) close_conn(ids[i]);
        }

        apply_auth_results(t);

        std::vector<uint64_t> to_close;
        for (auto& [id, c] : conns_) {
            if (c->state != Conn::State::Streaming && t >= c->deadline_ms) {
                to_close.push_back(id);
                continue;
            }
            if (c->state == Conn::State::Streaming) {
                // Credentials expire (JWT exp) or the lifetime cap is reached: drop the stream so the browser
                // reconnects through Access and is authenticated again.
                if (t >= c->close_at_ms || c->sub->closed()) {
                    to_close.push_back(id);
                    continue;
                }
                c->out += c->sub->take_all();
                if (t >= c->next_heartbeat_ms) {
                    c->out += ": ping\n\n";
                    c->next_heartbeat_ms = t + limits_.heartbeat_ms;
                }
                if (c->out.size() > limits_.max_buffered_bytes) {
                    log_warn("SSE consumer too slow, disconnecting " + c->user);
                    to_close.push_back(id);
                    continue;
                }
            }
            if (!c->out.empty() && !flush(*c)) {
                to_close.push_back(id);
                continue;
            }
            if (c->state == Conn::State::Closing && c->out.empty()) to_close.push_back(id);
        }
        for (const uint64_t id : to_close) close_conn(id);
    }

    std::vector<uint64_t> all;
    for (const auto& [id, c] : conns_) all.push_back(id);
    for (const uint64_t id : all) close_conn(id);
}

void SseServer::accept_all(int64_t now) {
    while (true) {
        const int fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            const int err = errno;
            if (err == EINTR || err == ECONNABORTED) continue;
            if (err == EAGAIN || err == EWOULDBLOCK) return;
            // e.g. EMFILE: the connection stays in the backlog and keeps the socket readable, so polling it right
            // away would spin until a descriptor is free.
            accept_paused_until_ms_ = now + kAcceptPauseMs;
            if (now - last_accept_warning_ms_ >= kAcceptWarningIntervalMs) {
                last_accept_warning_ms_ = now;
                log_warn(std::string("SSE accept failed, retrying: ") + std::strerror(err));
            }
            return;
        }
        auto conn = std::make_unique<Conn>();
        conn->id = next_id_++;
        conn->fd = fd;
        conn->deadline_ms = now + limits_.request_timeout_ms;
        Conn& ref = *conn;
        conns_.emplace(ref.id, std::move(conn));
        if (conns_.size() > limits_.total) {
            respond_error(ref, 503, "too-many-streams", "실시간 연결이 너무 많습니다. 잠시 후 다시 시도해 주세요.");
        }
    }
}

void SseServer::on_readable(Conn& c, int64_t now) {
    char buf[4096];
    while (true) {
        const ssize_t n = ::recv(c.fd, buf, sizeof(buf), 0);
        if (n > 0) {
            if (c.state == Conn::State::Reading) {
                c.in.append(buf, static_cast<std::size_t>(n));
                if (c.in.size() > limits_.max_request_bytes) {
                    respond_error(c, 431, "bad-request", "요청 헤더가 너무 큽니다.");
                    return;
                }
            }
            continue;  // after the request line, client bytes are ignored
        }
        if (n == 0) {
            close_conn(c.id);
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        close_conn(c.id);
        return;
    }
    if (c.state == Conn::State::Reading && c.in.find("\r\n\r\n") != std::string::npos) on_request(c, now);
}

void SseServer::on_request(Conn& c, int64_t now) {
    const std::string head = c.in.substr(0, c.in.find("\r\n\r\n"));
    c.in.clear();
    std::size_t line_end = head.find("\r\n");
    const std::string request_line = head.substr(0, line_end);
    const std::size_t sp1 = request_line.find(' ');
    const std::size_t sp2 = sp1 == std::string::npos ? sp1 : request_line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        respond_error(c, 400, "bad-request", "잘못된 요청입니다.");
        return;
    }
    const std::string method = request_line.substr(0, sp1);
    std::string target = request_line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::size_t question = target.find('?');
    const std::string query = question == std::string::npos ? std::string() : target.substr(question + 1);
    target.resize(std::min(question, target.size()));
    if (method != "GET") {
        respond_error(c, 405, "method-not-allowed", "허용되지 않은 요청입니다.");
        return;
    }
    if (target != "/api/stream") {
        respond_error(c, 404, "not-found", "요청한 경로를 처리할 수 없습니다.");
        return;
    }
    try {
        c.symbols = requested_symbols(query);
    } catch (const ApiError& e) {
        respond_error(c, e.status(), e.code(), e.what());
        return;
    }

    AuthJob job;
    job.conn_id = c.id;
    while (line_end != std::string::npos) {
        const std::size_t start = line_end + 2;
        line_end = head.find("\r\n", start);
        const std::string line = head.substr(start, line_end == std::string::npos ? std::string::npos : line_end - start);
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        job.headers[to_lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
    }
    c.state = Conn::State::Authenticating;
    c.deadline_ms = now + kAuthTimeoutMs;
    {
        std::lock_guard<std::mutex> lock(auth_mu_);
        auth_jobs_.push_back(std::move(job));
    }
    auth_cv_.notify_one();
}

void SseServer::apply_auth_results(int64_t now) {
    std::deque<AuthResult> results;
    {
        std::lock_guard<std::mutex> lock(auth_mu_);
        results.swap(auth_results_);
    }
    for (const AuthResult& r : results) {
        const auto it = conns_.find(r.conn_id);
        if (it == conns_.end() || it->second->state != Conn::State::Authenticating) continue;
        if (!r.ok) {
            respond_error(*it->second, r.status, r.code, r.message);
        } else {
            start_stream(*it->second, r.identity, now);
        }
    }
}

void SseServer::start_stream(Conn& c, const SseIdentity& id, int64_t now) {
    if (id.user.empty() || id.expires_at_ms <= now) {
        respond_error(c, 401, "unauthorized", "인증이 만료되었습니다. 페이지를 새로고침해 주세요.");
        return;
    }
    // Per-user cap: refuse the NEW stream with a non-200 status. EventSource then stops auto-reconnecting and the
    // web app backs off exponentially. Evicting the oldest stream instead would make tabs evict each other in a
    // loop, because a cleanly ended 200 stream is retried after `retry:` (3 s).
    std::size_t mine = 0;
    for (const auto& [cid, other] : conns_) {
        if (other->state == Conn::State::Streaming && other->user == id.user) ++mine;
    }
    if (mine >= limits_.per_user) {
        respond_error(c, 429, "too-many-streams",
                      "이 계정의 실시간 연결이 너무 많습니다(최대 " + std::to_string(limits_.per_user) +
                          "개). 다른 탭이나 기기의 화면을 닫아 주세요.");
        return;
    }

    std::string initial;
    try {
        initial = initial_events_(id.user);
    } catch (const std::exception& e) {
        log_error(std::string("SSE initial events failed: ") + e.what());
        respond_error(c, 500, "internal-error", "서버 내부 오류가 발생했습니다.");
        return;
    }

    c.user = id.user;
    c.state = Conn::State::Streaming;
    c.opened_ms = now;
    c.close_at_ms = std::min(id.expires_at_ms, now + limits_.max_lifetime_ms);
    c.next_heartbeat_ms = now + limits_.heartbeat_ms;
    c.out =
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\n"
        "X-Accel-Buffering: no\r\nConnection: close\r\n\r\nretry: 3000\n\n" +
        initial;
    const std::shared_ptr<Wake> wake = wake_;
    c.sub = hub_.subscribe(id.user, [wake] { wake->notify(); }, c.symbols);
    ++streams_;
}

void SseServer::respond_error(Conn& c, int status, const std::string& code, const std::string& message) {
    const std::string body =
        nlohmann::json{{"error", {{"code", code}, {"message", message}}}}.dump(-1, ' ', false,
                                                                            nlohmann::json::error_handler_t::replace);
    c.out = "HTTP/1.1 " + std::to_string(status) + " " + reason_phrase(status) +
            "\r\nContent-Type: application/json; charset=utf-8\r\nCache-Control: no-store\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    c.state = Conn::State::Closing;
    c.deadline_ms = now_ms() + kClosingTimeoutMs;
}

bool SseServer::flush(Conn& c) {
    std::size_t sent = 0;
    while (sent < c.out.size()) {
        const ssize_t n = ::send(c.fd, c.out.data() + sent, c.out.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        return false;
    }
    c.out.erase(0, sent);
    return true;
}

void SseServer::close_conn(uint64_t id) {
    const auto it = conns_.find(id);
    if (it == conns_.end()) return;
    Conn& c = *it->second;
    if (c.state == Conn::State::Authenticating) {
        // Otherwise a stalled JWKS fetch is followed by authenticating connections that already gave up.
        std::lock_guard<std::mutex> lock(auth_mu_);
        std::erase_if(auth_jobs_, [id](const AuthJob& job) { return job.conn_id == id; });
    }
    if (c.sub) {
        hub_.unsubscribe(c.user, c.sub);
        --streams_;
    }
    ::close(c.fd);
    conns_.erase(it);
}

}  // namespace tqtr
