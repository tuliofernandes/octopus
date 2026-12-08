#pragma once

#include "../http.hpp"

#include <cstddef>
#include <memory>
#include <mutex>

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
    std::mutex mutex_;
    std::shared_ptr<void> session_;
};

} /* namespace octopus::tool::web_search */
