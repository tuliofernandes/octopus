#include "tavily.hpp"

#include "../../helpers/timestamps.hpp"
#include "../../helpers/validators.hpp"
#include "octopus/infra/web/http_date.hpp"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace octopus::tool::web_search {
namespace {

constexpr const char *kEndpoint = "https://api.tavily.com/search";
constexpr const char *kOrigin = "https://api.tavily.com:443";
constexpr std::size_t kMaxBody = 256 * 1024;

/* Names follow Tavily's country enum, indexed by ISO 3166-1 alpha-2. */
constexpr std::pair<std::string_view, std::string_view> kCountries[] = {
    {"AF", "afghanistan"},
    {"AL", "albania"},
    {"DZ", "algeria"},
    {"AD", "andorra"},
    {"AO", "angola"},
    {"AR", "argentina"},
    {"AM", "armenia"},
    {"AU", "australia"},
    {"AT", "austria"},
    {"AZ", "azerbaijan"},
    {"BS", "bahamas"},
    {"BH", "bahrain"},
    {"BD", "bangladesh"},
    {"BB", "barbados"},
    {"BY", "belarus"},
    {"BE", "belgium"},
    {"BZ", "belize"},
    {"BJ", "benin"},
    {"BT", "bhutan"},
    {"BO", "bolivia"},
    {"BA", "bosnia and herzegovina"},
    {"BW", "botswana"},
    {"BR", "brazil"},
    {"BN", "brunei"},
    {"BG", "bulgaria"},
    {"BF", "burkina faso"},
    {"BI", "burundi"},
    {"KH", "cambodia"},
    {"CM", "cameroon"},
    {"CA", "canada"},
    {"CV", "cape verde"},
    {"CF", "central african republic"},
    {"TD", "chad"},
    {"CL", "chile"},
    {"CN", "china"},
    {"CO", "colombia"},
    {"KM", "comoros"},
    {"CG", "congo"},
    {"CR", "costa rica"},
    {"HR", "croatia"},
    {"CU", "cuba"},
    {"CY", "cyprus"},
    {"CZ", "czech republic"},
    {"DK", "denmark"},
    {"DJ", "djibouti"},
    {"DO", "dominican republic"},
    {"EC", "ecuador"},
    {"EG", "egypt"},
    {"SV", "el salvador"},
    {"GQ", "equatorial guinea"},
    {"ER", "eritrea"},
    {"EE", "estonia"},
    {"ET", "ethiopia"},
    {"FJ", "fiji"},
    {"FI", "finland"},
    {"FR", "france"},
    {"GA", "gabon"},
    {"GM", "gambia"},
    {"GE", "georgia"},
    {"DE", "germany"},
    {"GH", "ghana"},
    {"GR", "greece"},
    {"GT", "guatemala"},
    {"GN", "guinea"},
    {"HT", "haiti"},
    {"HN", "honduras"},
    {"HU", "hungary"},
    {"IS", "iceland"},
    {"IN", "india"},
    {"ID", "indonesia"},
    {"IR", "iran"},
    {"IQ", "iraq"},
    {"IE", "ireland"},
    {"IL", "israel"},
    {"IT", "italy"},
    {"JM", "jamaica"},
    {"JP", "japan"},
    {"JO", "jordan"},
    {"KZ", "kazakhstan"},
    {"KE", "kenya"},
    {"KW", "kuwait"},
    {"KG", "kyrgyzstan"},
    {"LV", "latvia"},
    {"LB", "lebanon"},
    {"LS", "lesotho"},
    {"LR", "liberia"},
    {"LY", "libya"},
    {"LI", "liechtenstein"},
    {"LT", "lithuania"},
    {"LU", "luxembourg"},
    {"MG", "madagascar"},
    {"MW", "malawi"},
    {"MY", "malaysia"},
    {"MV", "maldives"},
    {"ML", "mali"},
    {"MT", "malta"},
    {"MR", "mauritania"},
    {"MU", "mauritius"},
    {"MX", "mexico"},
    {"MD", "moldova"},
    {"MC", "monaco"},
    {"MN", "mongolia"},
    {"ME", "montenegro"},
    {"MA", "morocco"},
    {"MZ", "mozambique"},
    {"MM", "myanmar"},
    {"NA", "namibia"},
    {"NP", "nepal"},
    {"NL", "netherlands"},
    {"NZ", "new zealand"},
    {"NI", "nicaragua"},
    {"NE", "niger"},
    {"NG", "nigeria"},
    {"KP", "north korea"},
    {"MK", "north macedonia"},
    {"NO", "norway"},
    {"OM", "oman"},
    {"PK", "pakistan"},
    {"PA", "panama"},
    {"PG", "papua new guinea"},
    {"PY", "paraguay"},
    {"PE", "peru"},
    {"PH", "philippines"},
    {"PL", "poland"},
    {"PT", "portugal"},
    {"QA", "qatar"},
    {"RO", "romania"},
    {"RU", "russia"},
    {"RW", "rwanda"},
    {"SA", "saudi arabia"},
    {"SN", "senegal"},
    {"RS", "serbia"},
    {"SG", "singapore"},
    {"SK", "slovakia"},
    {"SI", "slovenia"},
    {"SO", "somalia"},
    {"ZA", "south africa"},
    {"KR", "south korea"},
    {"SS", "south sudan"},
    {"ES", "spain"},
    {"LK", "sri lanka"},
    {"SD", "sudan"},
    {"SE", "sweden"},
    {"CH", "switzerland"},
    {"SY", "syria"},
    {"TW", "taiwan"},
    {"TJ", "tajikistan"},
    {"TZ", "tanzania"},
    {"TH", "thailand"},
    {"TG", "togo"},
    {"TT", "trinidad and tobago"},
    {"TN", "tunisia"},
    {"TR", "turkey"},
    {"TM", "turkmenistan"},
    {"UG", "uganda"},
    {"UA", "ukraine"},
    {"AE", "united arab emirates"},
    {"GB", "united kingdom"},
    {"US", "united states"},
    {"UY", "uruguay"},
    {"UZ", "uzbekistan"},
    {"VE", "venezuela"},
    {"VN", "vietnam"},
    {"YE", "yemen"},
    {"ZM", "zambia"},
    {"ZW", "zimbabwe"}};

std::optional<std::string> countryName(const std::string &code) {
    for (const auto &[key, value] : kCountries)
        if (key == code)
            return std::string(value);
    return std::nullopt;
}

SearchResponse parseResponse(const std::string &body, const std::string &time, int maximum) {
    try {
        const auto limit_depth = [](int depth, nlohmann::json::parse_event_t, nlohmann::json &) {
            if (depth > 32)
                throw std::runtime_error("response nesting limit");
            return true;
        };
        const auto data = nlohmann::json::parse(body, limit_depth);
        if (!data.is_object() || !data.contains("results") || !data["results"].is_array())
            return SearchResponse::failure(SearchFailure::InvalidResponse);
        auto result = SearchResponse::success({}, time);
        result.provider = "tavily";
        result.search_origin = kOrigin;
        result.http_status = 200;
        std::set<std::string> seen;
        for (const auto &item : data["results"]) {
            if (!item.is_object() || !item.contains("title") || !item["title"].is_string() ||
                !item.contains("url") || !item["url"].is_string() || !item.contains("content") ||
                !item["content"].is_string())
                return SearchResponse::failure(SearchFailure::InvalidResponse);
            auto title = item["title"].get<std::string>();
            auto url = item["url"].get<std::string>();
            auto content = item["content"].get<std::string>();
            if (title.empty() || !validUrl(url))
                return SearchResponse::failure(SearchFailure::InvalidResponse);
            if (!seen.insert(url).second ||
                result.results.size() >= static_cast<std::size_t>(maximum)) {
                result.truncated = true;
                continue;
            }
            Source source{std::move(title), std::move(url), {}, {}, {}};
            if (!content.empty())
                source.snippets.push_back(std::move(content));
            result.results.push_back(std::move(source));
        }
        return result;
    } catch (const std::exception &) {
        return SearchResponse::failure(SearchFailure::InvalidResponse);
    }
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

TavilyKeyless::TavilyKeyless(HttpTransport &http, Clock clock, SteadyClock steady, WallClock wall)
    : http_(http), clock_(clock ? std::move(clock) : Clock(utcNow)),
      steady_(steady ? std::move(steady) : SteadyClock(std::chrono::steady_clock::now)),
      wall_(wall ? std::move(wall) : WallClock(std::chrono::system_clock::now)) {}

SearchResponse TavilyKeyless::search(const SearchRequest &request,
                                     const core::CancellationToken *cancel) {
    return searchWithDeadline(request, cancel, SearchDeadline::max());
}

SearchResponse TavilyKeyless::searchWithDeadline(const SearchRequest &request,
                                                 const core::CancellationToken *cancel,
                                                 SearchDeadline deadline_at) {
    if (cancel && cancel->isCancellationRequested()) {
        SearchResponse result;
        result.cancelled = true;
        return result;
    }
    std::vector<std::string> unsupported;
    if (request.category != "general" && request.category != "news")
        unsupported.emplace_back("category");
    const auto country = request.country ? countryName(*request.country) : std::nullopt;
    if (request.country && (!country || request.category != "general"))
        unsupported.emplace_back("country");
    if (request.time_range && *request.time_range != "day" && *request.time_range != "week" &&
        *request.time_range != "month" && *request.time_range != "year")
        unsupported.emplace_back("time_range");
    if (!unsupported.empty()) {
        auto result = SearchResponse::failure(SearchFailure::UnsupportedFilter);
        result.unsupported_fields = std::move(unsupported);
        return result;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (cancel && cancel->isCancellationRequested()) {
        SearchResponse result;
        result.cancelled = true;
        return result;
    }
    auto now = steady_();
    if (now >= deadline_at)
        return SearchResponse::failure(SearchFailure::Timeout);
    if (now < until_) {
        auto result = SearchResponse::failure(last_error_);
        const auto remaining = now.time_since_epoch() < std::chrono::steady_clock::duration::zero()
                                   ? std::chrono::steady_clock::duration::max()
                                   : until_ - now;
        result.cooldown_seconds = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(remaining).count() +
            (remaining % std::chrono::seconds(1) != std::chrono::steady_clock::duration::zero()));
        return result;
    }

    nlohmann::json body = {{"query", request.query},       {"max_results", request.max_results},
                           {"topic", request.category},    {"search_depth", "basic"},
                           {"auto_parameters", false},     {"include_answer", false},
                           {"include_raw_content", false}, {"include_images", false}};
    if (request.language) {
        body["language"] = *request.language;
        body["filter_by_language"] = true;
    }
    if (country)
        body["country"] = *country;
    if (request.time_range)
        body["time_range"] = *request.time_range;
    HttpRequest call{
        kEndpoint, {}, {{"Content-Type", "application/json"}, {"X-Tavily-Access-Mode", "keyless"}}};
    call.body = body.dump();
    now = steady_();
    if (cancel && cancel->isCancellationRequested()) {
        SearchResponse result;
        result.cancelled = true;
        return result;
    }
    if (now >= deadline_at)
        return SearchResponse::failure(SearchFailure::Timeout);
    const auto remaining =
        deadline_at == SearchDeadline::max()
            ? std::chrono::milliseconds(20000)
            : std::chrono::duration_cast<std::chrono::milliseconds>(deadline_at - now);
    if (remaining.count() <= 0)
        return SearchResponse::failure(SearchFailure::Timeout);
    call.timeout_ms = std::min<long>(10000, remaining.count());
    HttpResponse http;
    try {
        http = http_.post(call, cancel);
    } catch (...) {
        http.error = HttpFailure::Network;
    }
    if (http.cancelled || (cancel && cancel->isCancellationRequested())) {
        SearchResponse result;
        result.cancelled = true;
        result.http_attempts = 1;
        return result;
    }
    SearchResponse result;
    if (http.error != HttpFailure::None) {
        result = SearchResponse::failure(http.error == HttpFailure::Timeout ? SearchFailure::Timeout
                                         : http.error == HttpFailure::ResponseTooLarge
                                             ? SearchFailure::ResponseTooLarge
                                             : SearchFailure::NetworkError);
    } else if (http.status != 200) {
        result = SearchResponse::failure(
            http.status == 429 || http.status == 432 || http.status == 433
                ? SearchFailure::RateLimited
            : http.status >= 500 || http.status == 434 ? SearchFailure::ProviderUnavailable
                                                       : SearchFailure::ProviderRejected);
    } else if (http.body.size() > kMaxBody) {
        result = SearchResponse::failure(SearchFailure::ResponseTooLarge);
    } else {
        result = parseResponse(http.body, clock_(), request.max_results);
        if (request.time_range && result.error == SearchFailure::None)
            result.recency_basis = RecencyBasis::Upstream;
    }
    result.http_attempts = 1;
    if (result.error == SearchFailure::None)
        return result;
    result.http_status = http.status;
    result.detail = (http.status ? "HTTP " + std::to_string(http.status) + "; " : "") +
                    "origin=" + kOrigin + "; http_attempts=1";
    const auto wait =
        std::max<std::uint64_t>(60, infra::web::retrySeconds(http.retry_after, wall_()));
    result.cooldown_seconds = wait;
    until_ = deadline(steady_(), wait);
    last_error_ = result.error;
    return result;
}

} /* namespace octopus::tool::web_search */
