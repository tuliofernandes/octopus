#pragma once

#include "octopus/core/cancellation.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace octopus::tool::web_search {

struct SearchRequest {
    std::string query;
    int max_results = 5;
    std::string category = "general";
    std::optional<std::string> language, country, time_range;
};

struct Source {
    std::string title, url;
    std::vector<std::string> snippets;
    std::optional<std::string> published_at, updated_at;
};
enum class RecencyBasis { None, Publication, Upstream };

enum class SearchFailure {
    None,
    NotConfigured,
    UnsupportedFilter,
    RateLimited,
    Timeout,
    NetworkError,
    ProviderUnavailable,
    ProviderRejected,
    InvalidResponse,
    ResponseTooLarge
};

struct SearchDiagnostic {
    SearchFailure error = SearchFailure::None;
    long http_status = 0;
    std::optional<std::uint64_t> cooldown_seconds;
    std::vector<std::string> unsupported_fields;
};

using SearchDeadline = std::chrono::steady_clock::time_point;

struct SearchResponse {
    unsigned http_attempts = 0;
    std::optional<SearchDiagnostic> primary_failure;
    std::optional<SearchDiagnostic> fallback_failure;
    std::vector<Source> results;
    std::string retrieved_at;
    SearchFailure error = SearchFailure::None;
    bool cancelled = false;
    bool truncated = false;
    std::string provider;
    RecencyBasis recency_basis = RecencyBasis::None;
    bool partial = false;
    std::optional<std::string> detail;
    std::optional<std::string> search_origin;
    long http_status = 0;
    std::optional<std::uint64_t> cooldown_seconds;
    std::vector<std::string> unsupported_fields{};
    std::optional<std::string> retry_after;

    static SearchResponse success(std::vector<Source> sources, std::string time) {
        SearchResponse response;
        response.results = std::move(sources);
        response.retrieved_at = std::move(time);
        return response;
    }

    static SearchResponse failure(SearchFailure code) {
        SearchResponse response;
        response.error = code;
        return response;
    }
};

class SearchEngine {
  public:
    virtual ~SearchEngine() = default;
    virtual SearchResponse search(const SearchRequest &, const core::CancellationToken *) = 0;

    virtual SearchResponse searchWithDeadline(const SearchRequest &request,
                                              const core::CancellationToken *cancel,
                                              SearchDeadline) {
        return search(request, cancel);
    }
};

} /* namespace octopus::tool::web_search */
