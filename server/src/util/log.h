#pragma once

#include <string_view>

namespace tqtr {

// Never pass secrets, tokens, JWTs, or URLs containing credentials to these functions.
void log_info(std::string_view message);
void log_warn(std::string_view message);
void log_error(std::string_view message);

}  // namespace tqtr
