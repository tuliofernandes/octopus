#pragma once

#include "../../engine.hpp"
#include "../../http.hpp"

#include <functional>

namespace octopus::tool::web_search {

struct SearxngConfig {
    std::string endpoint;
};

class SearxngSearchEngine final : public SearchEngine {
  public:
    using Clock = std::function<std::string()>;
    SearxngSearchEngine(HttpTransport &http, SearxngConfig config, Clock clock = {});
    SearchResponse search(const SearchRequest &, const core::CancellationToken *) override;

  private:
    HttpTransport &http_;
    SearxngConfig config_;
    Clock clock_;
};

} /* namespace octopus::tool::web_search */
