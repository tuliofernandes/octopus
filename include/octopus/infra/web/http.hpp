#pragma once

#include "octopus/core/cancellation.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace octopus::infra::web {

enum class HttpFailure { None, Network, Timeout, ResponseTooLarge };

struct HttpRequest {
    std::string url;
    std::vector<std::pair<std::string, std::string>> query, headers;
    std::string body = {};
    std::optional<long> timeout_ms = std::nullopt;
};

struct HttpResponse {
    long status = 0;
    std::string body;
    HttpFailure error = HttpFailure::None;
    bool cancelled = false;
    std::optional<std::string> retry_after = std::nullopt;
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
    virtual HttpResponse get(const HttpRequest &, const core::CancellationToken *) = 0;

    virtual HttpResponse post(const HttpRequest &, const core::CancellationToken *) {
        return {0, {}, HttpFailure::Network, false};
    }

    virtual void resetSession() = 0;
};

std::unique_ptr<HttpTransport> makeHttpTransport(HttpOptions options = {});

} /* namespace octopus::infra::web */
