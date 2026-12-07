#pragma once

#include "../../engine.hpp"
#include "../../http.hpp"

#include <chrono>
#include <functional>
#include <mutex>

namespace octopus::tool::web_search {

class DuckDuckGoLite final : public SearchEngine {
  public:
    using Clock = std::function<std::string()>;
    using SteadyClock = std::function<std::chrono::steady_clock::time_point()>;
    using WallClock = std::function<std::chrono::system_clock::time_point()>;

    explicit DuckDuckGoLite(HttpTransport &http, Clock clock = {}, SteadyClock steady = {},
                            WallClock wall = {});
    SearchResponse search(const SearchRequest &, const core::CancellationToken *) override;

  private:
    HttpTransport &http_;
    Clock clock_;
    SteadyClock steady_;
    WallClock wall_;
    std::chrono::steady_clock::time_point until_{};
    SearchFailure last_error_ = SearchFailure::None;
    unsigned failures_ = 0;
    bool suspended_ = false;
    std::mutex mutex_;
};

} /* namespace octopus::tool::web_search */
