#include "../../../../src/tool/web/search/composition.hpp"
#include "../../../../src/tool/web/search/engines/duckduckgo/duckduckgo.hpp"
#include "../../../../src/tool/web/search/helpers/normalizers.hpp"
#include "../../../../src/tool/web/search/helpers/validators.hpp"
#include "../../../../src/tool/web/search/search.hpp"
#include "octopus/infra/web/http.hpp"
#include "tool/support/conformance.hpp"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

namespace {
struct Http : HttpTransport {
    int calls = 0;
    int resets = 0;
    HttpRequest request;
    HttpResponse response;

    void resetSession() override { ++resets; }

    HttpResponse get(const HttpRequest &value, const octopus::core::CancellationToken *) override {
        ++calls;
        request = value;
        return response;
    }
};

const auto no_wait = [](auto, const auto *cancel) {
    return !cancel || !cancel->isCancellationRequested();
};

const auto clock_fixture = [] { return "2026-12-06T12:00:00Z"; };

HttpRequest fixtureRequest(std::string url) {
    return {std::move(url),
            {},
            {{"Accept", "application/json, text/html;q=0.9"},
             {"Accept-Language", "en"},
             {"User-Agent", "Octopus/1.0"}}};
}
} /* namespace */

TEST_CASE("native web search conforms offline with unsupported filter",
          "[tool-conformance][web.search]") {
    octopus::test::checkConformance(
        TOOL_RESOURCE_ROOT, "web.search",
        {{"unsupported country",
          {{"query", "fixture"}, {"country", "AQ"}},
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
    auto http = octopus::infra::web::makeHttpTransport(options);
    auto request = fixtureRequest(std::string(url) + "/ok");
    auto ok = http->get(request, nullptr);
    CHECK(ok.error == HttpFailure::None);
    CHECK(ok.status == 200);
    CHECK(ok.body == R"({"ok":true})");
    request = fixtureRequest(std::string(url) + "/echo");
    request.query = {{"q", "C++ & ciência=100%"}, {"format", "json"}};
    const auto encoded = http->get(request, nullptr);
    REQUIRE(encoded.status == 200);
    CHECK(nlohmann::json::parse(encoded.body)["query"] == "C++ & ciência=100%");
    const auto retry = http->get(fixtureRequest(std::string(url) + "/retry_after"), nullptr);
    CHECK(retry.status == 429);
    CHECK(retry.retry_after == "120");
    CHECK_FALSE(http->get(fixtureRequest(std::string(url) + "/retry_after_duplicate"), nullptr)
                    .retry_after);
    CHECK_FALSE(
        http->get(fixtureRequest(std::string(url) + "/retry_after_long"), nullptr).retry_after);
    request = fixtureRequest(std::string(url) + "/redirect");
    CHECK(http->get(request, nullptr).status == 302);
    for (const auto &path : {"/oversize", "/compressed_oversize"})
        CHECK(http->get(fixtureRequest(std::string(url) + path), nullptr).error ==
              HttpFailure::ResponseTooLarge);
    auto untrusted = octopus::infra::web::makeHttpTransport();
    CHECK(untrusted->get(fixtureRequest(std::string(url) + "/ok"), nullptr).error ==
          HttpFailure::Network);
    options.timeout_ms = 120;
    auto timed = octopus::infra::web::makeHttpTransport(options);
    CHECK(timed->get(fixtureRequest(std::string(url) + "/delay"), nullptr).error ==
          HttpFailure::Timeout);

    struct Token : octopus::core::CancellationToken {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        bool isCancellationRequested() const noexcept override {
            return std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(120);
        }
    } token;

    const auto start = std::chrono::steady_clock::now();
    CHECK(http->get(fixtureRequest(std::string(url) + "/delay"), &token).cancelled);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(500));
    CHECK(http->get(fixtureRequest("http://127.0.0.1/"), nullptr).error == HttpFailure::Network);
}

TEST_CASE("DuckDuckGo Lite maps HTML results and rejects unsupported filters before HTTP",
          "[web.search.lite]") {
    Http http;
    http.response = {
        200,
        R"(<html><body><table><tr><td><a class='result-link' href='//duckduckgo.com/l/?uddg=https%3A%2F%2Fexample.org%2Fa&amp;rut=redacted'>A &amp; B</a></td></tr><tr><td class='result-snippet'>Texto <b>útil</b>.</td></tr></table></body></html>)",
        {},
        false};
    DuckDuckGoLite engine(http, [] { return "2026-12-07T21:00:00Z"; }, {}, {}, no_wait);
    auto result = engine.search(normalizeRequest({{"query", "notícias"}}), nullptr);
    REQUIRE(result.error == SearchFailure::None);
    REQUIRE(result.results.size() == 1);
    CHECK(result.results[0].title == "A & B");
    CHECK(result.results[0].url == "https://example.org/a");
    CHECK(result.results[0].snippets == std::vector<std::string>{"Texto útil."});
    CHECK_FALSE(result.results[0].published_at);
    CHECK(http.calls == 1);
    for (const auto &args : std::vector<nlohmann::json>{{{"query", "x"}, {"category", "news"}},
                                                        {{"query", "x"}, {"language", "pt"}},
                                                        {{"query", "x"}, {"country", "BR"}},
                                                        {{"query", "x"}, {"time_range", "hour"}}}) {
        CHECK(engine.search(normalizeRequest(args), nullptr).error ==
              SearchFailure::UnsupportedFilter);
        CHECK(http.calls == 1);
    }
}

TEST_CASE("Lite distinguishes empty, unknown, challenge and untrusted destinations",
          "[web.search.lite]") {
    const std::vector<std::pair<std::string, SearchFailure>> cases = {
        {"<html><div class='no-results__message'>No results found for x</div></html>",
         SearchFailure::None},
        {"<html><p>No matching layout</p></html>", SearchFailure::InvalidResponse},
        {"<html><form id='challenge-form' action='/anomaly.js'></form></html>",
         SearchFailure::ProviderRejected},
        {"<html><a class='result-link' href='javascript:alert(1)'>Bad</a></html>",
         SearchFailure::InvalidResponse},
        {"<html><a class='result-link' href='https://user:secret@example.org/'>Bad</a></html>",
         SearchFailure::InvalidResponse},
        {"<html><div class='no-results__message'>Unexpected message</div></html>",
         SearchFailure::InvalidResponse}};
    for (const auto &[body, expected] : cases) {
        Http http;
        http.response = {200, body, {}, false};
        DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
        CHECK(engine.search(normalizeRequest({{"query", "x"}}), nullptr).error == expected);
    }
    Http http;
    http.response = {202, "<form id='challenge-form'></form>", {}, false};
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    CHECK(engine.search(normalizeRequest({{"query", "x"}}), nullptr).error ==
          SearchFailure::RateLimited);
}

TEST_CASE("Lite maps weak time filters and reports every unsupported field at once",
          "[web.search.lite]") {
    Http http;
    http.response = {
        200, "<div class='no-results__message'>No results found for x</div>", {}, false};
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    auto bad = engine.search(normalizeRequest({{"query", "x"},
                                               {"category", "news"},
                                               {"language", "pt"},
                                               {"country", "BR"},
                                               {"time_range", "hour"}}),
                             nullptr);
    CHECK(bad.error == SearchFailure::UnsupportedFilter);
    REQUIRE(bad.detail);
    CHECK(*bad.detail == "category,language,country,time_range");
    CHECK(bad.unsupported_fields ==
          std::vector<std::string>{"category", "language", "country", "time_range"});
    CHECK(http.calls == 0);
    const auto good =
        engine.search(normalizeRequest({{"query", "notícias"}, {"time_range", "week"}}), nullptr);
    CHECK(good.error == SearchFailure::None);
    CHECK(good.recency_basis == RecencyBasis::Upstream);
    CHECK(http.request.query ==
          std::vector<std::pair<std::string, std::string>>{{"q", "notícias"}, {"df", "w"}});
}

TEST_CASE("Lite bounds results and keeps distinct text without fabricated dates",
          "[web.search.lite]") {
    Http http;
    http.response = {200,
                     R"(<table>
      <tr><td><a class='result-link' href='https://example.org/a'>A</a></td></tr>
      <tr><td class='result-snippet'>First &amp; <b>second</b></td></tr>
      <tr><td><a class='result-link' href='https://example.org/a'>Duplicate</a></td></tr>
      <tr><td class='result-snippet'>Duplicate snippet</td></tr>
      <tr class='result--ad'><td><a class='result-link' href='https://ads.example/'>Ad</a></td></tr>
      <tr><td><a class='result-link' href='https://example.org/b'>B</a></td></tr>
      <tr><td><a class='result-link' href='https://example.org/c'>C</a></td></tr>
    </table>)",
                     {},
                     false};
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    const auto result =
        engine.search(normalizeRequest({{"query", "x"}, {"max_results", 2}}), nullptr);
    REQUIRE(result.error == SearchFailure::None);
    REQUIRE(result.results.size() == 2);
    CHECK(result.truncated);
    CHECK(result.results[0].snippets == std::vector<std::string>{"First & second"});
    CHECK(result.results[1].url == "https://example.org/b");
    CHECK(result.results[1].snippets.empty());
    CHECK_FALSE(result.results[0].published_at);
    CHECK_FALSE(result.results[0].updated_at);
}

TEST_CASE("Lite respects Retry-After and no extra HTTP before deadline", "[web.search.lite]") {
    Http http;
    auto steady = std::chrono::steady_clock::time_point{};
    auto wall = std::chrono::system_clock::time_point{};
    DuckDuckGoLite engine(
        http, clock_fixture, [&] { return steady; }, [&] { return wall; }, no_wait);
    http.response = {429, "", {}, false};
    http.response.retry_after = "120";
    const auto limited = engine.search(normalizeRequest({{"query", "a"}}), nullptr);
    CHECK(limited.error == SearchFailure::RateLimited);
    CHECK(limited.http_status == 429);
    CHECK(limited.cooldown_seconds == 120);
    steady += std::chrono::seconds(119);
    const auto cooling = engine.search(normalizeRequest({{"query", "b"}}), nullptr);
    CHECK(cooling.error == SearchFailure::RateLimited);
    CHECK(cooling.cooldown_seconds == 1);
    CHECK(http.calls == 1);
    steady += std::chrono::seconds(1);
    http.response = {
        200, "<div class='no-results__message'>No results found for x</div>", {}, false};
    CHECK(engine.search(normalizeRequest({{"query", "c"}}), nullptr).error == SearchFailure::None);
    CHECK(http.calls == 2);
}

TEST_CASE("composition selects the built-in search integration", "[web.search.lite]") {
    auto dependencies = composeSearch();
    CHECK(dynamic_cast<CompositeSearch *>(dependencies.engine.get()) != nullptr);
}

TEST_CASE("Lite marks later pages and excludes embedded script text", "[web.search.lite]") {
    Http http;
    http.response = {200,
                     R"(<html><body><form class='next_form'></form><table>
      <tr><td><a class='result-link' href='https://example.org/a'>Title<script>hidden title</script></a></td></tr>
      <tr><td class='result-snippet'>Useful<style>hidden style</style> text</td></tr>
      </table></body></html>)",
                     {},
                     false};
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    const auto result = engine.search(normalizeRequest({{"query", "x"}}), nullptr);
    REQUIRE(result.error == SearchFailure::None);
    REQUIRE(result.results.size() == 1);
    CHECK(result.truncated);
    CHECK(result.results[0].title == "Title");
    CHECK(result.results[0].snippets == std::vector<std::string>{"Useful text"});
    CHECK(http.calls == 1);
}

TEST_CASE("Lite does not attach discarded result snippets to prior sources", "[web.search.lite]") {
    Http http;
    http.response = {200,
                     R"(<table>
      <tr><td><a class='result-link' href='https://example.org/a'>A</a></td></tr>
      <tr><td><a class='result-link' href='javascript:alert(1)'>Unsafe</a></td></tr>
      <tr><td class='result-snippet'>Wrong unsafe snippet</td></tr>
      <tr><td><span class='badge--ad'>Ad</span><a class='result-link' href='https://ads.example/'>Ad</a></td></tr>
      <tr><td class='result-snippet'>Wrong ad snippet</td></tr>
      <tr><td><a class='result-link' href='https://example.org/b'>B</a></td></tr>
      <tr><td class='result-snippet'>Correct B snippet</td></tr>
      </table>)",
                     {},
                     false};
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    const auto result = engine.search(normalizeRequest({{"query", "x"}}), nullptr);
    REQUIRE(result.error == SearchFailure::None);
    REQUIRE(result.results.size() == 2);
    CHECK(result.results[0].snippets.empty());
    CHECK(result.results[1].snippets == std::vector<std::string>{"Correct B snippet"});
    CHECK(result.truncated);
}

TEST_CASE("Lite handles cancellation, service retry dates and challenge suspension",
          "[web.search.lite]") {
    struct Cancel : octopus::core::CancellationToken {
        bool isCancellationRequested() const noexcept override { return true; }
    } cancel;

    Http http;
    auto steady = std::chrono::steady_clock::time_point{};
    auto wall = std::chrono::system_clock::time_point{};
    DuckDuckGoLite engine(
        http, clock_fixture, [&] { return steady; }, [&] { return wall; }, no_wait);
    CHECK(engine.search(normalizeRequest({{"query", "a"}}), &cancel).cancelled);
    CHECK(http.calls == 0);
    http.response = {503, "", {}, false};
    http.response.retry_after = "Thu, 01 Jan 1970 00:03:00 GMT";
    CHECK(engine.search(normalizeRequest({{"query", "a"}}), nullptr).error ==
          SearchFailure::ProviderUnavailable);
    steady += std::chrono::seconds(179);
    CHECK(engine.search(normalizeRequest({{"query", "b"}}), nullptr).error ==
          SearchFailure::ProviderUnavailable);
    CHECK(http.calls == 1);
    steady += std::chrono::seconds(1);
    http.response = {200, "<form id='challenge-form'></form>", {}, false};
    CHECK(engine.search(normalizeRequest({{"query", "c"}}), nullptr).error ==
          SearchFailure::ProviderRejected);
    CHECK(engine.search(normalizeRequest({{"query", "d"}}), nullptr).error ==
          SearchFailure::ProviderRejected);
    CHECK(http.calls == 2);
}

TEST_CASE("Lite suspends oversized response without further HTTP", "[web.search.lite]") {
    Http http;
    http.response = {200, std::string(256 * 1024 + 1, 'x'), {}, false};
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    CHECK(engine.search(normalizeRequest({{"query", "x"}}), nullptr).error ==
          SearchFailure::ResponseTooLarge);
    CHECK(engine.search(normalizeRequest({{"query", "again"}}), nullptr).error ==
          SearchFailure::ProviderRejected);
    CHECK(http.calls == 1);
}

TEST_CASE("Lite parses minimized sanitized captured result markup", "[web.search.lite]") {
    const auto path =
        std::filesystem::path(__FILE__).parent_path() / "fixtures" / "duckduckgo-lite.html";
    std::ifstream input(path);
    REQUIRE(input);
    Http http;
    http.response = {200, std::string(std::istreambuf_iterator<char>(input), {}), {}, false};
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    const auto result = engine.search(normalizeRequest({{"query", "x"}}), nullptr);
    REQUIRE(result.error == SearchFailure::None);
    REQUIRE(result.results.size() == 2);
    CHECK(result.results[0].url == "https://curl.se/libcurl/c/");
    CHECK(result.results[1].url == "https://curl.se/libcurl/c/libcurl.html");
    CHECK(result.results[0].snippets.size() == 1);
    CHECK(result.truncated);
}

TEST_CASE("Lite adapter parses a local HTTPS transport fixture", "[web.search.http]") {
    const auto *url = std::getenv("OCTOPUS_TEST_HTTPS_URL");
    const auto *ca = std::getenv("OCTOPUS_TEST_HTTPS_CA");
    if (!url || !ca)
        SKIP("Run web-search-http-fixture CTest");

    struct FixtureTransport : HttpTransport {
        std::unique_ptr<HttpTransport> http;
        std::string url;

        FixtureTransport(std::string root, std::string ca_file)
            : http(octopus::infra::web::makeHttpTransport(HttpOptions{std::move(ca_file)})),
              url(std::move(root) + "/lite/") {}

        void resetSession() override { http->resetSession(); }

        HttpResponse get(const HttpRequest &request,
                         const octopus::core::CancellationToken *cancel) override {
            auto local = request;
            local.url = url;
            return http->get(local, cancel);
        }
    } transport(url, ca);

    DuckDuckGoLite engine(transport, clock_fixture, {}, {}, no_wait);
    const auto response = engine.search(normalizeRequest({{"query", "fixture"}}), nullptr);
    REQUIRE(response.error == SearchFailure::None);
    REQUIRE(response.results.size() == 1);
    CHECK(response.results[0].url == "https://fixture.invalid/evidence");
    CHECK(response.results[0].snippets.size() == 1);
}

TEST_CASE("Lite HTML never expands an external file entity", "[web.search.lite]") {
    char path[] = "/tmp/octopus-lite-entity-XXXXXX";
    const int descriptor = mkstemp(path);
    REQUIRE(descriptor >= 0);
    const std::string marker = "OCTOPUS_PRIVATE_ENTITY_MARKER";
    REQUIRE(write(descriptor, marker.data(), marker.size()) == static_cast<ssize_t>(marker.size()));
    close(descriptor);
    Http http;
    http.response = {
        200,
        "<!DOCTYPE html [<!ENTITY xxe SYSTEM 'file://" + std::string(path) +
            "'>]><html><a class='result-link' href='https://example.org/a'>&xxe;</a></html>",
        {},
        false};
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    const auto result = engine.search(normalizeRequest({{"query", "x"}}), nullptr);
    std::remove(path);
    CHECK((result.error == SearchFailure::InvalidResponse || !result.results.empty()));
    for (const auto &source : result.results) {
        CHECK(source.title.find(marker) == std::string::npos);
        for (const auto &snippet : source.snippets)
            CHECK(snippet.find(marker) == std::string::npos);
    }
}

TEST_CASE("Lite sends exactly the configured headers across requests and engines",
          "[web.search.lite][session]") {
    Http first, second;
    const std::string page = "<html><div class='no-results__message'>No results "
                             "found for x</div></html>";
    first.response = {200, page, {}, false};
    second.response = {202, "challenge", {}, false};
    auto tick = std::chrono::steady_clock::time_point(std::chrono::hours(100));
    const auto steady = [&] {
        tick += std::chrono::seconds(10);
        return tick;
    };
    const std::vector<std::pair<std::string, std::string>> headers = {
        {"Accept", "text/html"}, {"Accept-Language", "pt-BR,pt;q=0.9,en-US;q=0.8,en;q=0.7"}};
    DuckDuckGoLite a(first, clock_fixture, steady, {}, no_wait);
    DuckDuckGoLite b(second, clock_fixture, steady, {}, no_wait);
    REQUIRE(a.search(normalizeRequest({{"query", "private query & key"}}), nullptr).error ==
            SearchFailure::None);
    CHECK(first.request.headers == headers);
    REQUIRE(a.search(normalizeRequest({{"query", "followup"}}), nullptr).error ==
            SearchFailure::None);
    CHECK(first.request.headers == headers);
    const auto blocked = b.search(normalizeRequest({{"query", "other"}}), nullptr);
    CHECK(blocked.error == SearchFailure::RateLimited);
    CHECK(blocked.http_status == 202);
    CHECK(second.request.headers == headers);
    CHECK(b.search(normalizeRequest({{"query", "other"}}), nullptr).error ==
          SearchFailure::RateLimited);
    CHECK(second.calls == 1);
    CHECK(second.resets == 1);
}

TEST_CASE("HTTPS session cookies stay with their transport and reset on rate limits",
          "[web.search.http][session]") {
    const auto *url = std::getenv("OCTOPUS_TEST_HTTPS_URL");
    const auto *ca = std::getenv("OCTOPUS_TEST_HTTPS_CA");
    if (!url || !ca)
        SKIP("Run web-search-http-fixture CTest");
    HttpOptions options;
    options.ca_file = ca;
    auto a = octopus::infra::web::makeHttpTransport(options);
    auto b = octopus::infra::web::makeHttpTransport(options);
    const auto request = [&](const char *path) { return fixtureRequest(std::string(url) + path); };
    const auto state = [](const HttpResponse &response) {
        REQUIRE(response.error == HttpFailure::None);
        return nlohmann::json::parse(response.body);
    };
    const auto initial = state(a->get(request("/state/set-cookie"), nullptr));
    const auto same = state(a->get(request("/state/echo"), nullptr));
    CHECK(same["cookie"] == "session=private");
    CHECK(same["connection_id"] == initial["connection_id"]);
    const auto separate = state(b->get(request("/state/echo"), nullptr));
    CHECK(separate["cookie"] == "");
    CHECK(separate["connection_id"] != same["connection_id"]);
    for (const auto *path : {"/state/202", "/state/429"}) {
        const auto before = state(a->get(request("/state/set-cookie"), nullptr));
        CHECK(state(a->get(request("/state/echo"), nullptr))["cookie"] == "session=private");
        CHECK(a->get(request(path), nullptr).status != 200);
        a->resetSession();
        const auto after = state(a->get(request("/state/echo"), nullptr));
        CHECK(after["cookie"] == "");
        CHECK(after["connection_id"] != before["connection_id"]);
    }
}

TEST_CASE("Lite pacing respects cancellation without another request",
          "[web.search.lite][session]") {
    struct Token : octopus::core::CancellationToken {
        bool stopped = false;

        bool isCancellationRequested() const noexcept override { return stopped; }
    } token;

    Http http;
    http.response = {200,
                     "<html><div class='no-results__message'>No results found for x</div></html>",
                     {},
                     false};
    const auto now = std::chrono::steady_clock::time_point{};
    std::chrono::milliseconds waited{};
    DuckDuckGoLite engine(
        http, clock_fixture, [now] { return now; }, {},
        [&](auto duration, const auto *) {
            waited = duration;
            token.stopped = true;
            return false;
        });
    REQUIRE(engine.search(normalizeRequest({{"query", "first"}}), &token).error ==
            SearchFailure::None);
    CHECK(engine.search(normalizeRequest({{"query", "second"}}), &token).cancelled);
    CHECK(waited >= std::chrono::milliseconds(2500));
    CHECK(waited <= std::chrono::milliseconds(4500));
    CHECK(http.calls == 1);
}

TEST_CASE("Lite clears a real HTTP session after provider rate limits",
          "[web.search.http][session]") {
    const auto *url = std::getenv("OCTOPUS_TEST_HTTPS_URL");
    const auto *ca = std::getenv("OCTOPUS_TEST_HTTPS_CA");
    if (!url || !ca)
        SKIP("Run web-search-http-fixture CTest");

    struct FixtureTransport : HttpTransport {
        std::unique_ptr<HttpTransport> http;
        std::string endpoint;

        FixtureTransport(std::string root, std::string ca_file, const char *path)
            : http(octopus::infra::web::makeHttpTransport(HttpOptions{std::move(ca_file)})),
              endpoint(std::move(root) + path) {}

        HttpResponse get(const HttpRequest &request,
                         const octopus::core::CancellationToken *cancel) override {
            auto local = request;
            local.url = endpoint;
            local.headers = fixtureRequest(endpoint).headers;
            return http->get(local, cancel);
        }

        void resetSession() override { http->resetSession(); }
    };

    for (const auto *path : {"/state/202", "/state/429"}) {
        FixtureTransport transport(url, ca, path);
        const auto request = [&](const char *suffix) {
            return fixtureRequest(std::string(url) + suffix);
        };
        REQUIRE(transport.http->get(request("/state/set-cookie"), nullptr).status == 200);
        REQUIRE(nlohmann::json::parse(
                    transport.http->get(request("/state/echo"), nullptr).body)["cookie"] ==
                "session=private");
        DuckDuckGoLite engine(transport, clock_fixture, {}, {}, no_wait);
        CHECK(engine.search(normalizeRequest({{"query", "fixture"}}), nullptr).error ==
              SearchFailure::RateLimited);
        const auto response = transport.http->get(request("/state/echo"), nullptr);
        REQUIRE(response.status == 200);
        CHECK(nlohmann::json::parse(response.body)["cookie"] == "");
    }
}

TEST_CASE("Lite maps transport errors to search errors", "[web.search.lite]") {
    for (const auto &[failure, expected] : std::vector<std::pair<HttpFailure, SearchFailure>>{
             {HttpFailure::Network, SearchFailure::NetworkError},
             {HttpFailure::Timeout, SearchFailure::Timeout},
             {HttpFailure::ResponseTooLarge, SearchFailure::ResponseTooLarge}}) {
        Http http;
        http.response.error = failure;
        DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
        CHECK(engine.search(normalizeRequest({{"query", "fixture"}}), nullptr).error == expected);
    }
    Http http;
    http.response.cancelled = true;
    DuckDuckGoLite engine(http, clock_fixture, {}, {}, no_wait);
    CHECK(engine.search(normalizeRequest({{"query", "fixture"}}), nullptr).cancelled);
}

TEST_CASE("Lite pacing respects the shared deadline before HTTP", "[web.search.lite]") {
    Http http;
    http.response = {
        200, "<div class='no-results__message'>No results found for x</div>", {}, false};
    auto now = std::chrono::steady_clock::time_point{};
    DuckDuckGoLite engine(
        http, clock_fixture, [&] { return now; }, {},
        [&](std::chrono::milliseconds wait, const auto *) {
            now += wait;
            return true;
        });
    const auto request = normalizeRequest({{"query", "x"}});
    auto first = engine.searchWithDeadline(request, nullptr, now + std::chrono::seconds(25));
    REQUIRE(first.error == SearchFailure::None);
    CHECK(first.http_attempts == 1);
    now += std::chrono::milliseconds(100);
    const auto second =
        engine.searchWithDeadline(request, nullptr, now + std::chrono::milliseconds(500));
    CHECK(second.error == SearchFailure::Timeout);
    CHECK(second.http_attempts == 0);
    CHECK(http.calls == 1);
}

TEST_CASE("web guidance does not require an unsupported news category",
          "[web.search][instructions]") {
    const auto guidance = octopus::tool::loadManifest(TOOL_RESOURCE_ROOT, "web", "search").guidance;
    CHECK(guidance.find("include category=\"news\"") == std::string::npos);
    CHECK(guidance.find("only if compatible") != std::string::npos);
}
