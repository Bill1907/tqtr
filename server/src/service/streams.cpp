#include "service/streams.h"

#include <vector>

#include "market/symbols.h"
#include "toss/normalize.h"
#include "util/text.h"

namespace tqtr {

StreamManager::StreamManager(std::string ws_url, TossRegistry& toss, TradingService& trading, EventHub& hub,
                             OutageMonitor& outage)
    : ws_url_(std::move(ws_url)), toss_(toss), trading_(trading), hub_(hub), outage_(outage) {}

StreamManager::~StreamManager() { stop_all(); }

std::unique_ptr<TossStream> StreamManager::make(const std::string& user) {
    StreamHooks hooks;
    hooks.auth = [this, user](const std::string& rejected) { return toss_.get(user)->auth(rejected); };
    hooks.on_status = [this, user](const std::string& state, const std::string& message) {
        hub_.set_status(user, state, message);
        outage_.on_status(user, state, message);
    };
    hooks.on_connected = [this, user] { trading_.sync(user); };
    hooks.on_data = [this, user](const nlohmann::json& frame) {
        if (const auto market = market_event(frame)) {
            hub_.publish_market(user, market->symbol, market->name, market->data);
        } else if (starts_with(json_str(frame, "topic"), "personal:order:") && frame.contains("data")) {
            trading_.on_order_event(user, frame["data"]);
        }
    };
    return std::make_unique<TossStream>(ws_url_, std::vector<std::string>(kSymbols.begin(), kSymbols.end()),
                                        std::move(hooks));
}

void StreamManager::ensure(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    auto& slot = streams_[user];
    if (slot) return;
    slot = make(user);
    slot->start();
}

void StreamManager::restart(const std::string& user) {
    stop_stream(user);  // an outage goes on across the restart, so its recovery is still announced
    ensure(user);
}

void StreamManager::remove(const std::string& user) {
    stop_stream(user);
    outage_.forget(user);
}

void StreamManager::stop_stream(const std::string& user) {
    std::unique_ptr<TossStream> stream;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = streams_.find(user);
        if (it == streams_.end()) return;
        stream = std::move(it->second);
        streams_.erase(it);
    }
    stream->stop();
    hub_.set_status(user, "idle", "");
}

void StreamManager::stop_all() {
    std::map<std::string, std::unique_ptr<TossStream>> all;
    {
        std::lock_guard<std::mutex> lock(mu_);
        all.swap(streams_);
    }
    for (auto& [user, stream] : all) stream->stop();
}

}  // namespace tqtr
