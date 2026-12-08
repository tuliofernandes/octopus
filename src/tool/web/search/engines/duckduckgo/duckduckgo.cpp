#include "duckduckgo.hpp"

#include "../../search.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <curl/curl.h>
#include <libxml/HTMLparser.h>
#include <libxml/tree.h>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <string_view>
#include <thread>

namespace octopus::tool::web_search {
namespace {

constexpr const char *kEndpoint = "https://lite.duckduckgo.com/lite/";
constexpr const char *kOrigin = "https://lite.duckduckgo.com:443";
using XmlString = std::unique_ptr<xmlChar, decltype(xmlFree)>;
using Document = std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)>;

std::string property(xmlNode *node, const char *name) {
    XmlString value(xmlGetProp(node, reinterpret_cast<const xmlChar *>(name)), xmlFree);
    return value ? reinterpret_cast<const char *>(value.get()) : "";
}

bool hasClass(xmlNode *node, const std::string &name) {
    const auto classes = property(node, "class");
    std::size_t start = 0;
    while (start < classes.size()) {
        while (start < classes.size() && std::isspace(static_cast<unsigned char>(classes[start])))
            ++start;
        const auto end = classes.find_first_of(" \t\r\n\f", start);
        if (classes.substr(start, end - start) == name)
            return true;
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return false;
}

std::string textOf(xmlNode *node) {
    std::string raw;
    std::vector<xmlNode *> pending{node};
    while (!pending.empty()) {
        auto *current = pending.back();
        pending.pop_back();
        if (!current)
            continue;
        if (current->type == XML_ELEMENT_NODE &&
            (xmlStrEqual(current->name, BAD_CAST "script") ||
             xmlStrEqual(current->name, BAD_CAST "style") ||
             xmlHasProp(current, BAD_CAST "hidden") || property(current, "aria-hidden") == "true"))
            continue;
        if (current->type == XML_TEXT_NODE && current->content)
            raw += reinterpret_cast<const char *>(current->content);
        else if (current->type == XML_ELEMENT_NODE && xmlStrEqual(current->name, BAD_CAST "br"))
            raw.push_back(' ');
        for (auto *child = current->last; child; child = child->prev)
            pending.push_back(child);
    }
    std::string result;
    bool space = false;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const auto c = static_cast<unsigned char>(raw[i]);
        if (c <= 32 || c == 127) {
            space = !result.empty();
        } else if (c == 0xc2 && i + 1 < raw.size() &&
                   static_cast<unsigned char>(raw[i + 1]) == 0xa0) {
            ++i;
            space = !result.empty();
        } else {
            if (space)
                result.push_back(' ');
            space = false;
            result.push_back(static_cast<char>(c));
        }
    }
    return result;
}

std::optional<std::string> unescape(const std::string &input) {
    std::string result;
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] != '%') {
            result.push_back(input[i]);
            continue;
        }
        if (i + 2 >= input.size())
            return std::nullopt;
        unsigned value = 0;
        const auto parsed = std::from_chars(input.data() + i + 1, input.data() + i + 3, value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != input.data() + i + 3 || value == 0)
            return std::nullopt;
        result.push_back(static_cast<char>(value));
        i += 2;
    }
    return result;
}

std::string urlEncode(std::string_view input) {
    std::string out;
    out.reserve(input.size() * 3);
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : input) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::optional<std::string> destination(std::string href) {
    constexpr std::string_view prefix = "//duckduckgo.com/l/?";
    constexpr std::string_view secure = "https://duckduckgo.com/l/?";
    std::string_view query;
    if (href.rfind(prefix, 0) == 0)
        query = std::string_view(href).substr(prefix.size());
    else if (href.rfind(secure, 0) == 0)
        query = std::string_view(href).substr(secure.size());
    else if (href.rfind("http://", 0) != 0 && href.rfind("https://", 0) != 0)
        return std::nullopt;
    if (!query.empty()) {
        bool found = false;
        std::string value;
        while (!query.empty()) {
            const auto end = query.find('&');
            const auto item = query.substr(0, end);
            if (item.rfind("uddg=", 0) == 0) {
                if (found)
                    return std::nullopt;
                auto decoded = unescape(std::string(item.substr(5)));
                if (!decoded)
                    return std::nullopt;
                value = std::move(*decoded);
                found = true;
            }
            if (end == std::string_view::npos)
                break;
            query.remove_prefix(end + 1);
        }
        if (!found)
            return std::nullopt;
        href = std::move(value);
    }
    if (!validUrl(href))
        return std::nullopt;
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, href.c_str(), 0) != CURLUE_OK)
        return std::nullopt;
    char *raw_host = nullptr;
    if (curl_url_get(url.get(), CURLUPART_HOST, &raw_host, 0) != CURLUE_OK)
        return std::nullopt;
    std::unique_ptr<char, decltype(&curl_free)> host(raw_host, curl_free);
    std::string hostname(host.get());
    std::transform(hostname.begin(), hostname.end(), hostname.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (hostname == "duckduckgo.com" || hostname == "www.duckduckgo.com" ||
        hostname == "lite.duckduckgo.com")
        return std::nullopt;
    return href;
}

bool advertisement(xmlNode *node) {
    for (auto *p = node; p && p->type == XML_ELEMENT_NODE; p = p->parent) {
        if (hasClass(p, "result--ad") || hasClass(p, "result-ad") || hasClass(p, "ad") ||
            hasClass(p, "badge--ad") || property(p, "data-testid") == "ad")
            return true;
        if (xmlStrEqual(p->name, BAD_CAST "tr")) {
            std::vector<xmlNode *> pending{p->children};
            std::size_t visited = 0;
            while (!pending.empty() && ++visited <= 1024) {
                auto *item = pending.back();
                pending.pop_back();
                for (; item; item = item->next) {
                    if (item->type == XML_ELEMENT_NODE &&
                        (hasClass(item, "badge--ad") || property(item, "data-testid") == "ad"))
                        return true;
                    if (item->children)
                        pending.push_back(item->children);
                }
            }
        }
    }
    return false;
}

SearchResponse parsePage(const std::string &html, const std::string &time, int maximum) {
    if (html.find('\0') != std::string::npos ||
        !xmlCheckUTF8(reinterpret_cast<const xmlChar *>(html.c_str())))
        return SearchResponse::failure(SearchFailure::InvalidResponse);
    Document doc(htmlReadMemory(html.data(), static_cast<int>(html.size()), nullptr, "UTF-8",
                                HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING |
                                    HTML_PARSE_NODEFDTD | HTML_PARSE_COMPACT),
                 xmlFreeDoc);
    if (!doc)
        return SearchResponse::failure(SearchFailure::InvalidResponse);
    auto response = SearchResponse::success({}, time);
    response.provider = "duckduckgo_lite";
    response.search_origin = kOrigin;
    response.http_status = 200;
    std::set<std::string> seen;
    bool empty = false, recognized = false, challenge = false;
    std::size_t visited = 0;
    std::optional<std::size_t> current;
    std::vector<xmlNode *> pending{xmlDocGetRootElement(doc.get())};
    while (!pending.empty()) {
        auto *node = pending.back();
        pending.pop_back();
        if (!node)
            continue;
        if (++visited > 50000)
            return SearchResponse::failure(SearchFailure::InvalidResponse);
        for (auto *child = node->last; child; child = child->prev)
            pending.push_back(child);
        if (node->type == XML_TEXT_NODE && node->content) {
            std::string text(reinterpret_cast<const char *>(node->content));
            std::transform(text.begin(), text.end(), text.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (text.find("unfortunately, bots use duckduckgo") != std::string::npos)
                challenge = true;
        }
        if (node->type != XML_ELEMENT_NODE)
            continue;
        const auto id = property(node, "id");
        const auto action = property(node, "action");
        if (id == "challenge-form" || id.rfind("anomaly-modal", 0) == 0 ||
            hasClass(node, "anomaly-modal") || action.find("anomaly.js") != std::string::npos ||
            hasClass(node, "captcha"))
            challenge = true;
        if (xmlStrEqual(node->name, BAD_CAST "form") && hasClass(node, "next_form"))
            response.truncated = true;
        if (hasClass(node, "no-results__message") &&
            textOf(node).find("No results found") != std::string::npos)
            empty = true;
        if (xmlStrEqual(node->name, BAD_CAST "a") && hasClass(node, "result-link")) {
            recognized = true;
            current.reset();
            if (advertisement(node)) {
                response.truncated = true;
                continue;
            }
            auto url = destination(property(node, "href"));
            auto title = textOf(node);
            if (!url || title.empty()) {
                response.truncated = true;
                continue;
            }
            if (!seen.insert(*url).second) {
                response.truncated = true;
                continue;
            }
            if (response.results.size() >= static_cast<std::size_t>(maximum)) {
                response.truncated = true;
                continue;
            }
            response.results.push_back({std::move(title), std::move(*url), {}, {}, {}});
            current = response.results.size() - 1;
        } else if (current && hasClass(node, "result-snippet") && !advertisement(node)) {
            auto text = textOf(node);
            if (!text.empty())
                response.results[*current].snippets.push_back(std::move(text));
            current.reset();
        }
    }
    if (challenge)
        return SearchResponse::failure(SearchFailure::ProviderRejected);
    if (empty && !recognized)
        return response;
    if (!recognized || response.results.empty())
        return SearchResponse::failure(SearchFailure::InvalidResponse);
    return response;
}

std::uint64_t retrySeconds(const std::optional<std::string> &header,
                           std::chrono::system_clock::time_point wall) {
    if (!header || header->empty() || header->size() > 128)
        return 0;
    if (std::all_of(header->begin(), header->end(),
                    [](unsigned char c) { return c >= '0' && c <= '9'; })) {
        std::uint64_t value = 0;
        const auto parsed = std::from_chars(header->data(), header->data() + header->size(), value);
        if (parsed.ec == std::errc::result_out_of_range)
            return std::numeric_limits<std::uint64_t>::max();
        return parsed.ec == std::errc{} ? value : 0;
    }
    for (unsigned char c : *header)
        if (c < 32 || c >= 127)
            return 0;
    const auto date = curl_getdate(header->c_str(), nullptr);
    const auto now =
        std::chrono::duration_cast<std::chrono::seconds>(wall.time_since_epoch()).count();
    if (date == static_cast<std::time_t>(-1) || now < 0 || now > 253402300799LL)
        return 0;
    const long double difference = static_cast<long double>(date) - static_cast<long double>(now);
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

bool sleepWithCancel(std::chrono::milliseconds duration, const core::CancellationToken *cancel) {
    const auto end = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < end) {
        if (cancel && cancel->isCancellationRequested())
            return false;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            end - std::chrono::steady_clock::now());
        if (remaining <= std::chrono::milliseconds::zero())
            break;
        std::this_thread::sleep_for(std::min(remaining, std::chrono::milliseconds(50)));
    }
    return !(cancel && cancel->isCancellationRequested());
}

} /* namespace */

DuckDuckGoLite::DuckDuckGoLite(HttpTransport &http, Clock clock, SteadyClock steady, WallClock wall,
                               Sleeper sleeper)
    : http_(http), clock_(clock ? std::move(clock) : Clock(utcNow)),
      steady_(steady ? std::move(steady) : SteadyClock(std::chrono::steady_clock::now)),
      wall_(wall ? std::move(wall) : WallClock(std::chrono::system_clock::now)),
      sleeper_(sleeper ? std::move(sleeper) : Sleeper(sleepWithCancel)) {}

SearchResponse DuckDuckGoLite::search(const SearchRequest &request,
                                      const core::CancellationToken *cancel) {
    if (cancel && cancel->isCancellationRequested()) {
        SearchResponse result;
        result.cancelled = true;
        return result;
    }
    std::string unsupported;
    const auto add = [&](const char *field) {
        if (!unsupported.empty())
            unsupported += ",";
        unsupported += field;
    };
    if (request.category != "general")
        add("category");
    if (request.language)
        add("language");
    if (request.country)
        add("country");
    if (request.time_range && *request.time_range != "day" && *request.time_range != "week" &&
        *request.time_range != "month" && *request.time_range != "year")
        add("time_range");
    if (!unsupported.empty()) {
        auto result = SearchResponse::failure(SearchFailure::UnsupportedFilter);
        result.detail = std::move(unsupported);
        return result;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto now = steady_();

    if (suspended_) {
        auto result = SearchResponse::failure(SearchFailure::ProviderRejected);
        result.detail = "Search origin suspended; http_attempts=0";
        return result;
    }
    if (now < until_) {
        auto result = SearchResponse::failure(last_error_);
        const auto remaining = now.time_since_epoch() < std::chrono::steady_clock::duration::zero()
                                   ? std::chrono::steady_clock::duration::max()
                                   : until_ - now;
        const auto seconds =
            std::chrono::duration_cast<std::chrono::seconds>(remaining).count() +
            (remaining % std::chrono::seconds(1) != std::chrono::steady_clock::duration::zero());
        result.detail = "Search origin cooling down; cooldown_seconds=" + std::to_string(seconds) +
                        "; http_attempts=0";
        return result;
    }

    /* Pacing com jitter (2.5s a 4.5s) para evitar rajadas detectadas como bot */
    if (last_request_time_) {
        std::uniform_int_distribution<int> jitter_dist(2500, 4500);
        const auto min_gap = std::chrono::milliseconds(jitter_dist(rng_));
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - *last_request_time_);
        if (elapsed < min_gap) {
            if (!sleeper_(min_gap - elapsed, cancel)) {
                SearchResponse result;
                result.cancelled = true;
                return result;
            }
        }
    }

    /* Headers coerentes com navegação GET de um navegador real (sem Origin) */
    HttpRequest call{
        kEndpoint,
        {{"q", request.query}},
        {{"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like "
                        "Gecko) Chrome/131.0.0.0 Safari/537.36"},
         {"Accept",
          "text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,*/*;q=0.8"},
         {"Accept-Language", "pt-BR,pt;q=0.9,en-US;q=0.8,en;q=0.7"},
         {"Referer", last_referer_},
         {"Upgrade-Insecure-Requests", "1"},
         {"Sec-Fetch-Dest", "document"},
         {"Sec-Fetch-Mode", "navigate"},
         {"Sec-Fetch-Site", "same-origin"},
         {"Sec-Fetch-User", "?1"},
         {"Sec-CH-UA",
          "\"Google Chrome\";v=\"131\", \"Chromium\";v=\"131\", \"Not_A Brand\";v=\"24\""},
         {"Sec-CH-UA-Mobile", "?0"},
         {"Sec-CH-UA-Platform", "\"Windows\""}}};
    if (request.time_range)
        call.query.emplace_back("df", *request.time_range == "day"     ? "d"
                                      : *request.time_range == "week"  ? "w"
                                      : *request.time_range == "month" ? "m"
                                                                       : "y");

    HttpResponse http;
    try {
        http = http_.get(call, cancel);
    } catch (...) {
        http.error = "network_error";
    }
    last_request_time_ = steady_();

    if (http.cancelled || (cancel && cancel->isCancellationRequested())) {
        SearchResponse result;
        result.cancelled = true;
        return result;
    }

    SearchResponse result;
    if (!http.error.empty()) {
        result = SearchResponse::failure(http.error == "timeout" ? SearchFailure::Timeout
                                         : http.error == "response_too_large"
                                             ? SearchFailure::ResponseTooLarge
                                             : SearchFailure::NetworkError);
    } else if (http.status != 200) {
        /* HTTP 202 (Accepted) é o soft-block/challenge do DDG: trata como RateLimited, não suspensão permanente */
        result = SearchResponse::failure((http.status == 429 || http.status == 202)
                                             ? SearchFailure::RateLimited
                                         : http.status >= 500 ? SearchFailure::ProviderUnavailable
                                                              : SearchFailure::ProviderRejected);
    } else if (http.body.size() > 256 * 1024) {
        result = SearchResponse::failure(SearchFailure::ResponseTooLarge);
    } else {
        result = parsePage(http.body, clock_(), request.max_results);
        if (request.time_range && result.error == SearchFailure::None)
            result.recency_basis = RecencyBasis::Upstream;
    }

    if (result.error == SearchFailure::None) {
        failures_ = 0;
        /* Atualiza o Referer para simular navegação contínua na página de resultados */
        last_referer_ = std::string(kEndpoint) + "?q=" + urlEncode(request.query);
        return result;
    }

    /* Se caiu em challenge/202, reseta o Referer para a home do Lite na próxima tentativa */
    last_referer_ = "https://lite.duckduckgo.com/";

    result.http_status = http.status;
    result.detail = (http.status ? "HTTP " + std::to_string(http.status) + "; " : "") +
                    "origin=" + kOrigin + "; http_attempts=1";
    if (result.error == SearchFailure::ProviderRejected ||
        result.error == SearchFailure::InvalidResponse ||
        result.error == SearchFailure::ResponseTooLarge)
        suspended_ = true;
    else if (result.error == SearchFailure::RateLimited ||
             result.error == SearchFailure::ProviderUnavailable ||
             result.error == SearchFailure::NetworkError ||
             result.error == SearchFailure::Timeout) {
        failures_ = std::min(failures_ + 1, 7U);
        const auto local = std::min<std::uint64_t>(3600, std::uint64_t{60} << (failures_ - 1));
        const auto server = retrySeconds(http.retry_after, wall_());
        const auto wait = std::max(local, server);
        until_ = std::max(until_, deadline(steady_(), wait));
        last_error_ = result.error;
        *result.detail += "; cooldown_seconds=" + std::to_string(wait) +
                          (server > local ? "; source=server" : "; source=local");
    }
    return result;
}

} /* namespace octopus::tool::web_search */
