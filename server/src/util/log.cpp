#include "util/log.h"

#include <iostream>
#include <mutex>

#include "util/time.h"

namespace tqtr {
namespace {

std::mutex& log_mutex() {
    static std::mutex m;
    return m;
}

void write(std::string_view level, std::string_view message) {
    const std::string ts = utc_iso(now_ms());
    std::lock_guard<std::mutex> lock(log_mutex());
    std::cerr << ts << ' ' << level << ' ' << message << '\n';
}

}  // namespace

void log_info(std::string_view message) { write("INFO", message); }
void log_warn(std::string_view message) { write("WARN", message); }
void log_error(std::string_view message) { write("ERROR", message); }

}  // namespace tqtr
