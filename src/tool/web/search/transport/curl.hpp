#pragma once

#include "../http.hpp"

#include <cstddef>

namespace octopus::tool::web_search {

struct HttpOptions {
    std::string ca_file;
    long connect_timeout_ms = 5000;
    long timeout_ms = 20000;
    std::size_t max_body_bytes = 256 * 1024;
};

class CurlHttpTransport final : public HttpTransport {
  public:
    explicit CurlHttpTransport(HttpOptions options = {}) : options_(std::move(options)) {}

    HttpResponse get(const HttpRequest &, const core::CancellationToken *) override;

  private:
    HttpOptions options_;
};

} /* namespace octopus::tool::web_search */
