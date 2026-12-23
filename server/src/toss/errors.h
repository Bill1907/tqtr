#pragma once

#include <string>

#include "api_error.h"
#include "toss/transport.h"

namespace tqtr {

// Korean user-facing explanation for a Toss error code; `fallback` is Toss's own message.
std::string toss_user_message(const std::string& code, const std::string& fallback);

// Converts a non-2xx Toss response (REST envelope or OAuth2 error) into an ApiError.
// Toss 401/403/5xx become 502 so the browser does not confuse them with its own Access session.
ApiError toss_error_from_response(const HttpResponse& response);

}  // namespace tqtr
