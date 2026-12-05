#pragma once

#include "engine.hpp"
#include "http.hpp"

#include <functional>

namespace octopus::tool::web_search {

class PerplexitySearchEngine final : public SearchEngine {
  public:
    using Credential = std::function<std::string()>;
    using Clock = std::function<std::string()>;
    explicit PerplexitySearchEngine(HttpTransport &http, Credential credential = {},
                                    Clock clock = {});
    SearchResponse search(const SearchRequest &, const core::CancellationToken *) override;

  private:
    HttpTransport &http_;
    Credential credential_;
    Clock clock_;
};

} /* namespace octopus::tool::web_search */
