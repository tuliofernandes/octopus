#include "../../../../src/tool/web/search/search.hpp"
#include "octopus/tool/tool.hpp"
#include "tool/support/conformance.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cstdlib>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

TEST_CASE("web search executes its public contract without credentials", "[web.search]") {
    struct Fake final : SearchEngine {
        int calls = 0;
        SearchRequest received;

        SearchResponse search(const SearchRequest &request,
                              const octopus::core::CancellationToken *) override {
            ++calls;
            received = request;
            return SearchResponse::success({{"Fixture",
                                             "https://example.org/fact",
                                             {"Distinctive fact"},
                                             "2026-12-05",
                                             std::nullopt}},
                                           "2026-12-05T12:00:00Z");
        }
    } engine;

    Registry registry;
    auto definition = loadManifest(TOOL_RESOURCE_ROOT, "web", "search");
    REQUIRE(registry.add(
        definition, [&](const auto &args, const auto *cancel) { return run(args, engine, cancel); },
        validate));
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    const auto result = executor.execute({"fixture-1", "web.search", {{"query", "fixture"}}});
    REQUIRE(result.status == Status::Success);
    CHECK(result.call_id == "fixture-1");
    CHECK(result.output->at("results")[0]["snippets"][0] == "Distinctive fact");
    CHECK(result.output->at("retrieved_at") == "2026-12-05T12:00:00Z");
    CHECK(engine.received.max_results == 5);
    for (const auto &args : std::vector<nlohmann::json>{nlohmann::json{{"query", "   "}},
                                                        {{"query", "x"}, {"max_results", 0}},
                                                        {{"query", "x"}, {"country", "ZZ"}},
                                                        {{"query", std::string("a\0b", 3)}},
                                                        {{"query", "x"}, {"provider", "other"}}})
        CHECK(executor.execute({"bad", "web.search", args}).status == Status::InvalidArguments);
    CHECK(engine.calls == 1);
}

TEST_CASE("web search native module conforms offline without a key",
          "[tool-conformance][web.search]") {
    struct Environment {
        std::optional<std::string> previous;

        Environment() {
            if (const auto *key = std::getenv("PERPLEXITY_API_KEY"))
                previous = key;
            unsetenv("PERPLEXITY_API_KEY");
        }

        ~Environment() {
            if (previous)
                setenv("PERPLEXITY_API_KEY", previous->c_str(), 1);
            else
                unsetenv("PERPLEXITY_API_KEY");
        }
    } environment;

    octopus::test::checkConformance(
        TOOL_RESOURCE_ROOT, "web.search",
        {{"no key",
          {{"query", "fixture"}},
          Status::Failure,
          [](const Result &result) {
              REQUIRE(result.error);
              CHECK(result.error->code == "web.search.not_configured");
          }},
         {"missing query", nlohmann::json::object(), Status::InvalidArguments},
         {"invalid recency",
          {{"query", "fixture"}, {"time_range", "today"}},
          Status::InvalidArguments}});
}

#include "../../../../src/tool/web/search/perplexity.hpp"

TEST_CASE("Perplexity maps one request and preserves ranked dated evidence", "[web.search]") {
    struct Http final : HttpTransport {
        int calls = 0;
        HttpRequest request;
        HttpResponse response{
            200,
            R"({"results":[{"title":"Fixture","url":"https://example.org/a","snippet":"Kestrel-73","date":"2026-12-05","last_updated":"2026-12-05T12:00:00+02:00"},{"title":"duplicate","url":"https://example.org/a","snippet":"ignored"}]})",
            {},
            false};

        HttpResponse post(const HttpRequest &value,
                          const octopus::core::CancellationToken *) override {
            ++calls;
            request = value;
            return response;
        }
    } http;

    PerplexitySearchEngine engine(
        http, [] { return "fixture-secret"; }, [] { return "2026-12-05T12:00:00Z"; });
    auto result = engine.search({"fixture", 3, "en", "US", "day"}, nullptr);
    REQUIRE(result.error == SearchFailure::None);
    REQUIRE(result.results.size() == 1);
    CHECK(result.results[0].published_at == "2026-12-05");
    CHECK(result.results[0].updated_at == "2026-12-05T12:00:00+02:00");
    CHECK(http.request.url == "https://api.perplexity.ai/search");
    CHECK(http.request.bearer == "fixture-secret");
    CHECK(nlohmann::json::parse(http.request.body) ==
          nlohmann::json{{"query", "fixture"},
                         {"max_results", 3},
                         {"search_type", "web"},
                         {"country", "US"},
                         {"search_language_filter", {"en"}},
                         {"search_recency_filter", "day"}});
    for (const auto &[status, code] :
         std::vector<std::pair<long, std::string>>{{401, "authentication_failed"},
                                                   {429, "rate_limited"},
                                                   {503, "provider_unavailable"},
                                                   {400, "provider_rejected"}}) {
        http.response = {status, "fixture-secret", {}, false};
        CHECK(std::string(errorCode(engine.search({"q"}, nullptr).error)) == code);
    }
    for (
        const auto &body :
        {"not json", "{}", R"({"results":[{"title":"x","url":"file:///tmp/x","snippet":"x"}]})",
         R"({"results":[{"title":"x","url":"https://user:pass@example.org","snippet":"x"}]})",
         R"({"results":[{"title":"x","url":"https://example.org","snippet":"x","date":"2026-02-30"}]})"}) {
        http.response = {200, body, {}, false};
        CHECK(engine.search({"q"}, nullptr).error == SearchFailure::InvalidResponse);
    }
    http.response = {200, R"({"results":[]})", {}, false};
    CHECK(engine.search({"q"}, nullptr).error == SearchFailure::None);
    PerplexitySearchEngine missing(http, [] { return ""; });
    const auto calls = http.calls;
    CHECK(missing.search({"q"}, nullptr).error == SearchFailure::NotConfigured);
    CHECK(http.calls == calls);
}

TEST_CASE("web search validates UTF8 dates and bounded output", "[web.search]") {
    CHECK_FALSE(validate({{"query", std::string("\xc0\xaf", 2)}}).empty());
    CHECK_FALSE(validate({{"query", std::string(601, 'x')}}).empty());
    CHECK(validate({{"query", "ciência"}, {"country", "br"}, {"language", "pt"}}).empty());
    CHECK(normalize({{"query", "ciência"}, {"country", "br"}}).country == "BR");
    CHECK_FALSE(validDate("2026-12-05T12:00:00"));
    CHECK_FALSE(validDate("2026-13-05"));
    CHECK(validDate("2024-02-29"));

    struct Large final : SearchEngine {
        SearchResponse search(const SearchRequest &,
                              const octopus::core::CancellationToken *) override {
            return SearchResponse::success({{"title",
                                             "https://example.org",
                                             {std::string(30000, 'x')},
                                             std::nullopt,
                                             std::nullopt}},
                                           "2026-12-05T12:00:00Z");
        }
    } large;

    const auto outcome = run({{"query", "q"}}, large, nullptr);
    REQUIRE(outcome.status == HandlerStatus::Success);
    CHECK(outcome.output->dump().size() <= 16384);
    CHECK(outcome.output->at("truncated") == true);
}

#include <chrono>

TEST_CASE("HTTPS transport bounds transfer and honors cancellation without redirects",
          "[web.search.http]") {
    const auto *url = std::getenv("OCTOPUS_TEST_HTTPS_URL");
    const auto *ca = std::getenv("OCTOPUS_TEST_HTTPS_CA");
    if (!url || !ca) {
        SKIP("Run web-search-http-fixture CTest for loopback TLS");
    }
    HttpOptions options;
    options.ca_file = ca;
    CurlHttpTransport http(options);
    const auto ok = http.post({std::string(url) + "/ok", "fixture-key", "{}"}, nullptr);
    CHECK(ok.error.empty());
    CHECK(ok.status == 200);
    CHECK(ok.body == R"({"ok":true})");
    const auto redirect = http.post({std::string(url) + "/redirect", "fixture-key", "{}"}, nullptr);
    CHECK(redirect.status == 302);
    CHECK(redirect.body.empty());
    CHECK(http.post({std::string(url) + "/oversize", "fixture-key", "{}"}, nullptr).error ==
          "response_too_large");
    CHECK(http.post({std::string(url) + "/compressed_oversize", "fixture-key", "{}"}, nullptr)
              .error == "response_too_large");
    CurlHttpTransport untrusted;
    CHECK(untrusted.post({std::string(url) + "/ok", "fixture-key", "{}"}, nullptr).error ==
          "network_error");
    options.timeout_ms = 120;
    CurlHttpTransport timed(options);
    CHECK(timed.post({std::string(url) + "/delay", "fixture-key", "{}"}, nullptr).error ==
          "timeout");

    struct Token : octopus::core::CancellationToken {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        bool isCancellationRequested() const noexcept override {
            return std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(120);
        }
    } token;

    const auto start = std::chrono::steady_clock::now();
    const auto cancelled = http.post({std::string(url) + "/delay", "fixture-key", "{}"}, &token);
    CHECK(cancelled.cancelled);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(500));
    CHECK(http.post({"http://127.0.0.1/", "fixture-key", "{}"}, nullptr).error == "network_error");
}

TEST_CASE("search domain preserves empty evidence and typed transport failures", "[web.search]") {
    struct Engine : SearchEngine {
        SearchResponse response = SearchResponse::success({}, "2026-12-05T12:00:00Z");

        SearchResponse search(const SearchRequest &,
                              const octopus::core::CancellationToken *) override {
            return response;
        }
    } engine;

    auto outcome = run({{"query", "q"}, {"time_range", "day"}}, engine, nullptr);
    REQUIRE(outcome.status == HandlerStatus::Success);
    CHECK(outcome.output->at("results").empty());
    CHECK(outcome.output->at("recency_basis") == "publication");
    engine.response = SearchResponse::failure(SearchFailure::Timeout);
    outcome = run({{"query", "q"}}, engine, nullptr);
    REQUIRE(outcome.status == HandlerStatus::Failure);
    CHECK_FALSE(outcome.output);
    CHECK(outcome.error->code == "timeout");
    engine.response.cancelled = true;
    CHECK(run({{"query", "q"}}, engine, nullptr).status == HandlerStatus::Cancelled);
}

TEST_CASE("Perplexity distinguishes structured quota errors without exposing provider text",
          "[web.search]") {
    struct Http : HttpTransport {
        HttpResponse response{
            401,
            R"({"error":{"type":"insufficient_quota","message":"fixture-secret"}})",
            {},
            false};

        HttpResponse post(const HttpRequest &, const octopus::core::CancellationToken *) override {
            return response;
        }
    } http;

    PerplexitySearchEngine engine(http, [] { return "fixture-secret"; });
    CHECK(engine.search({"q"}, nullptr).error == SearchFailure::QuotaExceeded);
    http.response.body =
        R"({"error":{"type":"invalid_api_key","message":"quota exceeded fixture-secret"}})";
    CHECK(engine.search({"q"}, nullptr).error == SearchFailure::AuthenticationFailed);
}

TEST_CASE("Perplexity sanitizes transport exceptions", "[web.search]") {
    struct Http : HttpTransport {
        HttpResponse post(const HttpRequest &, const octopus::core::CancellationToken *) override {
            throw std::runtime_error("fixture-secret raw HTTP diagnostics");
        }
    } http;

    PerplexitySearchEngine engine(http, [] { return "fixture-secret"; });
    CHECK(engine.search({"q"}, nullptr).error == SearchFailure::NetworkError);
}
