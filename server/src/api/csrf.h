#pragma once

#include <optional>
#include <string>
#include <vector>

#include "api_error.h"

namespace httplib {
class Server;
}

namespace tqtr {

struct CsrfPolicy {
    std::vector<std::string> allowed_origins;  // e.g. {"https://tqtr.example.com"}
};

// CSRF rules for state-changing /api requests (docs/DESIGN.md section 2):
// - Content-Type must be application/json. Cross-site forms can only send text/plain, urlencoded or multipart
//   without a CORS preflight, and nobody answers preflights for this API.
// - A present Origin must be allowed; without Origin, a present Sec-Fetch-Site must be "same-origin".
// GET/HEAD pass; OPTIONS is refused. Returns the error to send, or nullopt when the request may proceed.
std::optional<ApiError> csrf_violation(const std::string& method, const std::string& content_type,
                                       const std::string& origin, const std::string& sec_fetch_site,
                                       const CsrfPolicy& policy);

// Installs the rules as a pre-routing handler for every /api/ path, before authentication and handlers run.
void install_csrf_guard(httplib::Server& server, CsrfPolicy policy);

}  // namespace tqtr
