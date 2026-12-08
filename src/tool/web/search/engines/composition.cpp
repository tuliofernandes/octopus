#include "../composition.hpp"

#include "../helpers/validators.hpp"
#include "duckduckgo/duckduckgo.hpp"
#include "tavily/tavily.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace octopus::tool::web_search {
namespace {

SearchDiagnostic diagnostic(const SearchResponse &response) {
    return {response.error, response.http_status, response.cooldown_seconds,
            response.unsupported_fields};
}

bool validResponse(const SearchResponse &response) {
    return validateResponseMetadata(response).empty() &&
           std::all_of(response.results.begin(), response.results.end(), validSourceMetadata);
}

} /* namespace */

CompositeSearch::CompositeSearch(std::unique_ptr<SearchEngine> primary,
                                 std::unique_ptr<SearchEngine> fallback, Clock clock)
    : primary_(std::move(primary)), fallback_(std::move(fallback)),
      clock_(clock ? std::move(clock) : Clock(std::chrono::steady_clock::now)) {}

SearchResponse CompositeSearch::search(const SearchRequest &request,
                                       const core::CancellationToken *cancel) {
    return searchWithDeadline(request, cancel, SearchDeadline::max());
}

SearchResponse CompositeSearch::searchWithDeadline(const SearchRequest &request,
                                                   const core::CancellationToken *cancel,
                                                   SearchDeadline external_deadline) {
    const auto now = clock_();
    const auto total = std::chrono::seconds(25);
    const auto local_deadline =
        now > SearchDeadline::max() - total ? SearchDeadline::max() : now + total;
    const auto deadline = std::min(local_deadline, external_deadline);
    if (cancel && cancel->isCancellationRequested()) {
        SearchResponse result;
        result.cancelled = true;
        return result;
    }
    if (now >= deadline)
        return SearchResponse::failure(SearchFailure::Timeout);
    auto primary = primary_->searchWithDeadline(request, cancel, deadline);
    if (primary.cancelled || (cancel && cancel->isCancellationRequested())) {
        primary.cancelled = true;
        return primary;
    }
    if (primary.error == SearchFailure::None) {
        if (validResponse(primary))
            return primary;
        primary.error = SearchFailure::InvalidResponse;
    }
    if (primary.error == SearchFailure::UnsupportedFilter)
        return primary;

    const auto first_diagnostic = diagnostic(primary);
    if (clock_() >= deadline) {
        primary.primary_failure = first_diagnostic;
        primary.fallback_failure = SearchDiagnostic{SearchFailure::Timeout, 0, std::nullopt, {}};
        return primary;
    }
    auto fallback = fallback_->searchWithDeadline(request, cancel, deadline);
    fallback.http_attempts += primary.http_attempts;
    if (fallback.cancelled || (cancel && cancel->isCancellationRequested())) {
        fallback.cancelled = true;
        return fallback;
    }
    if (fallback.error == SearchFailure::None && !validResponse(fallback))
        fallback.error = SearchFailure::InvalidResponse;
    if (fallback.error == SearchFailure::None) {
        fallback.primary_failure = first_diagnostic;
        return fallback;
    }
    primary.http_attempts = fallback.http_attempts;
    primary.primary_failure = first_diagnostic;
    primary.fallback_failure = diagnostic(fallback);
    return primary;
}

SearchDependencies composeSearch() {
    auto primary_transport = infra::web::makeHttpTransport();
    auto fallback_transport = infra::web::makeHttpTransport();
    auto primary = std::make_unique<TavilyKeyless>(*primary_transport);
    auto fallback = std::make_unique<DuckDuckGoLite>(*fallback_transport);
    auto engine = std::make_unique<CompositeSearch>(std::move(primary), std::move(fallback));
    return {std::move(primary_transport), std::move(fallback_transport), std::move(engine)};
}

} /* namespace octopus::tool::web_search */
