#include "notify/telegram.h"

#include <nlohmann/json.hpp>

#include "api_error.h"
#include "util/log.h"
#include "util/text.h"

namespace tqtr {

Telegram::Telegram(std::string bot_token, std::unique_ptr<HttpTransport> http)
    : token_(std::move(bot_token)), http_(std::move(http)) {
    if (enabled()) worker_ = std::thread([this] { run(); });
}

Telegram::~Telegram() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void Telegram::enqueue(const std::string& chat_id, std::string text) {
    if (!enabled() || chat_id.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (queue_.size() >= 200) queue_.pop_front();
        queue_.emplace_back(chat_id, std::move(text));
    }
    cv_.notify_one();
}

void Telegram::send_now(const std::string& chat_id, const std::string& text) {
    if (!enabled()) {
        throw ApiError(409, "telegram-not-configured", "서버에 텔레그램 봇 토큰(TELEGRAM_BOT_TOKEN)이 설정되지 않았습니다.");
    }
    if (chat_id.empty()) throw ApiError(409, "telegram-not-configured", "텔레그램 chat ID를 먼저 저장해 주세요.");
    std::string error;
    if (!deliver(chat_id, text, &error)) {
        throw ApiError(502, "telegram-failed", "텔레그램 발송에 실패했습니다: " + error);
    }
}

bool Telegram::deliver(const std::string& chat_id, const std::string& text, std::string* error) {
    HttpRequest req;
    req.method = "POST";
    req.path = "/bot" + token_ + "/sendMessage";
    req.content_type = "application/json";
    req.body = nlohmann::json{{"chat_id", chat_id}, {"text", text}, {"disable_web_page_preview", true}}.dump();
    try {
        const HttpResponse resp = http_->send(req);
        if (resp.status == 200) return true;
        const auto body = nlohmann::json::parse(resp.body, nullptr, false);
        const std::string desc = body.is_discarded() ? std::string() : json_str(body, "description");
        *error = "HTTP " + std::to_string(resp.status) + (desc.empty() ? "" : " " + desc);
    } catch (const TransportError&) {
        *error = "연결 실패";
    }
    return false;
}

void Telegram::run() {
    while (true) {
        std::pair<std::string, std::string> item;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (stop_ && queue_.empty()) return;
            item = std::move(queue_.front());
            queue_.pop_front();
        }
        std::string error;
        if (!deliver(item.first, item.second, &error)) log_warn("telegram delivery failed: " + error);
    }
}

}  // namespace tqtr
