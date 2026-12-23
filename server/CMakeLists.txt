cmake_minimum_required(VERSION 3.22)

project(tqtr_server VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)
find_package(OpenSSL 3.0 REQUIRED)

# cpp-httplib: HTTPS client (Toss, JWKS, Telegram) needs OpenSSL.
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE ON CACHE BOOL "" FORCE)
set(HTTPLIB_REQUIRE_OPENSSL ON CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG v0.18.6
    GIT_SHALLOW TRUE
)

set(JSON_BuildTests OFF CACHE INTERNAL "")

FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
    GIT_SHALLOW TRUE
)

# IXWebSocket: TLS WebSocket client for Toss realtime (OpenSSL, no zlib).
set(USE_TLS ON CACHE BOOL "" FORCE)
set(USE_OPEN_SSL ON CACHE BOOL "" FORCE)
set(USE_ZLIB OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    ixwebsocket
    GIT_REPOSITORY https://github.com/machinezone/IXWebSocket.git
    GIT_TAG v11.4.5
    GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(httplib nlohmann_json ixwebsocket)

add_library(tqtr_core STATIC
    src/api/csrf.cpp
    src/api/routes.cpp
    src/auth/access.cpp
    src/auth/jwks.cpp
    src/auth/jwt.cpp
    src/config.cpp
    src/crypto/secret_box.cpp
    src/db/sqlite.cpp
    src/db/store.cpp
    src/market/candle_cache.cpp
    src/market/candle_history.cpp
    src/market/symbols.cpp
    src/notify/outage.cpp
    src/notify/telegram.cpp
    src/realtime/event_hub.cpp
    src/realtime/sse_server.cpp
    src/risk/order_rules.cpp
    src/service/streams.cpp
    src/service/trading.cpp
    src/stats/pnl.cpp
    src/toss/client.cpp
    src/toss/errors.cpp
    src/toss/normalize.cpp
    src/toss/rate_limiter.cpp
    src/toss/transport.cpp
    src/toss/ws_stream.cpp
    src/util/base64.cpp
    src/util/log.cpp
    src/util/text.cpp
    src/util/time.cpp
)

target_include_directories(tqtr_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(tqtr_core
    PUBLIC
        httplib::httplib
        nlohmann_json::nlohmann_json
        ixwebsocket
        SQLite::SQLite3
        OpenSSL::SSL
        OpenSSL::Crypto
        Threads::Threads
)

add_executable(tqtr_server src/main.cpp)
target_link_libraries(tqtr_server PRIVATE tqtr_core)

if(MSVC)
    target_compile_options(tqtr_core PRIVATE /W4)
    target_compile_options(tqtr_server PRIVATE /W4)
else()
    target_compile_options(tqtr_core PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(tqtr_server PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(TQTR_BUILD_TESTS "Build server tests" OFF)
if(TQTR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
