#pragma once

#include "auth/access.h"
#include "crypto/secret_box.h"
#include "db/store.h"
#include "market/candle_history.h"
#include "notify/telegram.h"
#include "realtime/event_hub.h"
#include "service/streams.h"
#include "service/trading.h"
#include "toss/client.h"

namespace httplib {
class Server;
}

namespace tqtr {

struct AppContext {
    Store& store;
    AccessAuthenticator& auth;
    TossRegistry& toss;
    TradingService& trading;
    StreamManager& streams;
    EventHub& hub;
    Telegram& telegram;
    const SecretBox& box;
    CandleHistory& candles;
};

// Registers /health (public) and every /api route (Access-authenticated), per docs/DESIGN.md section 11.
void register_routes(httplib::Server& server, AppContext& ctx);

// hello/status/killswitch snapshot sent at the start of each SSE stream.
std::string sse_initial_events(AppContext& ctx, const std::string& user);

}  // namespace tqtr
