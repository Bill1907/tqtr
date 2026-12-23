#include "api/csrf.h"

#include <algorithm>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "util/log.h"
#include "util/text.h"

namespace tqtr {

std::optional<ApiError> csrf_violation(const std::string& method, const std::string& content_type,
                                       const std::string& origin, const std::string& sec_fetch_site,
                                       const CsrfPolicy& policy) {
    if (method == "GET" || method == "HEAD") return std::nullopt;
    if (method == "OPTIONS") return ApiError(405, "method-not-allowed", "허용되지 않은 요청입니다.");

    const std::string media = to_lower(trim(content_type.substr(0, content_type.find(';'))));
    if (media != "application/json") {
        return ApiError(415, "unsupported-content-type", "요청은 application/json이어야 합니다.");
    }
    if (!origin.empty()) {
        const std::string o = to_lower(trim(origin));
        const bool allowed = std::any_of(policy.allowed_origins.begin(), policy.allowed_origins.end(),
                                         [&](const std::string& a) { return to_lower(a) == o; });
        if (!allowed) return ApiError(403, "csrf-rejected", "다른 사이트에서 온 요청은 처리하지 않습니다.");
    } else if (!sec_fetch_site.empty() && to_lower(trim(sec_fetch_site)) != "same-origin") {
        return ApiError(403, "csrf-rejected", "다른 사이트에서 온 요청은 처리하지 않습니다.");
    }
    return std::nullopt;
}

void install_csrf_guard(httplib::Server& server, CsrfPolicy policy) {
    server.set_pre_routing_handler(
        [policy = std::move(policy)](const httplib::Request& req, httplib::Response& res) {
            if (!starts_with(req.path, "/api/")) return httplib::Server::HandlerResponse::Unhandled;
            const auto violation =
                csrf_violation(req.method, req.get_header_value("Content-Type"), req.get_header_value("Origin"),
                               req.get_header_value("Sec-Fetch-Site"), policy);
            if (!violation) return httplib::Server::HandlerResponse::Unhandled;
            log_warn("rejected " + req.method + " " + req.path + ": " + violation->code());
            res.status = violation->status();
            res.set_header("Cache-Control", "no-store");
            res.set_content(
                nlohmann::json{{"error", {{"code", violation->code()}, {"message", violation->what()}}}}.dump(),
                "application/json; charset=utf-8");
            return httplib::Server::HandlerResponse::Handled;
        });
}

}  // namespace tqtr
