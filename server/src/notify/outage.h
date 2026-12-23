#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace tqtr {

struct OutagePolicy {
    int64_t alert_after_ms = 3 * 60 * 1000;  // an outage this long is worth a message
    int64_t stable_after_ms = 60 * 1000;     // an uninterrupted connection this long ends the outage
    int64_t poll_interval_ms = 5000;
};

// Turns each user's Toss stream status into at most two messages per outage: one when the stream has been
// down for alert_after_ms, one when it is back. The outage ends only after stable_after_ms of uninterrupted
// connection, so a stream that keeps opening and dropping is one outage, not many short ones.
// State is in memory: a server restart starts over.
class OutageMonitor {
public:
    using Send = std::function<void(const std::string& user, const std::string& text)>;
    using Clock = std::function<int64_t()>;  // monotonic milliseconds

    explicit OutageMonitor(Send send, OutagePolicy policy = {}, Clock clock = steady_ms);
    ~OutageMonitor();
    OutageMonitor(const OutageMonitor&) = delete;
    OutageMonitor& operator=(const OutageMonitor&) = delete;

    // Runs poll() every poll_interval_ms on a background thread.
    void start();

    // State and message as reported by TossStream; every state other than "open" counts as down.
    void on_status(const std::string& user, const std::string& state, const std::string& message);
    // The user no longer has a stream (credentials deleted): drop the outage without a message.
    void forget(const std::string& user);
    // Sends the messages that have become due.
    void poll();

    static int64_t steady_ms();

private:
    struct User {
        std::optional<int64_t> down_since;  // set while an outage is in progress
        std::optional<int64_t> open_since;  // set while connected
        bool alerted = false;
        std::string reason;
    };

    // Moves `u` to `now` and returns the message that became due, or an empty string.
    std::string advance(User& u, int64_t now) const;
    void deliver(const std::string& user, const std::string& text);

    Send send_;
    OutagePolicy policy_;
    Clock clock_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::map<std::string, User> users_;
    std::thread thread_;
};

}  // namespace tqtr
