#include "../../../../../src/tool/web/search/helpers/errors.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

TEST_CASE("search owns public availability messages", "[web.search.domain][web.search]") {
    auto response = SearchResponse::failure(SearchFailure::RateLimited);
    response.detail = "HTTP 503; cooldown_seconds=999; secret=hidden";
    response.http_status = 429;
    response.cooldown_seconds = 120;
    const auto outcome = makeSearchFailure(response);
    REQUIRE(outcome.error);
    CHECK(outcome.error->message == "Web search is rate limited or cooling down.");
    CHECK(outcome.error->message.find("secret") == std::string::npos);
    CHECK(outcome.error->category == FailureCategory::Unavailable);
    CHECK(outcome.summary == "HTTP 429 (retry after 120 s)");
}

TEST_CASE("search classifies availability failures and keeps unsupported filters recoverable",
          "[web.search.domain]") {
    SearchResponse response;
    for (const auto error : {SearchFailure::NotConfigured, SearchFailure::RateLimited,
                             SearchFailure::Timeout, SearchFailure::NetworkError,
                             SearchFailure::ProviderUnavailable, SearchFailure::ProviderRejected,
                             SearchFailure::InvalidResponse, SearchFailure::ResponseTooLarge}) {
        response = SearchResponse::failure(error);
        const auto result = makeSearchFailure(response);
        REQUIRE(result.error);
        CHECK(result.error->category == FailureCategory::Unavailable);
        CHECK_FALSE(result.error->message.empty());
    }
    response = SearchResponse::failure(SearchFailure::UnsupportedFilter);
    response.detail = "category,time_range";
    response.unsupported_fields = {"time_range;secret=hidden"};
    auto result = makeSearchFailure(response);
    REQUIRE(result.error);
    CHECK(result.error->category == FailureCategory::Unspecified);
    CHECK_FALSE(result.summary);
    response.unsupported_fields = {"category", "time_range"};
    result = makeSearchFailure(response);
    CHECK(result.summary == "category,time_range");
}

TEST_CASE("public search diagnostics never parse technical details", "[web.search.domain]") {
    auto response = SearchResponse::failure(SearchFailure::RateLimited);
    response.detail = "HTTP 503; cooldown_seconds=999; secret=hidden";
    const auto result = makeSearchFailure(response);
    CHECK_FALSE(result.summary);
}
