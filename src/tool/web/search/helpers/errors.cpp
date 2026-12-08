#include "errors.hpp"

namespace octopus::tool::web_search {

namespace {

const char *errorCode(SearchFailure error) {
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

DomainError searchError(SearchFailure failure, std::optional<std::string> details = std::nullopt) {
    std::string message;
    switch (failure) {
    case SearchFailure::RateLimited:
        message = "Web search is rate limited or cooling down.";
        break;
    case SearchFailure::ProviderRejected:
        message = "The web search service rejected the request.";
        break;
    case SearchFailure::NotConfigured:
        message = "Web search is not configured or no approved origin is available.";
        break;
    case SearchFailure::Timeout:
        message = "Web search timed out.";
        break;
    case SearchFailure::NetworkError:
        message = "Web search encountered a network error.";
        break;
    case SearchFailure::InvalidResponse:
        message = "Web search returned an invalid response.";
        break;
    case SearchFailure::ResponseTooLarge:
        message = "Web search response is too large.";
        break;
    case SearchFailure::UnsupportedFilter:
        message =
            "Unsupported search filters; change or omit them only if compatible with the request";
        break;
    default:
        message = "Web search is unavailable.";
        break;
    }
    return DomainError::make(errorCode(failure), std::move(message), std::move(details),
                             failure == SearchFailure::UnsupportedFilter
                                 ? FailureCategory::Unspecified
                                 : FailureCategory::Unavailable);
}

std::optional<std::string> searchDiagnostic(const SearchResponse &response) {
    if (response.error == SearchFailure::UnsupportedFilter) {
        std::string fields;
        for (const auto &field : response.unsupported_fields) {
            if (field != "category" && field != "language" && field != "country" &&
                field != "time_range")
                return std::nullopt;
            if (!fields.empty())
                fields += ",";
            fields += field;
        }
        return fields.empty() ? std::nullopt : std::optional<std::string>(std::move(fields));
    }
    std::string summary;
    if (response.http_status >= 100 && response.http_status <= 999)
        summary = "HTTP " + std::to_string(response.http_status);
    if (response.cooldown_seconds) {
        if (!summary.empty())
            summary += " ";
        summary += "(retry after " + std::to_string(*response.cooldown_seconds) + " s)";
    }
    return summary.empty() ? std::nullopt : std::optional<std::string>(std::move(summary));
}

} /* namespace */

std::string describeSearchDiagnostic(const SearchDiagnostic &diagnostic) {
    std::string summary = errorCode(diagnostic.error);
    if (diagnostic.http_status >= 100 && diagnostic.http_status <= 999)
        summary += " HTTP " + std::to_string(diagnostic.http_status);
    if (diagnostic.cooldown_seconds)
        summary += " (retry after " + std::to_string(*diagnostic.cooldown_seconds) + " s)";
    if (diagnostic.error == SearchFailure::UnsupportedFilter) {
        std::string fields;
        for (const auto &field : diagnostic.unsupported_fields) {
            if (field != "category" && field != "language" && field != "country" &&
                field != "time_range")
                continue;
            if (!fields.empty())
                fields += ",";
            fields += field;
            if (fields.size() >= 48)
                break;
        }
        if (!fields.empty())
            summary += " (" + fields + ")";
    }
    return summary;
}

Outcome makeSearchFailure(const SearchResponse &response) {
    auto error = searchError(response.error, response.detail);
    auto summary = searchDiagnostic(response);
    if (response.primary_failure) {
        summary = "primary: " + describeSearchDiagnostic(*response.primary_failure);
        if (response.fallback_failure)
            *summary += "; fallback: " + describeSearchDiagnostic(*response.fallback_failure);
    }
    return Outcome::failure(std::move(error), std::nullopt, std::move(summary));
}

Outcome makeSearchFailure(SearchFailure failure, std::optional<std::string> details) {
    auto response = SearchResponse::failure(failure);
    response.detail = std::move(details);
    return makeSearchFailure(response);
}

Outcome makeInvalidSearchRequest() {
    return Outcome::failure(DomainError::make("invalid_request", "Invalid search arguments"));
}

} /* namespace octopus::tool::web_search */
