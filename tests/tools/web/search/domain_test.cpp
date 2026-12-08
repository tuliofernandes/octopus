#include "../../../../src/tool/web/search/composition.hpp"
#include "../../../../src/tool/web/search/helpers/normalizers.hpp"
#include "../../../../src/tool/web/search/helpers/validators.hpp"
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
        [&](const auto &args, const auto *cancel) { return run(args, engine, cancel); },
        validateArguments));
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
    REQUIRE(result.evidence.size() == 1);
    CHECK(result.evidence[0].text == "Distinctive evidence");
    CHECK(result.evidence[0].source_url == "https://example.org/fact");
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
    CHECK(normalizeRequest({{"query", "x"}}).category == "general");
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

TEST_CASE("composition retains both transports until the engine is released",
          "[web.search.domain]") {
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
        bool &first, &second, &released;

        Engine(bool &a, bool &b, bool &c) : first(a), second(b), released(c) {}

        ~Engine() override { released = first && second; }

        SearchResponse search(const SearchRequest &,
                              const octopus::core::CancellationToken *) override {
            return {};
        }
    };

    bool first = false, second = false, released = false;
    {
        SearchDependencies deps(std::make_unique<Http>(first), std::make_unique<Http>(second),
                                std::make_unique<Engine>(first, second, released));
        CHECK(first);
        CHECK(second);
    }
    CHECK(released);
    CHECK_FALSE(first);
    CHECK_FALSE(second);
}
