#include "../../../../src/tool/web/search/composition.hpp"
#include "../../../../src/tool/web/search/engines/searxng/searxng.hpp"
#include "../../../../src/tool/web/search/search.hpp"
#include "../../../../src/tool/web/search/transport/curl.hpp"
#include "tool/support/conformance.hpp"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

namespace {
struct Http : HttpTransport {
    int calls = 0;
    HttpRequest request;
    HttpResponse response{
        200,
        R"({"results":[{"title":"Python &amp; <b>facts</b>","url":"https://python.org/","content":"Python <b>programming</b> &amp; &#x3bb;","publishedDate":"2026-12-06T12:00:00+02:00"},{"title":"Duplicate","url":"https://python.org/","content":"ignored"},{"title":"No passage","url":"https://example.org/","publishedDate":"33 minutes ago"}],"unresponsive_engines":[["upstream","CAPTCHA"]]})",
        {},
        false};

    HttpResponse get(const HttpRequest &value, const octopus::core::CancellationToken *) override {
        ++calls;
        request = value;
        return response;
    }
};

const SearxngConfig config{"https://search.lumy.live/search"};
const auto clock_fixture = [] { return "2026-12-06T12:00:00Z"; };

HttpRequest fixtureRequest(std::string url) {
    return {std::move(url),
            {},
            {{"Accept", "application/json, text/html;q=0.9"},
             {"Accept-Language", "en"},
             {"User-Agent", "Octopus/1.0"}}};
}
} // namespace

TEST_CASE("SearXNG uses unauthenticated GET and maps partial evidence without invented dates",
          "[web.search]") {
    Http http;
    SearxngSearchEngine engine(http, config, clock_fixture);
    auto request = normalize({{"query", "C++ & ciência=100%"},
                              {"max_results", 3},
                              {"category", "news"},
                              {"language", "en"},
                              {"time_range", "day"}});
    const auto result = engine.search(request, nullptr);
    REQUIRE(result.error == SearchFailure::None);
    CHECK(result.provider == "searxng");
    CHECK(result.recency_basis == RecencyBasis::Upstream);
    CHECK(result.partial);
    CHECK(result.retrieved_at == "2026-12-06T12:00:00Z");
    REQUIRE(result.results.size() == 2);
    CHECK(result.results[0].title == "Python & facts");
    CHECK(result.results[0].snippets == std::vector<std::string>{"Python programming & λ"});
    CHECK(result.results[0].published_at == "2026-12-06T12:00:00+02:00");
    CHECK_FALSE(result.results[0].updated_at);
    CHECK(result.results[1].snippets.empty());
    CHECK_FALSE(result.results[1].published_at);
    CHECK(http.request.url == config.endpoint);
    CHECK(http.request.query ==
          std::vector<std::pair<std::string, std::string>>{{"q", "C++ & ciência=100%"},
                                                           {"format", "json"},
                                                           {"categories", "news"},
                                                           {"language", "en"},
                                                           {"pageno", "1"},
                                                           {"time_range", "day"}});
    CHECK(http.request.headers == fixtureRequest("").headers);
}

TEST_CASE("SearXNG unsupported filters and invalid host configuration never reach transport",
          "[web.search]") {
    Http http;
    SearxngSearchEngine engine(http, config, clock_fixture);
    for (const auto &args : std::vector<nlohmann::json>{{{"query", "x"}, {"country", "US"}},
                                                        {{"query", "x"}, {"time_range", "hour"}},
                                                        {{"query", "x"}, {"time_range", "week"}}}) {
        const auto result = engine.search(normalize(args), nullptr);
        CHECK(result.error == SearchFailure::UnsupportedFilter);
        REQUIRE(result.detail);
        CHECK((*result.detail == "country" || *result.detail == "time_range"));
    }
    for (const auto &url : {"http://example.org/search", "https://user:pass@example.org/search",
                            "https://example.org/search?x=1", "https://example.org/search#x",
                            "https://example.org/", "https://example.org/search\n"}) {
        SearxngSearchEngine invalid(http, {url}, clock_fixture);
        CHECK(invalid.search(normalize({{"query", "x"}}), nullptr).error ==
              SearchFailure::NotConfigured);
    }
    CHECK(http.calls == 0);
}

TEST_CASE("SearXNG distinguishes rejection HTML malformed data and missing upstreams",
          "[web.search]") {
    Http http;
    SearxngSearchEngine engine(http, config, clock_fixture);
    for (const auto &[status, error] :
         std::vector<std::pair<long, SearchFailure>>{{401, SearchFailure::NotConfigured},
                                                     {403, SearchFailure::ProviderRejected},
                                                     {429, SearchFailure::RateLimited},
                                                     {503, SearchFailure::ProviderUnavailable},
                                                     {302, SearchFailure::ProviderRejected}}) {
        http.response = {status, "raw server diagnostic", {}, false};
        CHECK(engine.search(normalize({{"query", "x"}}), nullptr).error == error);
    }
    for (const auto &body :
         {"<html>CAPTCHA</html>", "{}", R"({"results":[{"title":"x","url":"file:///tmp/x"}]})",
          R"({"results":[{"url":"https://example.org/"}]})",
          R"({"results":[{"title":"","url":"https://example.org/"}]})",
          R"({"results":[],"unresponsive_engines":"bad"})"}) {
        http.response = {200, body, {}, false};
        CHECK(engine.search(normalize({{"query", "x"}}), nullptr).error ==
              SearchFailure::InvalidResponse);
    }
    http.response = {
        200, R"({"results":[],"unresponsive_engines":[["upstream","timeout"]]})", {}, false};
    CHECK(engine.search(normalize({{"query", "x"}}), nullptr).error ==
          SearchFailure::ProviderUnavailable);
    http.response = {200, R"({"results":[],"unresponsive_engines":[]})", {}, false};
    auto empty = engine.search(normalize({{"query", "x"}}), nullptr);
    CHECK(empty.error == SearchFailure::None);
    CHECK(empty.results.empty());
    CHECK_FALSE(empty.partial);
    CHECK(empty.recency_basis == RecencyBasis::None);
    CHECK(http.request.query ==
          std::vector<std::pair<std::string, std::string>>{{"q", "x"},
                                                           {"format", "json"},
                                                           {"categories", "general"},
                                                           {"language", "all"},
                                                           {"pageno", "1"}});
    http.response = {0, {}, "timeout", false};
    CHECK(engine.search(normalize({{"query", "x"}}), nullptr).error == SearchFailure::Timeout);
    http.response = {0, {}, "response_too_large", false};
    CHECK(engine.search(normalize({{"query", "x"}}), nullptr).error ==
          SearchFailure::ResponseTooLarge);
    http.response.cancelled = true;
    CHECK(engine.search(normalize({{"query", "x"}}), nullptr).cancelled);
}

TEST_CASE("web search native module conforms offline with unsupported filter",
          "[tool-conformance][web.search]") {
    octopus::test::checkConformance(
        TOOL_RESOURCE_ROOT, "web.search",
        {{"unsupported country",
          {{"query", "fixture"}, {"country", "US"}},
          Status::Failure,
          [](const Result &result) {
              REQUIRE(result.error);
              CHECK(result.error->code == "web.search.unsupported_filter");
          }},
         {"missing query", nlohmann::json::object(), Status::InvalidArguments},
         {"invalid category",
          {{"query", "fixture"}, {"category", "invalid"}},
          Status::InvalidArguments}});
}

TEST_CASE("HTTPS GET transport bounds decoded data and preserves query encoding",
          "[web.search.http]") {
    const auto *url = std::getenv("OCTOPUS_TEST_HTTPS_URL");
    const auto *ca = std::getenv("OCTOPUS_TEST_HTTPS_CA");
    if (!url || !ca)
        SKIP("Run web-search-http-fixture CTest");
    HttpOptions options;
    options.ca_file = ca;
    CurlHttpTransport http(options);
    auto request = fixtureRequest(std::string(url) + "/ok");
    auto ok = http.get(request, nullptr);
    CHECK(ok.error.empty());
    CHECK(ok.status == 200);
    CHECK(ok.body == R"({"ok":true})");
    request = fixtureRequest(std::string(url) + "/search");
    request.query = {{"q", "C++ & ciência=100%"}, {"format", "json"}};
    const auto encoded = http.get(request, nullptr);
    REQUIRE(encoded.status == 200);
    CHECK(nlohmann::json::parse(encoded.body)["query"] == "C++ & ciência=100%");
    request = fixtureRequest(std::string(url) + "/redirect");
    CHECK(http.get(request, nullptr).status == 302);
    for (const auto &path : {"/oversize", "/compressed_oversize"})
        CHECK(http.get(fixtureRequest(std::string(url) + path), nullptr).error ==
              "response_too_large");
    CurlHttpTransport untrusted;
    CHECK(untrusted.get(fixtureRequest(std::string(url) + "/ok"), nullptr).error ==
          "network_error");
    options.timeout_ms = 120;
    CurlHttpTransport timed(options);
    CHECK(timed.get(fixtureRequest(std::string(url) + "/delay"), nullptr).error == "timeout");

    struct Token : octopus::core::CancellationToken {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        bool isCancellationRequested() const noexcept override {
            return std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(120);
        }
    } token;

    const auto start = std::chrono::steady_clock::now();
    CHECK(http.get(fixtureRequest(std::string(url) + "/delay"), &token).cancelled);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(500));
    CHECK(http.get(fixtureRequest("http://127.0.0.1/"), nullptr).error == "network_error");
}

TEST_CASE("native web search returns fixture evidence through Registry Executor",
          "[web.search.http]") {
    if (!std::getenv("OCTOPUS_TEST_HTTPS_CA"))
        SKIP("Run web-search-http-fixture CTest");
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    const auto result =
        executor.execute({"native-fixture",
                          "web.search",
                          {{"query", "fixture"}, {"category", "news"}, {"time_range", "day"}}});
    REQUIRE(result.status == Status::Success);
    CHECK(result.call_id == "native-fixture");
    CHECK(result.output->at("provider") == "searxng");
    CHECK(result.output->at("recency_basis") == "upstream");
    CHECK(result.output->at("results")[0]["snippets"][0] == "Fixture search evidence 731.");
    CHECK_FALSE(result.output->at("partial").get<bool>());
}

TEST_CASE("SearXNG parses recorded Lumy fixtures without fabricating dates", "[web.search]") {
    Http http;
    SearxngSearchEngine engine(http, config, clock_fixture);
    for (const auto &name : {"lumy-general.json", "lumy-news.json"}) {
        const auto path = std::filesystem::path(__FILE__).parent_path() / "fixtures" / name;
        std::ifstream input(path);
        REQUIRE(input);
        http.response = {200, std::string(std::istreambuf_iterator<char>(input), {}), {}, false};
        const auto result =
            engine.search(normalize({{"query", "fixture"}, {"time_range", "day"}}), nullptr);
        REQUIRE(result.error == SearchFailure::None);
        REQUIRE(result.results.size() == 2);
        CHECK(result.partial);
        CHECK(result.recency_basis == RecencyBasis::Upstream);
        for (const auto &source : result.results) {
            CHECK_FALSE(source.published_at);
            CHECK_FALSE(source.updated_at);
            CHECK_FALSE(source.snippets.empty());
        }
    }
    for (const auto &date : {"2026-12-06", "2026-12-06T04:00:00Z", "2026-12-06T04:00:00+02:00",
                             "2026-12-06T04:00:00", "2026-02-30", "33 minutes ago"}) {
        http.response.body =
            nlohmann::json{
                {"results",
                 {{{"title", "t"}, {"url", "https://example.org"}, {"publishedDate", date}}}}}
                .dump();
        const auto result = engine.search(normalize({{"query", "fixture"}}), nullptr);
        REQUIRE(result.error == SearchFailure::None);
        CHECK(result.results[0].published_at.has_value() == validDate(date));
    }
}

TEST_CASE("SearXNG validates upstream failure pairs and sanitizes access diagnostics",
          "[web.search]") {
    Http http;
    SearxngSearchEngine engine(http, config, clock_fixture);
    http.response = {403, "raw body must not escape", {}, false};
    auto rejected = engine.search(normalize({{"query", "fixture"}}), nullptr);
    REQUIRE(rejected.error == SearchFailure::ProviderRejected);
    CHECK(rejected.detail == "HTTP 403: instance access or JSON configuration rejected");
    http.response = {200, R"({"results":[],"unresponsive_engines":["bad"]})", {}, false};
    CHECK(engine.search(normalize({{"query", "fixture"}}), nullptr).error ==
          SearchFailure::InvalidResponse);
}

TEST_CASE("SearXNG limits unique sources locally and sanitizes transport exceptions",
          "[web.search]") {
    Http http;
    SearxngSearchEngine engine(http, config, clock_fixture);
    const auto response =
        engine.search(normalize({{"query", "fixture"}, {"max_results", 1}}), nullptr);
    REQUIRE(response.error == SearchFailure::None);
    CHECK(response.results.size() == 1);
    CHECK(response.truncated);

    struct Throwing : HttpTransport {
        HttpResponse get(const HttpRequest &, const octopus::core::CancellationToken *) override {
            throw std::runtime_error("raw untrusted diagnostics");
        }
    } throwing;

    SearxngSearchEngine guarded(throwing, config, clock_fixture);
    CHECK(guarded.search(normalize({{"query", "fixture"}}), nullptr).error ==
          SearchFailure::NetworkError);
}

TEST_CASE("SearXNG does not accept unbounded timestamp precision", "[web.search]") {
    Http http;
    http.response.body =
        nlohmann::json{
            {"results",
             {{{"title", "Fixture"},
               {"url", "https://example.org"},
               {"publishedDate", "2026-12-06T04:00:00." + std::string(100, '1') + "Z"}}}}}
            .dump();
    SearxngSearchEngine engine(http, config, clock_fixture);
    const auto response = engine.search(normalize({{"query", "fixture"}}), nullptr);
    REQUIRE(response.error == SearchFailure::None);
    CHECK_FALSE(response.results[0].published_at);
}
