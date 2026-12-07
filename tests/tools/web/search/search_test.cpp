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
    const auto retry = http.get(fixtureRequest(std::string(url) + "/retry_after"), nullptr);
    CHECK(retry.status == 429);
    CHECK(retry.retry_after == "120");
    CHECK_FALSE(
        http.get(fixtureRequest(std::string(url) + "/retry_after_duplicate"), nullptr).retry_after);
    CHECK_FALSE(
        http.get(fixtureRequest(std::string(url) + "/retry_after_long"), nullptr).retry_after);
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

TEST_CASE("SearXNG reports sanitized HTTP status without response bodies", "[web.search]") {
    Http http;
    SearxngSearchEngine engine(http, config, clock_fixture);
    for (const long status : {302L, 401L, 403L, 429L, 503L}) {
        http.response = {status, "sensitive upstream body", {}, false};
        const auto result = engine.search(normalize({{"query", "x"}}), nullptr);
        REQUIRE(result.detail);
        CHECK(result.detail->find("HTTP " + std::to_string(status)) != std::string::npos);
        CHECK(result.detail->find("sensitive") == std::string::npos);
    }
}

TEST_CASE("SearXNG pool respects cooldown without retrying an operation", "[web.search.pool]") {
    Http http;
    auto now = std::chrono::steady_clock::time_point{};
    auto wall = std::chrono::system_clock::time_point{};
    SearxngPool pool(http, {"https://a.example/search"}, [&] { return now; }, [&] { return wall; });
    http.response = {429, "", "", false};
    http.response.retry_after = "120";
    CHECK(pool.search(normalize({{"query", "first"}}), nullptr).error ==
          SearchFailure::RateLimited);
    CHECK(http.calls == 1);
    now += std::chrono::seconds(119);
    CHECK(pool.search(normalize({{"query", "another"}}), nullptr).error ==
          SearchFailure::RateLimited);
    CHECK(http.calls == 1);
    now += std::chrono::seconds(1);
    http.response = {200, R"({"results":[]})", "", false};
    CHECK(pool.search(normalize({{"query", "after"}}), nullptr).error == SearchFailure::None);
    CHECK(http.calls == 2);
}

TEST_CASE("SearXNG pool chooses another origin only for a later operation", "[web.search.pool]") {
    Http http;
    auto now = std::chrono::steady_clock::time_point{};
    auto wall = std::chrono::system_clock::time_point{};
    SearxngPool pool(
        http, {"https://a.example/search", "https://b.example/search"}, [&] { return now; },
        [&] { return wall; });
    http.response = {429, "", "", false};
    http.response.retry_after = "120";
    CHECK(pool.search(normalize({{"query", "first"}}), nullptr).error ==
          SearchFailure::RateLimited);
    CHECK(http.calls == 1);
    CHECK(http.request.url == "https://a.example/search");
    http.response = {200, R"({"results":[]})", "", false};
    CHECK(pool.search(normalize({{"query", "second"}}), nullptr).error == SearchFailure::None);
    CHECK(http.calls == 2);
    CHECK(http.request.url == "https://b.example/search");
    CHECK(pool.search(normalize({{"query", "third"}}), nullptr).error == SearchFailure::None);
    CHECK(http.request.url == "https://b.example/search");
}

TEST_CASE("SearXNG retry-after dates and untrusted values bound eligibility", "[web.search.pool]") {
    Http http;
    auto now = std::chrono::steady_clock::time_point{};
    auto wall = std::chrono::system_clock::from_time_t(0);
    SearxngPool pool(http, {"https://a.example/search"}, [&] { return now; }, [&] { return wall; });
    http.response = {429, "", "", false};
    http.response.retry_after = "Thu, 01 Jan 1970 00:02:00 GMT";
    CHECK(pool.search(normalize({{"query", "one"}}), nullptr).error == SearchFailure::RateLimited);
    now += std::chrono::seconds(119);
    CHECK(pool.search(normalize({{"query", "two"}}), nullptr).error == SearchFailure::RateLimited);
    CHECK(http.calls == 1);
    now += std::chrono::seconds(1);
    http.response.retry_after = "999999999999999999999999999999999999";
    CHECK(pool.search(normalize({{"query", "three"}}), nullptr).error ==
          SearchFailure::RateLimited);
    now += std::chrono::hours(24 * 365);
    CHECK(pool.search(normalize({{"query", "four"}}), nullptr).error == SearchFailure::RateLimited);
    CHECK(http.calls == 2);
}

TEST_CASE("pool reports selected origin and HTTP status on success", "[web.search.pool]") {
    Http http;
    SearxngPool pool(http, {"https://a.example/search"});
    const auto result = run({{"query", "evidence"}}, pool, nullptr);
    REQUIRE(result.output);
    CHECK(result.output->at("search_origin") == "https://a.example:443");
    CHECK(result.output->at("http_status") == 200);
    CHECK(result.output->at("http_attempts") == 1);
}

TEST_CASE("pool handles service failures, invalid clocks and suspended origins",
          "[web.search.pool]") {
    Http http;
    auto now = std::chrono::steady_clock::time_point{};
    auto wall = std::chrono::system_clock::time_point::min();
    SearxngPool pool(http, {"https://a.example/search"}, [&] { return now; }, [&] { return wall; });
    http.response = {503, "server html must not leak", "", false};
    http.response.retry_after = "Thu, 01 Jan 1970 01:00:00 GMT";
    auto result = pool.search(normalize({{"query", "q"}}), nullptr);
    CHECK(result.error == SearchFailure::ProviderUnavailable);
    REQUIRE(result.detail);
    CHECK(result.detail->find("source=local") != std::string::npos);
    now += std::chrono::seconds(59);
    result = pool.search(normalize({{"query", "q2"}}), nullptr);
    CHECK(result.error == SearchFailure::ProviderUnavailable);
    REQUIRE(result.detail);
    CHECK(result.detail->find("cooldown_seconds=1") != std::string::npos);
    CHECK(result.detail->find("http_attempts=0") != std::string::npos);
    CHECK(http.calls == 1);
    now += std::chrono::seconds(1);
    http.response = {403, "challenge", "", false};
    CHECK(pool.search(normalize({{"query", "q3"}}), nullptr).error ==
          SearchFailure::ProviderRejected);
    CHECK(pool.search(normalize({{"query", "q4"}}), nullptr).error ==
          SearchFailure::ProviderRejected);
    CHECK(http.calls == 2);
}

TEST_CASE("pool honors server wait for 503 and fallback for invalid retry metadata",
          "[web.search.pool]") {
    Http http;
    auto now = std::chrono::steady_clock::time_point{};
    auto wall = std::chrono::system_clock::time_point{};
    SearxngPool pool(http, {"https://a.example/search"}, [&] { return now; }, [&] { return wall; });
    http.response = {503, "", "", false};
    http.response.retry_after = "300";
    const auto result = pool.search(normalize({{"query", "q"}}), nullptr);
    REQUIRE(result.detail);
    CHECK(result.detail->find("source=server") != std::string::npos);
    now += std::chrono::seconds(299);
    CHECK(pool.search(normalize({{"query", "q"}}), nullptr).error ==
          SearchFailure::ProviderUnavailable);
    CHECK(http.calls == 1);
    now += std::chrono::seconds(1);
    http.response.retry_after = "bad\r\nheader";
    CHECK(pool.search(normalize({{"query", "q"}}), nullptr).error ==
          SearchFailure::ProviderUnavailable);
    now += std::chrono::seconds(119);
    CHECK(pool.search(normalize({{"query", "q"}}), nullptr).error ==
          SearchFailure::ProviderUnavailable);
    CHECK(http.calls == 2);
}

TEST_CASE("aliases of the same HTTPS origin share admission state", "[web.search.pool]") {
    Http http;
    auto now = std::chrono::steady_clock::time_point{};
    SearxngPool pool(http, {"https://a.example/search", "https://A.EXAMPLE:443/search"},
                     [&] { return now; });
    http.response = {429, "", "", false};
    CHECK(pool.search(normalize({{"query", "a"}}), nullptr).error == SearchFailure::RateLimited);
    CHECK(pool.search(normalize({{"query", "b"}}), nullptr).error == SearchFailure::RateLimited);
    CHECK(http.calls == 1);
}

TEST_CASE("invalid pool endpoint never exposes credentials or query", "[web.search.pool]") {
    Http http;
    SearxngPool pool(http, {"https://user:secret@host/search?key=secret"});
    const auto result = pool.search(normalize({{"query", "hello"}}), nullptr);
    CHECK(result.error == SearchFailure::NotConfigured);
    CHECK(http.calls == 0);
    REQUIRE(result.detail);
    CHECK(result.detail->find("secret") == std::string::npos);
    CHECK(result.detail->find("https://") == std::string::npos);
}

TEST_CASE("host pool resolution handles precedence, empty lists and limits", "[web.search.pool]") {
    auto settings = resolveSearxngSettings("https://a.example/search,https://b.example/search",
                                           "https://ignored.example/search", "90");
    CHECK(settings.endpoints ==
          std::vector<std::string>{"https://a.example/search", "https://b.example/search"});
    CHECK(settings.fallback == std::chrono::seconds(90));
    settings = resolveSearxngSettings(nullptr, "https://manual.example/search", "bad");
    CHECK(settings.endpoints == std::vector<std::string>{"https://manual.example/search"});
    CHECK(settings.fallback == std::chrono::seconds(60));
    settings = resolveSearxngSettings("", "https://ignored.example/search", nullptr);
    CHECK(settings.endpoints.empty());
    settings = resolveSearxngSettings("https://a.example/search,,https://b.example/search", nullptr,
                                      nullptr);
    CHECK(settings.endpoints.empty());
    settings = resolveSearxngSettings("https://a.example/search,https://A.EXAMPLE:443/search",
                                      nullptr, nullptr);
    CHECK(settings.endpoints.size() == 1);
    std::string too_many;
    for (int i = 0; i < 21; ++i)
        too_many += (i ? "," : "") + std::string("https://a.example/search");
    CHECK(resolveSearxngSettings(too_many.c_str(), nullptr, nullptr).endpoints.empty());
}
