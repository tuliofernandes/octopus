#pragma once

#include "octopus/core/cancellation.hpp"

#include <string>
#include <utility>
#include <vector>

namespace octopus::tool::web_search {

struct HttpRequest {
    std::string url;
    std::vector<std::pair<std::string, std::string>> query, headers;
};

struct HttpResponse {
    long status = 0;
    std::string body, error;
    bool cancelled = false;
};

class HttpTransport {
  public:
    virtual ~HttpTransport() = default;
    virtual HttpResponse get(const HttpRequest &, const core::CancellationToken *) = 0;
};

} /* namespace octopus::tool::web_search */
