#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "market/symbols.h"

namespace tqtr {

// The symbols a stream asked market data for. Without a request it is kDefaultSymbol: pages loaded before symbols
// existed show every trade and orderbook as TQQQ.
using SymbolSet = std::set<std::string>;
inline SymbolSet default_symbols() { return {std::string(kDefaultSymbol)}; }

// One SSE connection's outbound queue. When it is full, market data (`lossy`) is dropped oldest first; order, fill,
// kill-switch and status events never are. If those alone fill it the subscriber is closed, so the browser
// reconnects and reloads its state.
class Subscriber {
public:
    static constexpr std::size_t kMaxQueued = 1000;

    // `on_push` (optional) is called after every push, outside the lock, e.g. to wake an event loop.
    explicit Subscriber(std::function<void()> on_push = {}, SymbolSet symbols = default_symbols())
        : symbols_(std::move(symbols)), on_push_(std::move(on_push)) {}

    bool wants(const std::string& symbol) const { return symbols_.count(symbol) > 0; }
    void push(std::string chunk, bool lossy);
    // All queued chunks concatenated (empty when nothing is queued). Never blocks.
    std::string take_all();
    // All queued chunks concatenated, or nullopt after `timeout` with nothing queued (or when closed).
    std::optional<std::string> drain(std::chrono::milliseconds timeout);
    void close();
    bool closed() const;

private:
    struct Item {
        std::string chunk;
        bool lossy;
    };
    std::string take_locked();

    const SymbolSet symbols_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    bool closed_ = false;
    std::function<void()> on_push_;
};

// Per-user fan-out. Events published for a user reach only that user's subscribers.
class EventHub {
public:
    std::shared_ptr<Subscriber> subscribe(const std::string& user, std::function<void()> on_push = {},
                                          SymbolSet symbols = default_symbols());
    void unsubscribe(const std::string& user, const std::shared_ptr<Subscriber>& sub);
    void publish(const std::string& user, const std::string& event, const nlohmann::json& data);
    // Market data (`trade`, `orderbook`): only to subscribers that asked for `symbol`, and lossy.
    void publish_market(const std::string& user, const std::string& symbol, const std::string& event,
                        const nlohmann::json& data);
    std::size_t subscriber_count(const std::string& user);
    void close_all();

    // Toss WS state for the user, also published as the `status` event.
    void set_status(const std::string& user, const std::string& state, const std::string& message);
    nlohmann::json status(const std::string& user);

    static std::string format_event(const std::string& event, const nlohmann::json& data);

private:
    std::vector<std::shared_ptr<Subscriber>> subscribers(const std::string& user);

    std::mutex mu_;
    std::map<std::string, std::set<std::shared_ptr<Subscriber>>> subs_;
    std::map<std::string, nlohmann::json> status_;
};

}  // namespace tqtr
