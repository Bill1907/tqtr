#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>

#include <nlohmann/json.hpp>

#include "db/store.h"
#include "notify/telegram.h"
#include "realtime/event_hub.h"
#include "toss/client.h"

namespace tqtr {

// Pacing of the kill switch's cancel sweep.
struct SweepTiming {
    std::chrono::milliseconds retry_delay{250};  // after the first pass; doubles with every further pass
    std::chrono::milliseconds budget{30000};     // no repeated pass after this, even when Toss answers slowly
};

// Order placement, kill switch, order/fill ingestion and history sync for one user at a time. Everything covers
// kSymbols; orders of other symbols in the same account are neither recorded nor touched.
class TradingService {
public:
    TradingService(Store& store, TossRegistry& toss, EventHub& hub, Telegram& telegram, SweepTiming timing = {});

    nlohmann::json place_order(const std::string& user, const nlohmann::json& body);
    nlohmann::json modify_order(const std::string& user, const std::string& order_id, const nlohmann::json& body);
    nlohmann::json cancel_order(const std::string& user, const std::string& order_id);
    // Orders of `symbol`, or of all kSymbols when it is empty.
    nlohmann::json list_orders(const std::string& user, const std::string& status, const std::string& symbol);

    nlohmann::json kill_switch_state(const std::string& user);
    nlohmann::json set_kill_switch(const std::string& user, bool active, bool cancel_open_orders);

    // Pulls CLOSED (paged) and OPEN orders and records new fills. Idempotent. When a history cannot be read to the end,
    // records what did arrive, of the other symbols too, then throws ApiError and leaves the last-sync time alone, so
    // the next sync asks for the same period again.
    nlohmann::json sync(const std::string& user);

    // `data` of a personal:order WS frame.
    void on_order_event(const std::string& user, const nlohmann::json& data);

    void notify(const std::string& user, const std::string& text);
    void notify_server_error(const std::string& user, const std::string& what);

private:
    // Returns 1 when a new fill was recorded.
    int ingest_order(const std::string& user, const nlohmann::json& toss_order, int64_t fallback_time_ms,
                     const std::string& source, bool notify_fill);
    // Ingests REST orders oldest first; returns how many new fills were recorded.
    int ingest_rest_orders(const std::string& user, const nlohmann::json& orders, int64_t now);
    struct UserLocks {
        std::mutex sync;
        // Shared by everything that creates an order ID at Toss (placement from the kill-switch check through
        // acceptance, and modify), exclusive for the cancel sweep, so an in-flight order is either known to the
        // sweep or rejected by the switch.
        std::shared_mutex order_gate;
        // Orders kill-switch changes. Held only to save and publish one, never while acquiring order_gate, so a
        // turn-on takes effect without waiting for orders in flight.
        std::mutex switch_mu;
        std::condition_variable switch_cv;  // `sweeping` or `activations` changed
        uint64_t activations = 0;           // turn-ons so far
        int sweeping = 0;                   // turn-ons still waiting for order_gate or sweeping
    };
    UserLocks& locks(const std::string& user);
    // Throws ApiError(423) while the kill switch is on.
    void require_kill_switch_off(const std::string& user);
    // Throws ApiError(404) unless `order_id` is an order of this user for one of kSymbols.
    OrderRecord require_order(const std::string& user, const std::string& order_id);

    struct SweepResult {
        nlohmann::json canceled = nlohmann::json::array();  // {orderId, symbol} of the orders Toss shows as canceled
        nlohmann::json failed = nlohmann::json::array();    // {orderId, symbol, code, message}: every other outcome
        int filled = 0;                                     // of `failed`: filled before the cancel took effect
    };
    // Cancels every open order of kSymbols and re-reads Toss's lists until each one's final state is known, within a
    // bounded number of passes. Every order that may be open gets at least one cancel, with or without a working OPEN
    // list. The lists are read once for all symbols, so no symbol waits for the list of another. The caller holds
    // order_gate exclusively.
    SweepResult sweep_open_orders(const std::string& user);

    Store& store_;
    TossRegistry& toss_;
    EventHub& hub_;
    Telegram& telegram_;
    SweepTiming timing_;

    std::mutex mu_;
    std::map<std::string, std::unique_ptr<UserLocks>> user_locks_;
    std::map<std::string, int64_t> last_error_notice_;
};

}  // namespace tqtr
