#pragma once

#include "octopus/core/cancellation.hpp"

#include <cstddef>
#include <string>
#include <utility>

namespace octopus::tool::web_search {

struct HttpRequest {
    std::string url, bearer, body;
};

struct HttpResponse {
    long status = 0;
    std::string body, error;
    bool cancelled = false;
};

struct HttpOptions {
    std::string ca_file;
    long connect_timeout_ms = 5000;
    long timeout_ms = 20000;
    std::size_t max_body_bytes = 256 * 1024;
};

class HttpTransport {
  public:
    virtual ~HttpTransport() = default;
    virtual HttpResponse post(const HttpRequest &, const core::CancellationToken *) = 0;
};

class CurlHttpTransport final : public HttpTransport {
  public:
    explicit CurlHttpTransport(HttpOptions options = {}) : options_(std::move(options)) {}

    HttpResponse post(const HttpRequest &, const core::CancellationToken *) override;

  private:
    HttpOptions options_;
};

} /* namespace octopus::tool::web_search */
