#pragma once

#include "octopus/core/cancellation.hpp"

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

inline const char *errorCode(SearchFailure error) {
    switch (error) {
    case SearchFailure::NotConfigured:
        return "not_configured";
    case SearchFailure::UnsupportedFilter:
        return "unsupported_filter";
    case SearchFailure::RateLimited:
        return "rate_limited";
    case SearchFailure::Timeout:
        return "timeout";
    case SearchFailure::NetworkError:
        return "network_error";
    case SearchFailure::ProviderUnavailable:
        return "provider_unavailable";
    case SearchFailure::ProviderRejected:
        return "provider_rejected";
    case SearchFailure::InvalidResponse:
        return "invalid_response";
    case SearchFailure::ResponseTooLarge:
        return "response_too_large";
    case SearchFailure::None:
        return "";
    }
    return "invalid_response";
}

struct SearchResponse {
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
};

} /* namespace octopus::tool::web_search */
