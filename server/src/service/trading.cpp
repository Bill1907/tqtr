#include "service/trading.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "api_error.h"
#include "market/symbols.h"
#include "risk/order_rules.h"
#include "toss/normalize.h"
#include "util/log.h"
#include "util/text.h"
#include "util/time.h"

namespace tqtr {
namespace {

std::string fmt(double v, int decimals) {
    std::array<char, 64> buf{};
    std::snprintf(buf.data(), buf.size(), "%.*f", decimals, v);
    return buf.data();
}

std::string qty_text(double q) {
    std::string s = fmt(q, 6);
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

std::string side_ko(const std::string& side) { return side == "BUY" ? "매수" : side == "SELL" ? "매도" : side; }

void validate_order_id(const std::string& id) {
    bool ok = !id.empty() && id.size() <= 128;
    for (const char c : id) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) ok = false;
    }
    if (!ok) throw ApiError(400, "bad-request", "주문 ID 형식이 올바르지 않습니다.");
}

bool is_rejection(const ApiError& e) {
    return e.status() >= 400 && e.status() < 500 && e.status() != 429 && e.code() != "credentials-missing" &&
           e.code() != "credentials-changed" && e.code() != "rate-limited";
}

// "3건 (TQQQ 2, QQQ 1)" of a list of {symbol, ...}.
std::string count_by_symbol(const nlohmann::json& orders) {
    std::string parts;
    for (const std::string_view symbol : kSymbols) {
        const auto n = std::count_if(orders.begin(), orders.end(),
                                     [symbol](const nlohmann::json& o) { return json_str(o, "symbol") == symbol; });
        if (n > 0) parts += (parts.empty() ? "" : ", ") + std::string(symbol) + " " + std::to_string(n);
    }
    return std::to_string(orders.size()) + "건" + (parts.empty() ? "" : " (" + parts + ")");
}

// How an order ended, as far as the cancel sweep is concerned.
enum class End { Unknown, Canceled, Filled, Other };

// Of an order in the CLOSED list, which is over whatever its status: a partly filled day order that expired stays
// PARTIAL_FILLED. With an accepted cancel, that status means the rest was canceled.
End end_of(const std::string& closed_status, bool cancel_accepted) {
    if (closed_status == "CANCELED") return End::Canceled;
    if (closed_status == "PARTIAL_FILLED" && cancel_accepted) return End::Canceled;
    if (closed_status == "FILLED") return End::Filled;
    return End::Other;
}

// What a refused cancel says about the order.
End end_of(const ApiError& refusal) {
    if (refusal.code() == "already-canceled") return End::Canceled;
    if (refusal.code() == "already-filled") return End::Filled;
    if (refusal.code() == "already-modified" || refusal.code() == "already-rejected") return End::Other;
    return End::Unknown;
}

// The `orders` array of a GET /orders result, or an empty array.
nlohmann::json orders_in(nlohmann::json result) {
    if (result.is_object() && result.contains("orders") && result["orders"].is_array()) {
        return std::move(result["orders"]);
    }
    return nlohmann::json::array();
}

constexpr int kSweepPasses = 4;
// How long an order Toss accepted may be missing from its OPEN list before the sweep relies on the list alone.
constexpr int64_t kUnlistedWindowMs = 60 * 1000;
constexpr int kConfirmPages = 5;  // of the CLOSED list, 100 orders each
constexpr int64_t kDayMs = 24LL * 3600 * 1000;
// Without an OPEN list the sweep goes by this server's records. All orders are DAY orders, so none stays open this
// long, weekends and holidays included; older records that look open have ended unseen.
constexpr int64_t kKnownOrderWindowMs = 7 * kDayMs;

// Every sync re-reads this much: Toss may report final costs only at settlement, days after the fill.
constexpr int64_t kSyncOverlapMs = 7 * kDayMs;

}  // namespace

TradingService::TradingService(Store& store, TossRegistry& toss, EventHub& hub, Telegram& telegram,
                               SweepTiming timing)
    : store_(store), toss_(toss), hub_(hub), telegram_(telegram), timing_(timing) {}

nlohmann::json TradingService::place_order(const std::string& user, const nlohmann::json& body) {
    const ValidatedOrder order = validate_order(body);
    require_kill_switch_off(user);  // refuses at once, even while a sweep holds the gate
    std::shared_lock<std::shared_mutex> gate(locks(user).order_gate);
    require_kill_switch_off(user);  // may have been turned on while waiting
    nlohmann::json result;
    try {
        result = toss_.get(user)->create_order(to_toss_order_body(order));
    } catch (const ApiError& e) {
        if (is_rejection(e)) {
            notify(user, "❌ 주문 거부: " + order.symbol + " " + side_ko(order.side) + " " + order.quantity + "주" +
                             (order.price.empty() ? " 시장가" : " @ $" + order.price) + "\n사유: " + e.what());
        }
        throw;
    }
    const std::string order_id = json_str(result, "orderId");
    if (order_id.empty()) throw ApiError(502, "upstream-invalid", "토스증권 주문 응답에 주문 ID가 없습니다.");

    OrderRecord rec;
    rec.order_id = order_id;
    rec.client_order_id = order.client_order_id;
    rec.symbol = order.symbol;
    rec.side = order.side;
    rec.order_type = order.order_type;
    rec.status = "PENDING";
    if (!order.price.empty()) rec.price = std::stod(order.price);
    rec.quantity = std::stod(order.quantity);
    rec.ordered_at = now_ms();
    store_.record_accepted_order(user, rec, rec.ordered_at);
    log_info("order placed by " + user + " symbol=" + order.symbol + " side=" + order.side + " type=" + order.order_type);
    return {{"orderId", order_id}, {"clientOrderId", order.client_order_id}};
}

nlohmann::json TradingService::modify_order(const std::string& user, const std::string& order_id,
                                            const nlohmann::json& body) {
    validate_order_id(order_id);
    if (!body.is_object() || !body.contains("price")) throw ApiError(400, "bad-request", "정정할 가격이 필요합니다.");
    const std::string price = validate_price(body["price"]);
    // Allowed while the kill switch is on, but never concurrent with its sweep: the replacement has a new order ID
    // that a list read before the modify does not contain. Waits for a requested sweep first, because the gate admits
    // shared owners ahead of a waiting exclusive one.
    UserLocks& l = locks(user);
    {
        std::unique_lock<std::mutex> lock(l.switch_mu);
        l.switch_cv.wait(lock, [&l] { return l.sweeping == 0; });
    }
    std::shared_lock<std::shared_mutex> gate(l.order_gate);
    OrderRecord rec = require_order(user, order_id);
    const nlohmann::json toss_body = {{"orderType", "LIMIT"}, {"price", price}};
    const int64_t requested_at = now_ms();
    const auto result = toss_.get(user)->modify_order(order_id, toss_body);
    const std::string new_id = json_str(result, "orderId");
    if (new_id.empty()) throw ApiError(502, "upstream-invalid", "토스증권 정정 응답에 주문 ID가 없습니다.");

    // An order must never be linked to itself: its own fills would count as inherited.
    if (new_id != order_id) store_.record_replacement(user, new_id, order_id, requested_at, rec.quantity);
    rec.order_id = new_id;
    rec.client_order_id.reset();
    rec.status = "PENDING";
    rec.price = std::stod(price);
    rec.ordered_at = now_ms();
    store_.record_accepted_order(user, rec, rec.ordered_at);
    return {{"orderId", new_id}};
}

nlohmann::json TradingService::cancel_order(const std::string& user, const std::string& order_id) {
    validate_order_id(order_id);
    require_order(user, order_id);
    const auto result = toss_.get(user)->cancel_order(order_id);
    return {{"orderId", json_str(result, "orderId")}};
}

nlohmann::json TradingService::list_orders(const std::string& user, const std::string& status,
                                           const std::string& symbol) {
    if (status != "OPEN" && status != "CLOSED") {
        throw ApiError(400, "bad-request", "status는 OPEN 또는 CLOSED여야 합니다.");
    }
    // An OPEN list is complete, but a CLOSED one ends after 100 orders: asked for all symbols at once, it could be full
    // of orders this service does not handle.
    std::vector<std::string> lists{symbol};
    if (symbol.empty() && status == "CLOSED") lists = {kSymbols.begin(), kSymbols.end()};
    const auto client = toss_.get(user);
    nlohmann::json orders = nlohmann::json::array();
    for (const std::string& list : lists) {
        const auto listed = orders_in(client->list_orders(status, list, "", ""));
        ingest_rest_orders(user, listed, now_ms());
        for (const auto& o : listed) {
            const std::string of = json_str(o, "symbol");
            if (list.empty() ? is_known_symbol(of) : of == list) orders.push_back(normalize_order(o));
        }
    }
    return {{"orders", orders}};
}

nlohmann::json TradingService::kill_switch_state(const std::string& user) {
    const Settings s = store_.settings(user);
    return {{"active", s.kill_switch},
            {"activatedAt", s.kill_switch_at ? nlohmann::json(*s.kill_switch_at) : nlohmann::json(nullptr)}};
}

OrderRecord TradingService::require_order(const std::string& user, const std::string& order_id) {
    auto known = store_.order(user, order_id);
    if (!known) {
        list_orders(user, "OPEN", "");  // records this user's open orders
        known = store_.order(user, order_id);
    }
    if (!known || !is_known_symbol(known->symbol)) {
        throw ApiError(404, "not-found", "TQQQ, QQQ, SQQQ 주문 중에서 찾을 수 없습니다. 주문 목록을 새로고침해 주세요.");
    }
    return *known;
}

void TradingService::require_kill_switch_off(const std::string& user) {
    if (store_.settings(user).kill_switch) {
        throw ApiError(423, "kill-switch-active", "킬스위치가 켜져 있어 신규 주문이 차단되었습니다. 해제한 뒤 주문해 주세요.");
    }
}

nlohmann::json TradingService::set_kill_switch(const std::string& user, bool active, bool cancel_open_orders) {
    UserLocks& l = locks(user);
    // Under switch_mu, so the stored state and the published events change in the same order.
    const auto save = [&] {
        store_.set_kill_switch(user, active, now_ms());
        nlohmann::json saved = kill_switch_state(user);
        hub_.publish(user, "killswitch", saved);
        log_info("kill switch " + std::string(active ? "on" : "off") + " by " + user);
        return saved;
    };
    nlohmann::json state;
    SweepResult sweep;
    if (active) {
        {
            std::lock_guard<std::mutex> lock(l.switch_mu);
            state = save();  // blocks new orders from here on, before waiting for anything
            ++l.activations;
            ++l.sweeping;
        }
        struct Finish {
            UserLocks& l;
            ~Finish() {
                {
                    std::lock_guard<std::mutex> lock(l.switch_mu);
                    --l.sweeping;
                }
                l.switch_cv.notify_all();
            }
        } finish{l};
        // Orders that read the switch before it was on own the gate until Toss has answered. Released before `finish`.
        std::unique_lock<std::shared_mutex> gate(l.order_gate);
        if (cancel_open_orders) sweep = sweep_open_orders(user);
    } else {
        std::unique_lock<std::mutex> lock(l.switch_mu);
        const uint64_t seen = l.activations;
        // A sweep must not catch orders placed after this request, so it ends first. A turn-on that arrives meanwhile
        // is the later decision and stays.
        l.switch_cv.wait(lock, [&] { return l.sweeping == 0 || l.activations != seen; });
        state = l.activations == seen ? save() : kill_switch_state(user);
    }
    if (active) {
        std::string text = "🛑 킬스위치 작동: 신규 주문 차단";
        if (cancel_open_orders) {
            nlohmann::json unconfirmed = nlohmann::json::array();
            for (const auto& o : sweep.failed) {
                if (o["code"] != "already-filled") unconfirmed.push_back(o);
            }
            text += "\n미체결 취소 " + count_by_symbol(sweep.canceled);
            if (sweep.filled > 0) text += ", 취소 전 체결 " + std::to_string(sweep.filled) + "건";
            if (!unconfirmed.empty()) {
                text += ", 취소 확인 안 됨 " + count_by_symbol(unconfirmed) + " — 주문 목록을 확인해 주세요";
            }
        }
        notify(user, text);
    } else if (state["active"] == false) {
        notify(user, "✅ 킬스위치 해제: 신규 주문 허용");
    }
    // `canceled` lists bare IDs for web pages loaded before `canceledOrders` existed.
    state["canceled"] = nlohmann::json::array();
    for (const auto& o : sweep.canceled) state["canceled"].push_back(o["orderId"]);
    state["canceledOrders"] = std::move(sweep.canceled);
    state["failed"] = std::move(sweep.failed);
    return state;
}

TradingService::SweepResult TradingService::sweep_open_orders(const std::string& user) {
    struct Target {
        std::string symbol;
        int64_t ordered_at = 0;
        bool listed = false;     // in the latest OPEN list
        bool canceling = false;  // listed as PENDING_CANCEL
        bool tried = false;      // a cancel was sent
        bool accepted = false;   // the last cancel was accepted, which does not settle it: the broker may refuse or fill
        End end = End::Unknown;
        std::optional<ApiError> error;  // why the last cancel failed
    };
    std::map<std::string, Target> targets;
    const auto add_known_since = [&](int64_t since) {
        for (const std::string_view symbol : kSymbols) {
            for (const auto& o : store_.open_orders(user, std::string(symbol), since)) {
                Target& t = targets[o.order_id];
                t.symbol = o.symbol;
                t.ordered_at = o.ordered_at;
            }
        }
    };

    // Looks up how orders that left the OPEN list ended. Uses the CLOSED list because GET /orders/{id} was observed to
    // keep showing a canceled order as PENDING under its own ID (docs/UNVERIFIED.md).
    const auto confirm = [&] {
        const auto pending = [](const Target& t) { return t.tried && !t.listed && t.end == End::Unknown; };
        const auto any_pending = [&] {
            return std::any_of(targets.begin(), targets.end(), [&](const auto& entry) { return pending(entry.second); });
        };
        if (!any_pending()) return;
        int64_t oldest = now_ms();
        for (const auto& [id, t] : targets) {
            if (pending(t)) oldest = std::min(oldest, t.ordered_at);
        }
        try {
            std::string cursor;
            for (int page = 0; page < kConfirmPages; ++page) {
                auto res = toss_.get(user)->list_orders("CLOSED", "", kst_date(oldest - kDayMs), cursor);
                cursor = json_str(res, "nextCursor");
                for (const auto& o : orders_in(std::move(res))) {
                    const auto it = targets.find(json_str(o, "orderId"));
                    if (it == targets.end() || !pending(it->second)) continue;
                    it->second.end = end_of(json_str(o, "status"), it->second.accepted);
                }
                if (cursor.empty() || !any_pending()) break;
            }
        } catch (const ApiError& e) {
            log_warn("kill switch: cannot read final order states: " + e.code());
        }
    };

    std::optional<ApiError> list_error;
    const auto refresh = [&] {
        try {
            const auto orders = orders_in(toss_.get(user)->list_orders("OPEN", "", "", ""));
            list_error.reset();
            for (auto& [id, t] : targets) t.listed = t.canceling = false;
            for (const auto& o : orders) {
                const std::string id = json_str(o, "orderId");
                const std::string symbol = json_str(o, "symbol");
                if (id.empty() || !is_known_symbol(symbol)) continue;
                Target& t = targets[id];
                t.symbol = symbol;
                t.ordered_at = order_record_from(o).ordered_at;
                t.listed = true;
                t.canceling = json_str(o, "status") == "PENDING_CANCEL";
                t.end = End::Unknown;
            }
        } catch (const ApiError& e) {
            list_error = e;
            add_known_since(now_ms() - kKnownOrderWindowMs);
        }
        confirm();
    };
    const auto settled = [&] {
        return !list_error && std::all_of(targets.begin(), targets.end(),
                                          [](const auto& entry) { return entry.second.end != End::Unknown; });
    };

    const auto give_up_at = std::chrono::steady_clock::now() + timing_.budget;
    // Orders accepted moments ago may be missing from Toss's OPEN list.
    add_known_since(now_ms() - kUnlistedWindowMs);
    refresh();
    for (int pass = 0; !settled(); ++pass) {
        // The limits end repetition only: an order that never got a cancel still gets one.
        const bool may_repeat = pass < kSweepPasses && std::chrono::steady_clock::now() < give_up_at;
        bool sent = false;
        for (auto& [id, t] : targets) {
            const bool live = t.end == End::Unknown && !t.canceling && (t.listed || !t.accepted);
            if (!live || (t.tried && !may_repeat)) continue;
            sent = true;
            t.tried = true;
            t.accepted = false;
            t.error.reset();
            try {
                toss_.get(user)->cancel_order(id);
                t.accepted = true;
                t.listed = false;  // until a newer list says otherwise
            } catch (const ApiError& e) {
                t.error = e;
                t.end = end_of(e);
            }
        }
        if (!sent && !may_repeat) break;
        if (list_error && list_error->code() == "credentials-missing") break;
        std::this_thread::sleep_for(timing_.retry_delay * (1 << std::min(pass, kSweepPasses - 1)));
        refresh();
        if (!may_repeat) break;
    }

    SweepResult result;
    const auto fail = [&result](const std::string& id, const nlohmann::json& symbol, const std::string& code,
                                const std::string& message) {
        log_warn("kill switch: order '" + id + "' not canceled or not confirmed: " + code);
        result.failed.push_back({{"orderId", id}, {"symbol", symbol}, {"code", code}, {"message", message}});
    };
    for (const auto& [id, t] : targets) {
        if (t.end == End::Canceled) {
            result.canceled.push_back({{"orderId", id}, {"symbol", t.symbol}});
        } else if (t.end == End::Filled) {
            ++result.filled;
            fail(id, t.symbol, "already-filled", "취소되기 전에 전량 체결되었습니다.");
        } else if (t.end == End::Other) {
            continue;  // rejected, or replaced by an order that is a target of its own
        } else if (t.canceling || (t.accepted && !t.listed)) {
            fail(id, t.symbol, "cancel-pending",
                 "취소 요청이 접수됐지만 아직 확정되지 않았습니다. 주문 목록을 확인해 주세요.");
        } else if (t.error) {
            fail(id, t.symbol, t.error->code(), t.error->what());
        } else if (t.tried) {
            fail(id, t.symbol, "still-open", "취소를 요청했지만 주문이 아직 남아 있습니다. 주문 목록을 확인해 주세요.");
        } else {
            fail(id, t.symbol, "not-requested", "취소를 요청하지 못했습니다. 주문 목록에서 바로 취소해 주세요.");
        }
    }
    if (list_error) fail("", nullptr, list_error->code(), list_error->what());
    return result;
}

TradingService::UserLocks& TradingService::locks(const std::string& user) {
    std::lock_guard<std::mutex> lock(mu_);
    auto& slot = user_locks_[user];
    if (!slot) slot = std::make_unique<UserLocks>();
    return *slot;
}

nlohmann::json TradingService::sync(const std::string& user) {
    std::lock_guard<std::mutex> sync_lock(locks(user).sync);
    auto client = toss_.get(user);
    const Settings settings = store_.settings(user);
    // No `from` means the whole history (Toss docs).
    const std::string from =
        settings.last_sync_at ? kst_date(*settings.last_sync_at - kSyncOverlapMs) : std::string();
    const int64_t started = now_ms();

    // Collected first: pages may come newest first, and fills must be recorded in order.
    nlohmann::json orders = nlohmann::json::array();
    const auto append = [&orders](nlohmann::json page) {
        for (auto& o : page) orders.push_back(std::move(o));
    };
    std::optional<ApiError> incomplete;  // why, of the first list that could not be read to the end
    // Asked per symbol: the account's history may hold any number of orders of other symbols.
    for (const std::string_view symbol : kSymbols) {
        try {
            bool complete = false;
            std::string cursor;
            for (int page = 0; page < 500; ++page) {
                auto res = client->list_orders("CLOSED", std::string(symbol), from, cursor);
                complete = !(res.contains("hasNext") && res["hasNext"].is_boolean() && res["hasNext"].get<bool>());
                cursor = json_str(res, "nextCursor");
                append(orders_in(std::move(res)));
                if (complete || cursor.empty()) break;
            }
            if (!complete) {
                throw ApiError(502, "upstream-invalid",
                               "토스증권 " + std::string(symbol) +
                                   " 주문 내역을 끝까지 받지 못했습니다. 잠시 후 다시 동기화해 주세요.");
            }
        } catch (const ApiError& e) {
            log_warn("sync for " + user + ": history of " + std::string(symbol) + " is incomplete: " + e.code());
            if (!incomplete) incomplete = e;
        }
    }
    try {
        append(orders_in(client->list_orders("OPEN", "", "", "")));
    } catch (const ApiError& e) {
        if (!incomplete) incomplete = e;
    }
    const int new_fills = ingest_rest_orders(user, orders, started);
    if (incomplete) throw *incomplete;
    if (!settings.last_sync_at) {
        for (const std::string_view symbol : kSymbols) {
            const auto fills = store_.fills(user, std::string(symbol));
            if (!fills.empty() && fills.front().side == "SELL") {
                log_warn("first sync for " + user + ": the " + std::string(symbol) +
                         " history starts with a sell, so earlier buys are missing (docs/UNVERIFIED.md)");
            }
        }
    }
    store_.set_last_sync(user, started);
    log_info("sync for " + user + ": from=" + (from.empty() ? "all" : from) + " orders=" +
             std::to_string(orders.size()) + " newFills=" + std::to_string(new_fills));
    return {{"orders", orders.size()}, {"newFills", new_fills}, {"lastSyncAt", started}};
}

int TradingService::ingest_rest_orders(const std::string& user, const nlohmann::json& orders, int64_t now) {
    std::vector<std::pair<int64_t, const nlohmann::json*>> by_time;
    by_time.reserve(orders.size());
    for (const auto& o : orders) by_time.emplace_back(order_record_from(o).ordered_at, &o);
    std::stable_sort(by_time.begin(), by_time.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    int new_fills = 0;
    for (const auto& [ordered_at, order] : by_time) new_fills += ingest_order(user, *order, now, "rest", false);
    return new_fills;
}

int TradingService::ingest_order(const std::string& user, const nlohmann::json& o, int64_t fallback_time_ms,
                                 const std::string& source, bool notify_fill) {
    if (!o.is_object() || !is_known_symbol(json_str(o, "symbol"))) return 0;
    const OrderRecord rec = order_record_from(o);
    if (rec.order_id.empty()) return 0;
    store_.upsert_order(user, rec, now_ms());
    const auto snap = fill_snapshot_from(o, fallback_time_ms, source);
    if (!snap) return 0;
    const auto fill = store_.record_fill_snapshot(user, *snap);
    if (!fill) return 0;
    if (rec.status == "CANCEL_REJECTED" || rec.status == "REPLACE_REJECTED") {
        // Toss creates a separate order for a refused cancel or modify; that order cannot have been filled itself.
        log_warn("order " + rec.order_id + " (" + rec.status +
                 ") reports fills; recorded, but they may repeat the original order's (docs/UNVERIFIED.md)");
    }
    hub_.publish(user, "fill", fill_to_json(*fill));
    if (notify_fill) {
        const bool complete = rec.filled_quantity + 1e-9 >= rec.quantity;
        notify(user, std::string(complete ? "✅ 체결" : "🟡 부분 체결") + ": " + fill->symbol + " " + side_ko(fill->side) + " " +
                         qty_text(fill->quantity) + "주 @ $" + fmt(fill->price, fill->price >= 1 ? 2 : 4) +
                         "\n누적 " + qty_text(rec.filled_quantity) + "/" + qty_text(rec.quantity) + "주");
    }
    return 1;
}

void TradingService::on_order_event(const std::string& user, const nlohmann::json& data) {
    if (!data.is_object() || !data.contains("order") || !data["order"].is_object()) return;
    const auto& order = data["order"];
    const std::string event = json_str(data, "event");
    if (const std::string symbol = json_str(order, "symbol"); is_known_symbol(symbol)) {
        ingest_order(user, order, now_ms(), "ws", true);
        if (event == "REJECTED") {
            const auto price = json_opt_num(order, "price");
            notify(user, "❌ 주문 거부(토스): " + symbol + " " + side_ko(json_str(order, "side")) + " " +
                             qty_text(json_num(order, "quantity")) + "주" +
                             (price ? " @ $" + fmt(*price, *price >= 1 ? 2 : 4) : std::string(" 시장가")));
        }
    }
    hub_.publish(user, "order", {{"event", event}, {"order", normalize_order(order)}});
}

void TradingService::notify(const std::string& user, const std::string& text) {
    const auto chat = store_.settings(user).telegram_chat_id;
    if (chat && !chat->empty()) telegram_.enqueue(*chat, text);
}

void TradingService::notify_server_error(const std::string& user, const std::string& what) {
    const int64_t now = now_ms();
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto& last = last_error_notice_[user];
        if (now - last < 60000) return;
        last = now;
    }
    notify(user, "⚠️ tqtr 서버 오류: " + what);
}

}  // namespace tqtr
