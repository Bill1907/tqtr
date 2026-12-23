#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "toss/client.h"

namespace tqtr {

struct StreamHooks {
    // `rejected_token`: the token Toss refused for this stream (auth-revoked, or 401 in the handshake), or empty.
    std::function<TossAuth(const std::string& rejected_token)> auth;
    std::function<void(const nlohmann::json& frame)> on_data;  // frames with type == "message"
    std::function<void(const std::string& state, const std::string& message)> on_status;
    std::function<void()> on_connected;  // after the subscription declaration (resync point)
};

struct StreamTiming {
    std::chrono::milliseconds ping_interval{60000};
    // A connection on which nothing arrives for this long after a PING is dead. Toss answers every PING, even while
    // the market is closed. At most ping_interval.
    std::chrono::milliseconds pong_timeout{20000};
};

// One user's Toss WebSocket session (docs/DESIGN.md section 3): declares trade/orderbook of all symbols and
// personal:order, sends text PING every 60 s and drops the connection when nothing answers, reconnects with exponential
// backoff + jitter, re-issues the token when Toss refuses it and when it is due for refresh.
class TossStream {
public:
    TossStream(std::string url, std::vector<std::string> symbols, StreamHooks hooks, StreamTiming timing = {});
    ~TossStream();
    TossStream(const TossStream&) = delete;
    TossStream& operator=(const TossStream&) = delete;

    void start();
    void stop();

    static std::string declaration(const std::vector<std::string>& symbols, int64_t account_seq);

private:
    void run();
    void handle_text(const std::string& text);
    bool sleep_for(std::chrono::milliseconds d);  // false when stopped

    std::string url_;
    std::vector<std::string> symbols_;
    StreamHooks hooks_;
    StreamTiming timing_;

    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    bool opened_ = false;
    bool closed_ = false;
    std::string close_reason_;
    std::atomic<bool> token_revoked_{false};
    std::atomic<bool> redeclare_{false};
    std::atomic<bool> awaiting_reply_{false};  // a PING was sent and no frame has arrived since
    std::thread thread_;
};

}  // namespace tqtr
