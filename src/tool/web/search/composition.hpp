#pragma once

#include "engine.hpp"
#include "http.hpp"

#include <functional>
#include <memory>

namespace octopus::tool::web_search {

/**
 * Declaration order releases the engine before its borrowed transport.
 * Move assignment is disabled so replacing an owner cannot invalidate that borrow.
 */
struct SearchDependencies {
    SearchDependencies(std::unique_ptr<HttpTransport> http, std::unique_ptr<SearchEngine> search)
        : transport(std::move(http)), engine(std::move(search)) {}

    SearchDependencies(std::unique_ptr<HttpTransport> http, std::unique_ptr<HttpTransport> backup,
                       std::unique_ptr<SearchEngine> search)
        : transport(std::move(http)), fallback_transport(std::move(backup)),
          engine(std::move(search)) {}

    SearchDependencies(SearchDependencies &&) noexcept = default;
    SearchDependencies &operator=(SearchDependencies &&) = delete;
    SearchDependencies(const SearchDependencies &) = delete;
    SearchDependencies &operator=(const SearchDependencies &) = delete;

    std::unique_ptr<HttpTransport> transport;
    std::unique_ptr<HttpTransport> fallback_transport;
    std::unique_ptr<SearchEngine> engine;
};

class CompositeSearch final : public SearchEngine {
  public:
    using Clock = std::function<SearchDeadline()>;
    CompositeSearch(std::unique_ptr<SearchEngine> primary, std::unique_ptr<SearchEngine> fallback,
                    Clock clock = {});
    SearchResponse search(const SearchRequest &, const core::CancellationToken *) override;
    SearchResponse searchWithDeadline(const SearchRequest &, const core::CancellationToken *,
                                      SearchDeadline) override;

  private:
    std::unique_ptr<SearchEngine> primary_, fallback_;
    Clock clock_;
};

SearchDependencies composeSearch();

} /* namespace octopus::tool::web_search */
