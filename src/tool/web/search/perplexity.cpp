#include "perplexity.hpp"

#include "search.hpp"

#include <cstdlib>
#include <set>

namespace octopus::tool::web_search {

PerplexitySearchEngine::PerplexitySearchEngine(HttpTransport &http, Credential credential, Clock clock)
    : http_(http), credential_(credential ? std::move(credential) : [] { const auto *key = std::getenv("PERPLEXITY_API_KEY"); return key ? std::string(key) : std::string{}; }),
      clock_(clock ? std::move(clock) : utcNow) {}

SearchResponse PerplexitySearchEngine::search(const SearchRequest &request,
                                              const core::CancellationToken *cancel) {
    if (cancel && cancel->isCancellationRequested()) {
        auto result = SearchResponse{};
        result.cancelled = true;
        return result;
    }
    const auto key = credential_();
    if (key.empty())
        return SearchResponse::failure(SearchFailure::NotConfigured);
    for (unsigned char c : key)
        if (c <= 32 || c == 127)
            return SearchResponse::failure(SearchFailure::AuthenticationFailed);
    nlohmann::json body = {
        {"query", request.query}, {"max_results", request.max_results}, {"search_type", "web"}};
    if (request.country)
        body["country"] = *request.country;
    if (request.language)
        body["search_language_filter"] = nlohmann::json::array({*request.language});
    if (request.time_range)
        body["search_recency_filter"] = *request.time_range;
    const auto http = [&]() -> HttpResponse {
        try {
            return http_.post({"https://api.perplexity.ai/search", key, body.dump()}, cancel);
        } catch (...) {
            return {0, {}, "network_error", false};
        }
    }();
    if (http.cancelled) {
        auto result = SearchResponse{};
        result.cancelled = true;
        return result;
    }
    if (!http.error.empty()) {
        if (http.error == "timeout")
            return SearchResponse::failure(SearchFailure::Timeout);
        if (http.error == "response_too_large")
            return SearchResponse::failure(SearchFailure::ResponseTooLarge);
        return SearchResponse::failure(SearchFailure::NetworkError);
    }
    if (http.status >= 400 && http.body.size() <= 256 * 1024) {
        const auto error = nlohmann::json::parse(http.body, nullptr, false);
        if (error.is_object() && error.contains("error") && error["error"].is_object() &&
            error["error"].value("type", nlohmann::json{}) == "insufficient_quota")
            return SearchResponse::failure(SearchFailure::QuotaExceeded);
    }
    if (http.status == 401 || http.status == 403)
        return SearchResponse::failure(SearchFailure::AuthenticationFailed);
    if (http.status == 429)
        return SearchResponse::failure(SearchFailure::RateLimited);
    if (http.status >= 500)
        return SearchResponse::failure(SearchFailure::ProviderUnavailable);
    if (http.status != 200)
        return SearchResponse::failure(SearchFailure::ProviderRejected);
    if (http.body.size() > 256 * 1024)
        return SearchResponse::failure(SearchFailure::ResponseTooLarge);
    try {
        const auto payload = nlohmann::json::parse(http.body);
        if (!payload.at("results").is_array())
            return SearchResponse::failure(SearchFailure::InvalidResponse);
        auto result = SearchResponse::success({}, clock_());
        std::set<std::string> urls;
        for (const auto &row : payload.at("results")) {
            Source source;
            source.title = row.at("title").get<std::string>();
            source.url = row.at("url").get<std::string>();
            source.snippets = {row.at("snippet").get<std::string>()};
            if (!validUrl(source.url))
                return SearchResponse::failure(SearchFailure::InvalidResponse);
            for (const auto &field : {"date", "last_updated"}) {
                if (!row.contains(field) || row.at(field).is_null())
                    continue;
                auto date = row.at(field).get<std::string>();
                if (!validDate(date))
                    return SearchResponse::failure(SearchFailure::InvalidResponse);
                (std::string(field) == "date" ? source.published_at : source.updated_at) =
                    std::move(date);
            }
            if (urls.insert(source.url).second)
                result.results.push_back(std::move(source));
        }
        return result;
    } catch (...) {
        return SearchResponse::failure(SearchFailure::InvalidResponse);
    }
}

} /* namespace octopus::tool::web_search */
