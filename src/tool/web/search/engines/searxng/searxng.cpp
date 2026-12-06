#include "searxng.hpp"

#include "../../search.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <curl/curl.h>
#include <memory>
#include <set>
#include <string_view>

namespace octopus::tool::web_search {

namespace {

bool validEndpoint(const std::string &endpoint) {
    for (unsigned char c : endpoint)
        if (c <= 32 || c == 127)
            return false;
    if (endpoint.find_first_of("?#") != std::string::npos)
        return false;
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, endpoint.c_str(), 0) != CURLUE_OK)
        return false;
    const auto part = [&](CURLUPart component) -> std::optional<std::string> {
        char *raw = nullptr;
        const auto status = curl_url_get(url.get(), component, &raw, 0);
        std::unique_ptr<char, decltype(&curl_free)> value(raw, curl_free);
        if (status != CURLUE_OK)
            return std::nullopt;
        return std::string(value.get());
    };
    const auto path = part(CURLUPART_PATH);
    const auto host = part(CURLUPART_HOST);
    return part(CURLUPART_SCHEME) == "https" && host && !host->empty() && path &&
           path->size() >= 7 && path->compare(path->size() - 7, 7, "/search") == 0 &&
           !part(CURLUPART_USER) && !part(CURLUPART_PASSWORD);
}

void appendCodepoint(std::string &out, unsigned cp) {
    if (cp < 32 || (cp >= 127 && cp <= 159)) {
        out += ' ';
        return;
    }
    if (cp < 0x80)
        out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xc0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 63));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xe0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 63));
        out += static_cast<char>(0x80 | (cp & 63));
    } else {
        out += static_cast<char>(0xf0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 63));
        out += static_cast<char>(0x80 | ((cp >> 6) & 63));
        out += static_cast<char>(0x80 | (cp & 63));
    }
}

std::string plainText(const std::string &text) {
    std::string decoded;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '&') {
            decoded += text[i];
            continue;
        }
        auto end = i + 1;
        const auto limit = std::min(text.size(), i + 17);
        while (end < limit && text[end] != ';')
            ++end;
        if (end == limit) {
            decoded += text[i];
            continue;
        }
        const auto entity = std::string_view(text).substr(i + 1, end - i - 1);
        unsigned cp = 0;
        if (entity == "amp")
            cp = '&';
        else if (entity == "quot")
            cp = '"';
        else if (entity == "apos" || entity == "#39")
            cp = '\'';
        else if (entity == "lt")
            cp = '<';
        else if (entity == "gt")
            cp = '>';
        else if (entity == "nbsp")
            cp = ' ';
        else if (!entity.empty() && entity[0] == '#') {
            const bool hex = entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X');
            const auto digits = entity.substr(hex ? 2 : 1);
            const auto parsed =
                std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
            if (digits.empty() || parsed.ec != std::errc{} ||
                parsed.ptr != digits.data() + digits.size() || cp > 0x10ffff ||
                (cp >= 0xd800 && cp <= 0xdfff)) {
                decoded += text[i];
                continue;
            }
        } else {
            decoded += text[i];
            continue;
        }
        appendCodepoint(decoded, cp);
        i = end;
    }
    /**
     * SearXNG excerpts may contain highlighting tags. Strip only tag-shaped
     * markup; this is text normalization and never fetches or executes content.
     */
    std::string plain;
    for (std::size_t i = 0; i < decoded.size(); ++i) {
        if (decoded[i] == '<') {
            auto start = i + 1;
            if (start < decoded.size() && decoded[start] == '/')
                ++start;
            if (start < decoded.size() &&
                std::isalpha(static_cast<unsigned char>(decoded[start]))) {
                auto end = start;
                while (end < decoded.size() && decoded[end] != '>' && decoded[end] != '<')
                    ++end;
                if (end < decoded.size() && decoded[end] == '>') {
                    i = end;
                    continue;
                }
            }
        }
        plain += decoded[i];
    }
    return plain;
}

} /* namespace */

SearxngSearchEngine::SearxngSearchEngine(HttpTransport &http, SearxngConfig config, Clock clock)
    : http_(http), config_(std::move(config)), clock_(clock ? std::move(clock) : utcNow) {}

SearchResponse SearxngSearchEngine::search(const SearchRequest &request,
                                           const core::CancellationToken *cancel) {
    if (cancel && cancel->isCancellationRequested()) {
        SearchResponse result;
        result.cancelled = true;
        return result;
    }
    if (!validEndpoint(config_.endpoint))
        return SearchResponse::failure(SearchFailure::NotConfigured);
    if (request.country || (request.time_range && *request.time_range != "day" &&
                            *request.time_range != "month" && *request.time_range != "year")) {
        auto failure = SearchResponse::failure(SearchFailure::UnsupportedFilter);
        failure.detail = request.country ? "country" : "time_range";
        return failure;
    }
    HttpRequest http_request{config_.endpoint,
                             {{"q", request.query},
                              {"format", "json"},
                              {"categories", request.category},
                              {"language", request.language.value_or("all")},
                              {"pageno", "1"}},
                             {{"Accept", "application/json, text/html;q=0.9"},
                              {"Accept-Language", request.language.value_or("en")},
                              {"User-Agent", "Octopus/1.0"}}};
    if (request.time_range)
        http_request.query.emplace_back("time_range", *request.time_range);
    const auto http = [&]() -> HttpResponse {
        try {
            return http_.get(http_request, cancel);
        } catch (...) {
            return {0, {}, "network_error", false};
        }
    }();
    if (http.cancelled || (cancel && cancel->isCancellationRequested())) {
        SearchResponse result;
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
    if (http.status == 403) {
        auto failure = SearchResponse::failure(SearchFailure::ProviderRejected);
        failure.detail = "HTTP 403: instance access or JSON configuration rejected";
        return failure;
    }
    if (http.status == 401)
        return SearchResponse::failure(SearchFailure::NotConfigured);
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
        if (!payload.at("results").is_array() || (payload.contains("unresponsive_engines") &&
                                                  !payload.at("unresponsive_engines").is_array()))
            return SearchResponse::failure(SearchFailure::InvalidResponse);
        if (payload.contains("unresponsive_engines")) {
            for (const auto &failure : payload.at("unresponsive_engines"))
                if (!failure.is_array() || failure.size() != 2 || !failure[0].is_string() ||
                    !failure[1].is_string())
                    return SearchResponse::failure(SearchFailure::InvalidResponse);
        }
        const bool partial =
            payload.contains("unresponsive_engines") && !payload.at("unresponsive_engines").empty();
        if (payload.at("results").empty() && partial)
            return SearchResponse::failure(SearchFailure::ProviderUnavailable);
        auto result = SearchResponse::success({}, clock_());
        result.provider = "searxng";
        result.recency_basis = request.time_range ? RecencyBasis::Upstream : RecencyBasis::None;
        result.partial = partial;
        std::set<std::string> urls;
        for (const auto &row : payload.at("results")) {
            Source source;
            source.title = plainText(row.at("title").get<std::string>());
            source.url = row.at("url").get<std::string>();
            if (!validUrl(source.url) ||
                source.title.find_first_not_of(" \r\n\t") == std::string::npos)
                return SearchResponse::failure(SearchFailure::InvalidResponse);
            if (row.contains("content") && !row.at("content").is_null()) {
                const auto content = plainText(row.at("content").get<std::string>());
                if (!content.empty())
                    source.snippets.push_back(content);
            }
            if (row.contains("publishedDate") && row.at("publishedDate").is_string()) {
                const auto date = row.at("publishedDate").get<std::string>();
                if (validDate(date))
                    source.published_at = date;
            }
            if (!urls.insert(source.url).second)
                continue;
            if (result.results.size() >= static_cast<std::size_t>(request.max_results)) {
                result.truncated = true;
                continue;
            }
            result.results.push_back(std::move(source));
        }
        return result;
    } catch (...) {
        return SearchResponse::failure(SearchFailure::InvalidResponse);
    }
}

} /* namespace octopus::tool::web_search */
