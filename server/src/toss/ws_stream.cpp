#include "toss/ws_stream.h"

#include <algorithm>
#include <memory>
#include <random>

#include <ixwebsocket/IXWebSocket.h>

#include "api_error.h"
#include "util/log.h"
#include "util/text.h"
#include "util/time.h"

namespace tqtr {
namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

std::chrono::milliseconds with_jitter(std::chrono::milliseconds base) {
    static thread_local std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<long long> dist(0, std::max<long long>(1, base.count() / 4));
    return base + std::chrono::milliseconds(dist(rng));
}

}  // namespace

TossStream::TossStream(std::string url, std::vector<std::string> symbols, StreamHooks hooks, StreamTiming timing)
    : url_(std::move(url)), symbols_(std::move(symbols)), hooks_(std::move(hooks)), timing_(timing) {}

TossStream::~TossStream() { stop(); }

void TossStream::start() {
    std::lock_guard<std::mutex> lock(mu_);
    if (thread_.joinable()) return;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void TossStream::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join();
}

std::string TossStream::declaration(const std::vector<std::string>& symbols, int64_t account_seq) {
    const nlohmann::json decl = nlohmann::json::array({
        {{"type", "trade:us"}, {"codes", symbols}},
        {{"type", "orderbook:us"}, {"codes", symbols}},
        {{"type", "personal:order"}, {"codes", nlohmann::json::array({std::to_string(account_seq)})}},
    });
    return decl.dump();
}

bool TossStream::sleep_for(std::chrono::milliseconds d) {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait_for(lock, d, [this] { return stop_; });
    return !stop_;
}

void TossStream::handle_text(const std::string& text) {
    const auto j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;
    const std::string type = json_str(j, "type");
    try {
        if (type == "message") {
            hooks_.on_data(j);
        } else if (type == "error") {
            const std::string code = j.contains("error") ? json_str(j["error"], "code") : std::string();
            log_warn("toss ws error frame: " + code);
            if (code == "auth-revoked") token_revoked_ = true;
            if (code == "rate-limit-exceeded") redeclare_ = true;
        } else if (type == "subscriptions") {
            if (j.contains("rejected") && j["rejected"].is_array() && !j["rejected"].empty()) {
                std::string targets;
                for (const auto& r : j["rejected"]) {
                    targets += (targets.empty() ? "" : ", ") + json_str(r, "target") + "(" + json_str(r, "code") + ")";
                }
                log_warn("toss ws subscription rejected: " + targets);
                hooks_.on_status("open", "일부 실시간 구독이 거부되었습니다: " + targets);
            }
        }
    } catch (const std::exception& e) {
        log_error(std::string("toss ws frame handling failed: ") + e.what());
    }
}

void TossStream::run() {
    std::chrono::milliseconds backoff = 1s;
    std::string last_token;
    while (true) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stop_) return;
        }

        TossAuth auth;
        const bool refused = token_revoked_.exchange(false);
        try {
            auth = hooks_.auth(refused ? last_token : std::string());
            last_token = auth.access_token;
        } catch (const std::exception& e) {
            if (refused) token_revoked_ = true;  // still not replaced
            const auto* api = dynamic_cast<const ApiError*>(&e);
            hooks_.on_status("error", e.what());
            // Missing/invalid credentials will not fix themselves quickly; back off harder.
            const bool permanent = api && (api->code() == "credentials-missing" || api->code() == "invalid_client" ||
                                           api->code() == "ip-not-allowed");
            if (!sleep_for(with_jitter(permanent ? std::max<std::chrono::milliseconds>(backoff, 60s) : backoff))) return;
            backoff = std::min<std::chrono::milliseconds>(backoff * 2, permanent ? std::chrono::milliseconds(5min) : 60s);
            continue;
        }

        auto ws = std::make_unique<ix::WebSocket>();
        ws->setUrl(url_);
        ix::WebSocketHttpHeaders headers;
        headers["Authorization"] = "Bearer " + auth.access_token;
        ws->setExtraHeaders(headers);
        ws->disableAutomaticReconnection();
        {
            std::lock_guard<std::mutex> lock(mu_);
            opened_ = false;
            closed_ = false;
            close_reason_.clear();
        }
        ws->setOnMessageCallback([this](const ix::WebSocketMessagePtr& msg) {
            if (msg->type == ix::WebSocketMessageType::Message) {
                awaiting_reply_ = false;
                handle_text(msg->str);
                return;
            }
            if (msg->type == ix::WebSocketMessageType::Open) {
                std::lock_guard<std::mutex> lock(mu_);
                opened_ = true;
            } else if (msg->type == ix::WebSocketMessageType::Close) {
                std::lock_guard<std::mutex> lock(mu_);
                closed_ = true;
                close_reason_ = "토스 실시간 연결이 끊겼습니다" +
                                (msg->closeInfo.reason.empty() ? std::string() : " (" + msg->closeInfo.reason + ")");
            } else if (msg->type == ix::WebSocketMessageType::Error) {
                std::lock_guard<std::mutex> lock(mu_);
                closed_ = true;
                close_reason_ = "토스 실시간 연결 실패";
                if (msg->errorInfo.http_status != 0) {
                    close_reason_ += " (HTTP " + std::to_string(msg->errorInfo.http_status) + ")";
                }
                // Retried after the backoff below, so a token that keeps being refused is not re-issued in a loop.
                if (msg->errorInfo.http_status == 401) token_revoked_ = true;
                log_warn("toss ws error: " + msg->errorInfo.reason);
            } else {
                return;
            }
            cv_.notify_all();
        });

        hooks_.on_status("connecting", "");
        ws->start();
        bool opened = false;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait_for(lock, 20s, [this] { return stop_ || opened_ || closed_; });
            opened = opened_ && !closed_ && !stop_;
        }
        const auto connected_at = SteadyClock::now();
        bool token_rollover = false;
        bool unresponsive = false;
        if (opened) {
            ws->sendText(declaration(symbols_, auth.account_seq));
            hooks_.on_status("open", "");
            try {
                hooks_.on_connected();
            } catch (const std::exception& e) {
                log_warn(std::string("resync after connect failed: ") + e.what());
            }
            auto next_ping = SteadyClock::now() + timing_.ping_interval;
            auto reply_due = next_ping;
            awaiting_reply_ = false;
            while (true) {
                {
                    std::unique_lock<std::mutex> lock(mu_);
                    cv_.wait_for(lock, 1s, [this] { return stop_ || closed_; });
                    if (stop_ || closed_) break;
                }
                const auto now = SteadyClock::now();
                // A half-open TCP connection accepts writes for minutes; only a missing reply shows that it is dead.
                if (awaiting_reply_ && now >= reply_due) {
                    log_warn("toss ws: no reply to PING, reconnecting");
                    unresponsive = true;
                    break;
                }
                if (now >= next_ping) {
                    awaiting_reply_ = true;
                    ws->sendText("PING");
                    next_ping = now + timing_.ping_interval;
                    reply_due = now + timing_.pong_timeout;
                }
                if (redeclare_.exchange(false)) ws->sendText(declaration(symbols_, auth.account_seq));
                // From refresh_at_ms on the client re-issues on the next auth() (or REST already did).
                if (token_revoked_ || now_ms() >= auth.refresh_at_ms) {
                    token_rollover = true;
                    break;
                }
            }
        }
        ws->stop();
        ws.reset();

        std::string reason;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stop_) return;
            reason = unresponsive ? "토스 실시간 연결이 응답하지 않습니다" : close_reason_;
        }
        const bool stable = opened && SteadyClock::now() - connected_at > 60s;
        if (stable) backoff = 1s;
        // A token that has to be replaced right after connecting (tiny expires_in, or another program re-issuing it)
        // must not turn into a re-issue loop, so only a stable stream reconnects at once.
        if (token_rollover && stable) continue;
        hooks_.on_status("error", reason.empty() ? "토스 실시간 연결 재시도 중" : reason + " — 재연결 중");
        if (!sleep_for(with_jitter(backoff))) return;
        backoff = std::min<std::chrono::milliseconds>(backoff * 2, 60s);
    }
}

}  // namespace tqtr
