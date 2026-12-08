#include "../../../../../src/tool/web/search/helpers/responses.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

TEST_CASE("search responses bound output and derive evidence after truncation",
          "[web.search.domain]") {
    auto response = SearchResponse::success(
        {{"title", "https://example.org", {std::string(30000, 'x')}, {}, {}}},
        "2026-12-06T12:00:00Z");
    response.provider = "fixture";
    SearchRequest request;
    request.query = "x";
    const auto outcome = makeSearchSuccess(request, response);
    REQUIRE(outcome.status == HandlerStatus::Success);
    CHECK(outcome.output->dump().size() <= 16384);
    CHECK(outcome.output->at("truncated") == true);
    REQUIRE(outcome.evidence.size() == 1);
    CHECK(outcome.evidence[0].text == outcome.output->at("results")[0]["snippets"][0]);
    CHECK(outcome.evidence[0].text.size() < 30000);
    response.results[0].url = "javascript:alert(1)";
    const auto invalid = makeSearchSuccess(request, response);
    REQUIRE(invalid.error);
    CHECK(invalid.error->category == FailureCategory::Unavailable);
    CHECK_FALSE(invalid.output);
    CHECK(invalid.evidence.empty());
}
