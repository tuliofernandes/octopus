#include "searxng.hpp"

#include "../../search.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <curl/curl.h>
#include <limits>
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

std::string originKey(const std::string &endpoint) {
    if (!validEndpoint(endpoint))
        return endpoint;
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, endpoint.c_str(), 0) != CURLUE_OK)
        return endpoint;
    char *host_raw = nullptr;
    if (curl_url_get(url.get(), CURLUPART_HOST, &host_raw, 0) != CURLUE_OK)
        return endpoint;
    std::unique_ptr<char, decltype(&curl_free)> host(host_raw, curl_free);
    char *port_raw = nullptr;
    curl_url_get(url.get(), CURLUPART_PORT, &port_raw, CURLU_DEFAULT_PORT);
    std::unique_ptr<char, decltype(&curl_free)> port(port_raw, curl_free);
    std::string key(host.get());
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return key + ":" + (port ? port.get() : "443");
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
    if (http.status != 200) {
        const auto error = http.status == 401   ? SearchFailure::NotConfigured
                           : http.status == 429 ? SearchFailure::RateLimited
                           : http.status >= 500 ? SearchFailure::ProviderUnavailable
                                                : SearchFailure::ProviderRejected;
        auto failure = SearchResponse::failure(error);
        failure.detail = http.status == 403
                             ? "HTTP 403: instance access or JSON configuration rejected"
                             : "HTTP " + std::to_string(http.status);
        failure.http_status = http.status;
        failure.retry_after = http.retry_after;
        return failure;
    }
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

namespace {

std::optional<std::uint64_t> retrySeconds(const std::optional<std::string> &value,
                                          std::chrono::system_clock::time_point wall) {
    if (!value || value->empty() || value->size() > 128)
        return std::nullopt;
    const auto &text = *value;
    if (std::all_of(text.begin(), text.end(),
                    [](unsigned char c) { return c >= '0' && c <= '9'; })) {
        std::uint64_t result = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
        if (parsed.ec == std::errc::result_out_of_range)
            return std::numeric_limits<std::uint64_t>::max();
        return parsed.ec == std::errc{} ? std::optional<std::uint64_t>(result) : std::nullopt;
    }
    for (const unsigned char c : text)
        if (c < 32 || c >= 127)
            return std::nullopt;
    const auto date = curl_getdate(text.c_str(), nullptr);
    if (date == static_cast<std::time_t>(-1))
        return std::nullopt;
    const auto wall_seconds =
        std::chrono::duration_cast<std::chrono::seconds>(wall.time_since_epoch()).count();
    if (wall_seconds < 0 || wall_seconds > 253402300799LL)
        return std::nullopt;
    const long double difference =
        static_cast<long double>(date) - static_cast<long double>(wall_seconds);
    if (difference <= 0)
        return 0;
    if (difference >= static_cast<long double>(std::numeric_limits<std::uint64_t>::max()))
        return std::numeric_limits<std::uint64_t>::max();
    return static_cast<std::uint64_t>(difference);
}

std::chrono::steady_clock::time_point deadline(std::chrono::steady_clock::time_point now,
                                               std::uint64_t seconds) {
    using Clock = std::chrono::steady_clock;
    const auto current = now.time_since_epoch();
    const auto remaining = current < Clock::duration::zero() ? Clock::duration::max()
                                                             : Clock::duration::max() - current;
    const auto available = std::chrono::duration_cast<std::chrono::seconds>(remaining).count();
    if (available < 0 || seconds >= static_cast<std::uint64_t>(available))
        return Clock::time_point::max();
    return now + std::chrono::seconds(seconds);
}

} /* namespace */

std::vector<std::string> resolveSearxngEndpoints(std::vector<std::string> endpoints) {
    if (endpoints.size() > 20)
        return {};
    std::vector<std::string> resolved;
    for (auto &endpoint : endpoints) {
        if (endpoint.empty())
            return {};
        if (std::none_of(resolved.begin(), resolved.end(), [&](const auto &existing) {
                return originKey(existing) == originKey(endpoint);
            }))
            resolved.push_back(std::move(endpoint));
    }
    return resolved;
}

SearxngPool::SearxngPool(HttpTransport &http, std::vector<std::string> endpoints,
                         SteadyClock steady, WallClock wall, std::chrono::seconds fallback)
    : http_(http),
      steady_(steady ? std::move(steady) : SteadyClock(std::chrono::steady_clock::now)),
      wall_(wall ? std::move(wall) : WallClock(std::chrono::system_clock::now)),
      fallback_(std::max(fallback, std::chrono::seconds(1))) {
    for (auto &endpoint : resolveSearxngEndpoints(std::move(endpoints)))
        states_.push_back({std::move(endpoint)});
}

SearchResponse SearxngPool::search(const SearchRequest &request,
                                   const core::CancellationToken *cancel) {
    if (cancel && cancel->isCancellationRequested()) {
        SearchResponse result;
        result.cancelled = true;
        return result;
    }
    if (request.country || (request.time_range && *request.time_range != "day" &&
                            *request.time_range != "month" && *request.time_range != "year")) {
        auto result = SearchResponse::failure(SearchFailure::UnsupportedFilter);
        result.detail = request.country ? "country" : "time_range";
        return result;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = steady_();
    for (std::size_t offset = 0; offset < states_.size(); ++offset) {
        const auto index = (next_ + offset) % states_.size();
        auto &state = states_[index];
        if (state.disabled || now < state.until)
            continue;
        next_ = (index + 1) % states_.size();
        const auto safe_origin = validEndpoint(state.endpoint)
                                     ? "https://" + originKey(state.endpoint)
                                     : std::string("invalid configuration");
        SearxngSearchEngine engine(http_, {state.endpoint});
        auto result = engine.search(request, cancel);
        if (result.cancelled)
            return result;
        if (result.error == SearchFailure::None) {
            result.search_origin = safe_origin;
            result.http_status = 200;
            state.failures = 0;
        } else if (result.error == SearchFailure::ProviderRejected ||
                   result.error == SearchFailure::InvalidResponse ||
                   result.error == SearchFailure::NotConfigured) {
            state.disabled = true;
            state.last_error = result.error;
        } else if (result.error == SearchFailure::RateLimited ||
                   result.error == SearchFailure::ProviderUnavailable ||
                   result.error == SearchFailure::Timeout ||
                   result.error == SearchFailure::NetworkError) {
            state.failures = std::min(state.failures + 1, 7U);
            const auto base = static_cast<std::uint64_t>(fallback_.count());
            const auto shift = std::min(state.failures - 1, 6U);
            const auto local = std::min<std::uint64_t>(3600, base > 3600 ? 3600 : base << shift);
            const auto server = retrySeconds(result.retry_after, wall_()).value_or(0);
            const auto delay = std::max(local, server);
            state.last_error = result.error;
            state.until = std::max(state.until, deadline(steady_(), delay));
            result.detail = (result.detail ? *result.detail + "; " : "") + "origin=" + safe_origin +
                            "; cooldown_seconds=" + std::to_string(delay) +
                            (server > local ? "; source=server" : "; source=local");
        }
        if (result.error != SearchFailure::None) {
            if (!result.detail)
                result.detail = "origin=" + safe_origin;
            else if (result.detail->find("origin=") == std::string::npos)
                *result.detail += "; origin=" + safe_origin;
        }
        return result;
    }
    const State *earliest = nullptr;
    for (const auto &state : states_)
        if (!state.disabled && (!earliest || state.until < earliest->until))
            earliest = &state;
    if (earliest) {
        auto result = SearchResponse::failure(earliest->last_error);
        const auto remaining = now.time_since_epoch() < std::chrono::steady_clock::duration::zero()
                                   ? std::chrono::steady_clock::duration::max()
                                   : earliest->until - now;
        const auto seconds =
            std::chrono::duration_cast<std::chrono::seconds>(remaining).count() +
            (remaining % std::chrono::seconds(1) != std::chrono::steady_clock::duration::zero());
        result.detail = "No eligible search origin; cooldown_seconds=" + std::to_string(seconds) +
                        "; http_attempts=0";
        return result;
    }
    const bool rejected = std::any_of(states_.begin(), states_.end(), [](const auto &state) {
        return state.last_error == SearchFailure::ProviderRejected ||
               state.last_error == SearchFailure::InvalidResponse;
    });
    auto result = SearchResponse::failure(rejected ? SearchFailure::ProviderRejected
                                                   : SearchFailure::NotConfigured);
    result.detail = "No eligible search origin; configuration or access rejected; http_attempts=0";
    return result;
}

} /* namespace octopus::tool::web_search */
