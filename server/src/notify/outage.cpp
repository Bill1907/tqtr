#include "notify/outage.h"

#include <chrono>
#include <exception>
#include <utility>
#include <vector>

#include "util/log.h"

namespace tqtr {
namespace {

std::string minutes(int64_t ms) { return std::to_string(ms / 60000) + "분"; }

}  // namespace

OutageMonitor::OutageMonitor(Send send, OutagePolicy policy, Clock clock)
    : send_(std::move(send)), policy_(policy), clock_(std::move(clock)) {}

OutageMonitor::~OutageMonitor() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

int64_t OutageMonitor::steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void OutageMonitor::start() {
    thread_ = std::thread([this] {
        std::unique_lock<std::mutex> lock(mu_);
        while (!cv_.wait_for(lock, std::chrono::milliseconds(policy_.poll_interval_ms), [this] { return stop_; })) {
            lock.unlock();
            poll();
            lock.lock();
        }
    });
}

std::string OutageMonitor::advance(User& u, int64_t now) const {
    if (!u.down_since) return {};
    if (u.open_since) {
        if (now - *u.open_since < policy_.stable_after_ms) return {};
        const int64_t length = *u.open_since - *u.down_since;
        const bool announce = u.alerted;
        u.down_since.reset();
        u.alerted = false;
        u.reason.clear();
        if (!announce) return {};
        // The resync after a reconnect records missed fills without notifying them.
        return "✅ 토스 실시간 연결이 복구되었습니다(약 " + minutes(length) +
               " 끊김). 끊긴 동안의 체결은 알림 없이 기록되니 주문 내역을 확인해 주세요.";
    }
    if (u.alerted || now - *u.down_since < policy_.alert_after_ms) return {};
    u.alerted = true;
    return "⚠️ 토스 실시간 연결이 " + minutes(policy_.alert_after_ms) +
           " 넘게 끊겨 있습니다. 복구될 때까지 실시간 시세와 체결 알림이 오지 않을 수 있습니다." +
           (u.reason.empty() ? std::string() : "\n사유: " + u.reason);
}

void OutageMonitor::deliver(const std::string& user, const std::string& text) {
    // Runs on stream and poll threads, where an escaping exception would end the process.
    try {
        send_(user, text);
    } catch (const std::exception& e) {
        log_error(std::string("outage notice failed: ") + e.what());
    }
}

void OutageMonitor::on_status(const std::string& user, const std::string& state, const std::string& message) {
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const int64_t now = clock_();
        User& u = users_[user];
        text = advance(u, now);  // the time spent in the previous state counts first
        if (state == "open") {
            if (!u.open_since) u.open_since = now;
        } else {
            u.open_since.reset();
            if (!u.down_since) u.down_since = now;
            if (!message.empty()) u.reason = message;
            if (text.empty()) text = advance(u, now);
        }
    }
    if (!text.empty()) deliver(user, text);
}

void OutageMonitor::forget(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    users_.erase(user);
}

void OutageMonitor::poll() {
    std::vector<std::pair<std::string, std::string>> due;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const int64_t now = clock_();
        for (auto& [user, u] : users_) {
            std::string text = advance(u, now);
            if (!text.empty()) due.emplace_back(user, std::move(text));
        }
    }
    for (const auto& [user, text] : due) deliver(user, text);
}

}  // namespace tqtr
