#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "notify/outage.h"
#include "realtime/event_hub.h"
#include "service/trading.h"
#include "toss/client.h"
#include "toss/ws_stream.h"

namespace tqtr {

// Keeps one Toss WebSocket per user with credentials, independent of browser connections, so fills
// are recorded and notified even when no tab is open.
class StreamManager {
public:
    StreamManager(std::string ws_url, TossRegistry& toss, TradingService& trading, EventHub& hub,
                  OutageMonitor& outage);
    ~StreamManager();

    void ensure(const std::string& user);
    void restart(const std::string& user);
    void remove(const std::string& user);
    void stop_all();

private:
    std::unique_ptr<TossStream> make(const std::string& user);
    void stop_stream(const std::string& user);

    std::string ws_url_;
    TossRegistry& toss_;
    TradingService& trading_;
    EventHub& hub_;
    OutageMonitor& outage_;
    std::mutex mu_;
    std::map<std::string, std::unique_ptr<TossStream>> streams_;
};

}  // namespace tqtr
