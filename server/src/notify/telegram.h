#pragma once

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "toss/transport.h"

namespace tqtr {

// Telegram Bot API sender. The bot token is server-wide (TELEGRAM_BOT_TOKEN); chat IDs are per user.
// enqueue() never blocks a request; send_now() is for the settings test button.
// The token is part of the request path and is never logged.
class Telegram {
public:
    // Empty token or null transport disables sending.
    Telegram(std::string bot_token, std::unique_ptr<HttpTransport> http);
    ~Telegram();
    Telegram(const Telegram&) = delete;
    Telegram& operator=(const Telegram&) = delete;

    bool enabled() const { return !token_.empty() && http_ != nullptr; }
    void enqueue(const std::string& chat_id, std::string text);
    // Throws ApiError on failure.
    void send_now(const std::string& chat_id, const std::string& text);

private:
    void run();
    bool deliver(const std::string& chat_id, const std::string& text, std::string* error);

    std::string token_;
    std::unique_ptr<HttpTransport> http_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::pair<std::string, std::string>> queue_;
    bool stop_ = false;
    std::thread worker_;
};

}  // namespace tqtr
