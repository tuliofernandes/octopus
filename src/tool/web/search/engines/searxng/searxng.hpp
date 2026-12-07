#pragma once

#include "../../engine.hpp"
#include "../../http.hpp"

#include <chrono>
#include <functional>
#include <mutex>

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

struct SearxngHostSettings {
    std::vector<std::string> endpoints;
    std::chrono::seconds fallback{60};
};

std::vector<std::string> resolveSearxngEndpoints(std::vector<std::string> endpoints);
SearxngHostSettings resolveSearxngSettings(const char *list, const char *single,
                                           const char *cooldown);

class SearxngPool final : public SearchEngine {
  public:
    using SteadyClock = std::function<std::chrono::steady_clock::time_point()>;
    using WallClock = std::function<std::chrono::system_clock::time_point()>;
    SearxngPool(HttpTransport &http, std::vector<std::string> endpoints, SteadyClock steady = {},
                WallClock wall = {}, std::chrono::seconds fallback = std::chrono::seconds(60));
    SearchResponse search(const SearchRequest &, const core::CancellationToken *) override;

  private:
    struct State {
        std::string endpoint;
        std::chrono::steady_clock::time_point until{};
        unsigned failures = 0;
        bool disabled = false;
        SearchFailure last_error = SearchFailure::None;
    };

    HttpTransport &http_;
    std::vector<State> states_;
    SteadyClock steady_;
    WallClock wall_;
    std::chrono::seconds fallback_;
    std::size_t next_ = 0;
    std::mutex mutex_;
};

} /* namespace octopus::tool::web_search */
