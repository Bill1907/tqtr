#pragma once

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace httplib {
class Client;
}

namespace tqtr {

struct HttpRequest {
    std::string method;  // GET | POST | DELETE
    std::string path;    // path + query, e.g. "/api/v1/orders?status=OPEN"
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::string content_type;
};

struct HttpResponse {
    int status = 0;
    std::string body;
    std::map<std::string, std::string> headers;  // lower-case names

    std::string header(const std::string& lower_name) const {
        const auto it = headers.find(lower_name);
        return it == headers.end() ? std::string() : it->second;
    }
};

class TransportError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class HttpTransport {
public:
    virtual ~HttpTransport() = default;
    // Throws TransportError when no HTTP response was received.
    virtual HttpResponse send(const HttpRequest& request) = 0;
};

// cpp-httplib (OpenSSL) transport with a small keep-alive connection pool. Verifies server certificates
// against the system CA store.
class HttplibTransport : public HttpTransport {
public:
    explicit HttplibTransport(std::string base_url, std::chrono::seconds timeout = std::chrono::seconds(15));
    ~HttplibTransport() override;

    HttpResponse send(const HttpRequest& request) override;

private:
    std::unique_ptr<httplib::Client> acquire();
    void release(std::unique_ptr<httplib::Client> client);

    std::string base_url_;
    std::chrono::seconds timeout_;
    std::mutex mu_;
    std::vector<std::unique_ptr<httplib::Client>> idle_;
};

}  // namespace tqtr
