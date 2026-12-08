#include "../../../../src/tool/web/search/composition.hpp"
#include "../../../../src/tool/web/search/search.hpp"

#include <catch2/catch_test_macros.hpp>
#include <type_traits>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

TEST_CASE("search use case returns injected identity and metadata without concrete dependencies",
          "[web.search.domain][web.search]") {
    struct Fake : SearchEngine {
        int calls = 0;
        SearchRequest received;
        SearchResponse response = SearchResponse::success({{"Fixture",
                                                            "https://example.org/fact",
                                                            {"Distinctive evidence"},
                                                            "2026-12-06",
                                                            std::nullopt}},
                                                          "2026-12-06T12:00:00Z");

        SearchResponse search(const SearchRequest &request,
                              const octopus::core::CancellationToken *) override {
            ++calls;
            received = request;
            return response;
        }
    } engine;

    engine.response.provider = "fixture-one";
    engine.response.recency_basis = RecencyBasis::Upstream;
    engine.response.partial = true;
    Registry registry;
    REQUIRE(registry.add(
        loadManifest(SOURCE_TOOL_ROOT, "web", "search"),
        [&](const auto &args, const auto *cancel) { return run(args, engine, cancel); }, validate));
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto result =
        executor.execute({"fixture-1", "web.search", {{"query", "facts"}, {"category", "news"}}});
    REQUIRE(result.status == Status::Success);
    CHECK(result.call_id == "fixture-1");
    CHECK(result.output->at("provider") == "fixture-one");
    CHECK(result.output->at("recency_basis") == "upstream");
    CHECK(result.output->at("partial") == true);
    CHECK(result.output->at("results")[0]["snippets"][0] == "Distinctive evidence");
    CHECK(engine.received.category == "news");
    engine.response.provider = "fixture-two";
    engine.response.recency_basis = RecencyBasis::Publication;
    result = executor.execute({"fixture-2", "web.search", {{"query", "facts"}}});
    REQUIRE(result.status == Status::Success);
    CHECK(result.output->at("provider") == "fixture-two");
    CHECK(result.output->at("recency_basis") == "publication");
    for (const auto &args :
         std::vector<nlohmann::json>{{{"query", " "}},
                                     {{"query", "x"}, {"category", "other"}},
                                     {{"query", "x"}, {"endpoint", "https://example.org/search"}},
                                     {{"query", std::string("a\0b", 3)}}})
        CHECK(executor.execute({"bad", "web.search", args}).status == Status::InvalidArguments);
    CHECK(engine.calls == 2);
    CHECK(normalize({{"query", "x"}}).category == "general");
}

TEST_CASE("neutral composition ownership destroys engine before its borrowed transport",
          "[web.search.domain][web.search]") {
    STATIC_REQUIRE_FALSE(std::is_move_assignable_v<SearchDependencies>);
    STATIC_REQUIRE(std::is_move_constructible_v<SearchDependencies>);
    bool transport_alive = false;
    bool engine_released_first = false;

    struct Http : HttpTransport {
        bool &alive;

        explicit Http(bool &value) : alive(value) { alive = true; }

        ~Http() override { alive = false; }

        void resetSession() override {}

        HttpResponse get(const HttpRequest &, const octopus::core::CancellationToken *) override {
            return {};
        }
    };

    struct Engine : SearchEngine {
        bool &alive, &released;

        Engine(bool &value, bool &flag) : alive(value), released(flag) {}

        ~Engine() override { released = alive; }

        SearchResponse search(const SearchRequest &,
                              const octopus::core::CancellationToken *) override {
            return {};
        }
    };

    {
        SearchDependencies dependencies{
            std::make_unique<Http>(transport_alive),
            std::make_unique<Engine>(transport_alive, engine_released_first)};
        CHECK(transport_alive);
    }
    CHECK(engine_released_first);
    CHECK_FALSE(transport_alive);
}

TEST_CASE("neutral search retains validation bounds and typed failure",
          "[web.search.domain][web.search]") {
    CHECK_FALSE(validate({{"query", std::string("\xc0\xaf", 2)}}).empty());
    CHECK_FALSE(validate({{"query", std::string(601, 'x')}}).empty());
    CHECK(validate({{"query", "ciência"}, {"country", "br"}, {"language", "pt"}}).empty());
    CHECK(normalize({{"query", "ciência"}, {"country", "br"}}).country == "BR");
    CHECK_FALSE(validDate("2026-12-06T12:00:00"));
    CHECK_FALSE(validDate("2026-13-06"));
    CHECK(validDate("2024-02-29"));

    struct Large : SearchEngine {
        SearchResponse search(const SearchRequest &,
                              const octopus::core::CancellationToken *) override {
            auto response = SearchResponse::success({{"title",
                                                      "https://example.org",
                                                      {std::string(30000, 'x')},
                                                      std::nullopt,
                                                      std::nullopt}},
                                                    "2026-12-06T12:00:00Z");
            response.provider = "fixture";
            return response;
        }
    } large;

    const auto outcome = run({{"query", "x"}}, large, nullptr);
    REQUIRE(outcome.status == HandlerStatus::Success);
    CHECK(outcome.output->dump().size() <= 16384);
    CHECK(outcome.output->at("truncated") == true);
}
