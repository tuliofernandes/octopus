#pragma once

#include "../../engine.hpp"
#include "../../http.hpp"

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <random>

namespace octopus::tool::web_search {

class DuckDuckGoLite final : public SearchEngine {
  public:
    using Clock = std::function<std::string()>;
    using SteadyClock = std::function<std::chrono::steady_clock::time_point()>;
    using Sleeper = std::function<bool(std::chrono::milliseconds, const core::CancellationToken *)>;
    using WallClock = std::function<std::chrono::system_clock::time_point()>;

    explicit DuckDuckGoLite(HttpTransport &http, Clock clock = {}, SteadyClock steady = {},
                            WallClock wall = {}, Sleeper sleeper = {});
    SearchResponse search(const SearchRequest &, const core::CancellationToken *) override;
    SearchResponse searchWithDeadline(const SearchRequest &, const core::CancellationToken *,
                                      SearchDeadline) override;

  private:
    HttpTransport &http_;
    Clock clock_;
    SteadyClock steady_;
    WallClock wall_;
    std::chrono::steady_clock::time_point until_{};
    SearchFailure last_error_ = SearchFailure::None;
    unsigned failures_ = 0;
    bool suspended_ = false;
    Sleeper sleeper_;
    std::optional<std::chrono::steady_clock::time_point> last_request_time_;
    std::mt19937 rng_{std::random_device{}()};
    std::mutex mutex_;
};

} /* namespace octopus::tool::web_search */
