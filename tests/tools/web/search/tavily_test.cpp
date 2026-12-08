#include "../../../../src/tool/web/search/engines/tavily/tavily.hpp"
#include "../../../../src/tool/web/search/helpers/normalizers.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

using namespace octopus::tool::web_search;

namespace {

struct TavilyHttp : HttpTransport {
    int calls = 0;
    HttpRequest request;
    HttpResponse response{200, R"({"results":[]})", {}, false};

    void resetSession() override {}

    HttpResponse get(const HttpRequest &, const octopus::core::CancellationToken *) override {
        FAIL("Tavily must use POST");
        return {};
    }

    HttpResponse post(const HttpRequest &value, const octopus::core::CancellationToken *) override {
        ++calls;
        request = value;
        return response;
    }
};

const auto fixed_clock = [] { return "2026-12-08T12:00:00Z"; };

} /* namespace */

TEST_CASE("Tavily keyless maps search results and supported filters", "[web.search.tavily]") {
    TavilyHttp http;
    http.response.body =
        R"({"results":[{"title":"A & B","url":"https://example.org/a","content":"Helpful text","published_date":"yesterday"}]})";
    TavilyKeyless engine(http, fixed_clock);
    auto result = engine.search(normalizeRequest({{"query", "ciência"},
                                                  {"max_results", 3},
                                                  {"language", "pt"},
                                                  {"country", "BR"},
                                                  {"time_range", "week"}}),
                                nullptr);
    REQUIRE(result.error == SearchFailure::None);
    REQUIRE(result.results.size() == 1);
    CHECK(result.results[0].title == "A & B");
    CHECK(result.results[0].url == "https://example.org/a");
    CHECK(result.results[0].snippets == std::vector<std::string>{"Helpful text"});
    CHECK_FALSE(result.results[0].published_at);
    CHECK(result.provider == "tavily");
    CHECK(result.search_origin == "https://api.tavily.com:443");
    CHECK(result.recency_basis == RecencyBasis::Upstream);
    CHECK(result.retrieved_at == fixed_clock());
    REQUIRE(http.calls == 1);
    CHECK(http.request.url == "https://api.tavily.com/search");
    CHECK(http.request.query.empty());
    CHECK(http.request.headers ==
          std::vector<std::pair<std::string, std::string>>{{"Content-Type", "application/json"},
                                                           {"X-Tavily-Access-Mode", "keyless"}});
    const auto body = nlohmann::json::parse(http.request.body);
    CHECK(body.at("query") == "ciência");
    CHECK(body.at("max_results") == 3);
    CHECK(body.at("topic") == "general");
    CHECK(body.at("language") == "pt");
    CHECK(body.at("filter_by_language") == true);
    CHECK(body.at("country") == "brazil");
    CHECK(body.at("time_range") == "week");
    CHECK(body.at("search_depth") == "basic");
    CHECK(body.at("auto_parameters") == false);
    CHECK_FALSE(body.contains("api_key"));
}

TEST_CASE("Tavily rejects incompatible filters before HTTP", "[web.search.tavily]") {
    TavilyHttp http;
    TavilyKeyless engine(http, fixed_clock);
    for (const auto &args :
         std::vector<nlohmann::json>{{{"query", "x"}, {"time_range", "hour"}},
                                     {{"query", "x"}, {"country", "AQ"}},
                                     {{"query", "x"}, {"category", "news"}, {"country", "BR"}}}) {
        CHECK(engine.search(normalizeRequest(args), nullptr).error ==
              SearchFailure::UnsupportedFilter);
        CHECK(http.calls == 0);
    }
    const auto result =
        engine.search(normalizeRequest({{"query", "x"}, {"category", "news"}}), nullptr);
    CHECK(result.error == SearchFailure::None);
    CHECK(nlohmann::json::parse(http.request.body).at("topic") == "news");
}

TEST_CASE("Tavily distinguishes empty and malformed or unsafe responses", "[web.search.tavily]") {
    for (const auto &[body, expected] : std::vector<std::pair<std::string, SearchFailure>>{
             {R"({"results":[]})", SearchFailure::None},
             {R"({})", SearchFailure::InvalidResponse},
             {"invalid", SearchFailure::InvalidResponse},
             {R"json({"results":[{"title":"x","url":"javascript:alert(1)","content":"x"}]})json",
              SearchFailure::InvalidResponse},
             {R"({"results":[{"title":1,"url":"https://example.org","content":"x"}]})",
              SearchFailure::InvalidResponse}}) {
        TavilyHttp http;
        http.response.body = body;
        TavilyKeyless engine(http, fixed_clock);
        CHECK(engine.search(normalizeRequest({{"query", "x"}}), nullptr).error == expected);
    }
}

TEST_CASE("Tavily maps provider failures and cancellation", "[web.search.tavily]") {
    for (const auto &[status, expected] :
         std::vector<std::pair<long, SearchFailure>>{{401, SearchFailure::ProviderRejected},
                                                     {403, SearchFailure::ProviderRejected},
                                                     {429, SearchFailure::RateLimited},
                                                     {432, SearchFailure::RateLimited},
                                                     {434, SearchFailure::ProviderUnavailable},
                                                     {500, SearchFailure::ProviderUnavailable}}) {
        TavilyHttp http;
        http.response = {status, "upstream text is untrusted", {}, false};
        TavilyKeyless engine(http, fixed_clock);
        auto result = engine.search(normalizeRequest({{"query", "x"}}), nullptr);
        CHECK(result.error == expected);
        CHECK(result.http_status == status);
        CHECK((!result.detail || result.detail->find("upstream text") == std::string::npos));
    }
    for (const auto &[failure, expected] : std::vector<std::pair<HttpFailure, SearchFailure>>{
             {HttpFailure::Timeout, SearchFailure::Timeout},
             {HttpFailure::Network, SearchFailure::NetworkError},
             {HttpFailure::ResponseTooLarge, SearchFailure::ResponseTooLarge}}) {
        TavilyHttp http;
        http.response = {0, {}, failure, false};
        TavilyKeyless engine(http, fixed_clock);
        CHECK(engine.search(normalizeRequest({{"query", "x"}}), nullptr).error == expected);
    }
    TavilyHttp http;
    http.response.cancelled = true;
    TavilyKeyless engine(http, fixed_clock);
    CHECK(engine.search(normalizeRequest({{"query", "x"}}), nullptr).cancelled);
}

TEST_CASE("Tavily cooldown respects Retry-After without another request", "[web.search.tavily]") {
    TavilyHttp http;
    http.response = {429, {}, {}, false, "120"};
    const auto start = std::chrono::steady_clock::time_point{};
    auto now = start;
    TavilyKeyless engine(http, fixed_clock, [&] { return now; });
    auto result = engine.search(normalizeRequest({{"query", "x"}}), nullptr);
    CHECK(result.error == SearchFailure::RateLimited);
    CHECK(result.cooldown_seconds == 120);
    now += std::chrono::seconds(30);
    result = engine.search(normalizeRequest({{"query", "x"}}), nullptr);
    CHECK(result.error == SearchFailure::RateLimited);
    CHECK(result.cooldown_seconds == 90);
    CHECK(http.calls == 1);
    now += std::chrono::seconds(91);
    http.response = {200, R"({"results":[]})", {}, false};
    CHECK(engine.search(normalizeRequest({{"query", "x"}}), nullptr).error == SearchFailure::None);
    CHECK(http.calls == 2);
}

TEST_CASE("Tavily bounds and deduplicates results and rejects oversized bodies",
          "[web.search.tavily]") {
    TavilyHttp http;
    http.response.body =
        R"({"results":[{"title":"A","url":"https://a.example/","content":"one"},{"title":"Duplicate","url":"https://a.example/","content":"duplicate"},{"title":"B","url":"https://b.example/","content":"two"}]})";
    TavilyKeyless engine(http, fixed_clock);
    auto result = engine.search(normalizeRequest({{"query", "x"}, {"max_results", 1}}), nullptr);
    REQUIRE(result.error == SearchFailure::None);
    REQUIRE(result.results.size() == 1);
    CHECK(result.results[0].title == "A");
    CHECK(result.truncated);
    TavilyHttp oversized;
    oversized.response.body = std::string(256 * 1024 + 1, 'x');
    TavilyKeyless other(oversized, fixed_clock);
    CHECK(other.search(normalizeRequest({{"query", "x"}}), nullptr).error ==
          SearchFailure::ResponseTooLarge);
    TavilyHttp nested;
    nested.response.body = std::string(40, '[') + "0" + std::string(40, ']');
    TavilyKeyless third(nested, fixed_clock);
    CHECK(third.search(normalizeRequest({{"query", "x"}}), nullptr).error ==
          SearchFailure::InvalidResponse);
}

TEST_CASE("Tavily cancellation before dispatch avoids HTTP", "[web.search.tavily]") {
    struct Cancelled : octopus::core::CancellationToken {
        bool isCancellationRequested() const noexcept override { return true; }
    } cancelled;

    TavilyHttp http;
    TavilyKeyless engine(http, fixed_clock);
    CHECK(engine.search(normalizeRequest({{"query", "x"}}), &cancelled).cancelled);
    CHECK(http.calls == 0);
}

TEST_CASE("Tavily applies the remaining deadline to HTTP", "[web.search.tavily]") {
    TavilyHttp http;
    auto now = std::chrono::steady_clock::time_point{};
    TavilyKeyless engine(http, fixed_clock, [&] { return now; });
    const auto request = normalizeRequest({{"query", "x"}});
    auto result = engine.searchWithDeadline(request, nullptr, now + std::chrono::seconds(4));
    CHECK(result.error == SearchFailure::None);
    CHECK(result.http_attempts == 1);
    CHECK(http.request.timeout_ms == 4000);
    result = engine.searchWithDeadline(request, nullptr, now);
    CHECK(result.error == SearchFailure::Timeout);
    CHECK(result.http_attempts == 0);
    CHECK(http.calls == 1);
}

TEST_CASE("Tavily rechecks deadline after preparing the request", "[web.search.tavily]") {
    TavilyHttp http;
    const auto now = std::chrono::steady_clock::time_point{};
    int clock_calls = 0;
    TavilyKeyless engine(http, fixed_clock,
                         [&] { return now + std::chrono::seconds(clock_calls++ ? 2 : 0); });
    const auto result = engine.searchWithDeadline(normalizeRequest({{"query", "x"}}), nullptr,
                                                  now + std::chrono::seconds(1));
    CHECK(result.error == SearchFailure::Timeout);
    CHECK(result.http_attempts == 0);
    CHECK(http.calls == 0);
}
