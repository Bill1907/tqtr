#include "toss/transport.h"

#include <httplib.h>

#include "util/text.h"

namespace tqtr {
namespace {
constexpr std::size_t kMaxIdle = 8;
}

HttplibTransport::HttplibTransport(std::string base_url, std::chrono::seconds timeout)
    : base_url_(std::move(base_url)), timeout_(timeout) {}

HttplibTransport::~HttplibTransport() = default;

std::unique_ptr<httplib::Client> HttplibTransport::acquire() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!idle_.empty()) {
            auto c = std::move(idle_.back());
            idle_.pop_back();
            return c;
        }
    }
    auto c = std::make_unique<httplib::Client>(base_url_);
    c->set_connection_timeout(5, 0);
    c->set_read_timeout(static_cast<time_t>(timeout_.count()), 0);
    c->set_write_timeout(static_cast<time_t>(timeout_.count()), 0);
    c->set_keep_alive(true);
    c->enable_server_certificate_verification(true);
    return c;
}

void HttplibTransport::release(std::unique_ptr<httplib::Client> client) {
    std::lock_guard<std::mutex> lock(mu_);
    if (idle_.size() < kMaxIdle) idle_.push_back(std::move(client));
}

HttpResponse HttplibTransport::send(const HttpRequest& request) {
    auto client = acquire();
    httplib::Headers headers;
    for (const auto& [k, v] : request.headers) headers.emplace(k, v);

    httplib::Result result = [&]() {
        if (request.method == "GET") return client->Get(request.path, headers);
        if (request.method == "DELETE") return client->Delete(request.path, headers, request.body, request.content_type);
        return client->Post(request.path, headers, request.body, request.content_type);
    }();

    if (!result) {
        // Drop the connection; it may be half-closed.
        throw TransportError("HTTP request failed: " + httplib::to_string(result.error()));
    }
    HttpResponse out;
    out.status = result->status;
    out.body = result->body;
    for (const auto& [k, v] : result->headers) out.headers[to_lower(k)] = v;
    release(std::move(client));
    return out;
}

}  // namespace tqtr
