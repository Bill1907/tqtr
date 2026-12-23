#include "realtime/event_hub.h"

#include <algorithm>

namespace tqtr {

void Subscriber::push(std::string chunk, bool lossy) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (closed_) return;
        if (queue_.size() >= kMaxQueued) {
            const auto oldest = std::find_if(queue_.begin(), queue_.end(), [](const Item& i) { return i.lossy; });
            if (oldest != queue_.end()) {
                queue_.erase(oldest);
            } else if (lossy) {
                return;
            } else {
                closed_ = true;
                queue_.clear();
            }
        }
        if (!closed_) queue_.push_back({std::move(chunk), lossy});
    }
    cv_.notify_one();
    if (on_push_) on_push_();
}

std::string Subscriber::take_locked() {
    std::string out;
    for (const Item& i : queue_) out += i.chunk;
    queue_.clear();
    return out;
}

std::string Subscriber::take_all() {
    std::lock_guard<std::mutex> lock(mu_);
    return take_locked();
}

std::optional<std::string> Subscriber::drain(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait_for(lock, timeout, [this] { return closed_ || !queue_.empty(); });
    if (queue_.empty()) return std::nullopt;
    return take_locked();
}

void Subscriber::close() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
    }
    cv_.notify_all();
}

bool Subscriber::closed() const {
    std::lock_guard<std::mutex> lock(mu_);
    return closed_;
}

std::string EventHub::format_event(const std::string& event, const nlohmann::json& data) {
    return "event: " + event + "\ndata: " + data.dump() + "\n\n";
}

std::shared_ptr<Subscriber> EventHub::subscribe(const std::string& user, std::function<void()> on_push,
                                                SymbolSet symbols) {
    auto sub = std::make_shared<Subscriber>(std::move(on_push), std::move(symbols));
    std::lock_guard<std::mutex> lock(mu_);
    subs_[user].insert(sub);
    return sub;
}

void EventHub::unsubscribe(const std::string& user, const std::shared_ptr<Subscriber>& sub) {
    sub->close();
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = subs_.find(user);
    if (it == subs_.end()) return;
    it->second.erase(sub);
    if (it->second.empty()) subs_.erase(it);
}

std::vector<std::shared_ptr<Subscriber>> EventHub::subscribers(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = subs_.find(user);
    if (it == subs_.end()) return {};
    return {it->second.begin(), it->second.end()};
}

void EventHub::publish(const std::string& user, const std::string& event, const nlohmann::json& data) {
    const auto targets = subscribers(user);
    if (targets.empty()) return;
    const std::string chunk = format_event(event, data);
    for (const auto& s : targets) s->push(chunk, false);
}

void EventHub::publish_market(const std::string& user, const std::string& symbol, const std::string& event,
                              const nlohmann::json& data) {
    auto targets = subscribers(user);
    std::erase_if(targets, [&symbol](const auto& s) { return !s->wants(symbol); });
    if (targets.empty()) return;
    const std::string chunk = format_event(event, data);
    for (const auto& s : targets) s->push(chunk, true);
}

std::size_t EventHub::subscriber_count(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = subs_.find(user);
    return it == subs_.end() ? 0 : it->second.size();
}

void EventHub::close_all() {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& [user, set] : subs_) {
        for (const auto& s : set) s->close();
    }
    subs_.clear();
}

void EventHub::set_status(const std::string& user, const std::string& state, const std::string& message) {
    const nlohmann::json st = {{"state", state},
                               {"message", message.empty() ? nlohmann::json(nullptr) : nlohmann::json(message)}};
    {
        std::lock_guard<std::mutex> lock(mu_);
        status_[user] = st;
    }
    publish(user, "status", st);
}

nlohmann::json EventHub::status(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = status_.find(user);
    if (it == status_.end()) return {{"state", "idle"}, {"message", nullptr}};
    return it->second;
}

}  // namespace tqtr
