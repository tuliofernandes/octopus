#include "../../../../src/tool/web/search/composition.hpp"
#include "../../../../src/tool/web/search/helpers/errors.hpp"
#include "../../../../src/tool/web/search/helpers/responses.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

namespace {

struct FakeEngine : SearchEngine {
    SearchResponse response;
    int calls = 0;
    SearchRequest received;
    SearchDeadline deadline;
    std::function<void()> on_call;

    SearchResponse search(const SearchRequest &request,
                          const octopus::core::CancellationToken *cancel) override {
        return searchWithDeadline(request, cancel, SearchDeadline::max());
    }

    SearchResponse searchWithDeadline(const SearchRequest &request,
                                      const octopus::core::CancellationToken *,
                                      SearchDeadline limit) override {
        ++calls;
        received = request;
        deadline = limit;
        if (on_call)
            on_call();
        return response;
    }
};

SearchResponse success(const char *provider) {
    auto result = SearchResponse::success({{"title", "https://example.org/", {"evidence"}, {}, {}}},
                                          "2026-12-08T12:00:00Z");
    result.provider = provider;
    result.search_origin = "https://example.org:443";
    result.http_status = 200;
    result.http_attempts = 1;
    return result;
}

} /* namespace */

TEST_CASE("composite prefers primary and treats an empty search as success",
          "[web.search.composite]") {
    auto primary = std::make_unique<FakeEngine>();
    auto fallback = std::make_unique<FakeEngine>();
    auto *first = primary.get();
    auto *second = fallback.get();
    first->response = success("primary");
    second->response = success("fallback");
    CompositeSearch engine(std::move(primary), std::move(fallback));
    SearchRequest request;
    request.query = "x";
    auto result = engine.search(request, nullptr);
    CHECK(result.provider == "primary");
    CHECK(result.http_attempts == 1);
    CHECK(second->calls == 0);
    first->response.results.clear();
    result = engine.search(request, nullptr);
    CHECK(result.error == SearchFailure::None);
    CHECK(result.results.empty());
    CHECK(second->calls == 0);
}

TEST_CASE("composite fallback preserves filters and counts attempts", "[web.search.composite]") {
    auto primary = std::make_unique<FakeEngine>();
    auto fallback = std::make_unique<FakeEngine>();
    auto *first = primary.get();
    auto *second = fallback.get();
    first->response = SearchResponse::failure(SearchFailure::RateLimited);
    first->response.http_status = 429;
    first->response.http_attempts = 1;
    second->response = success("fallback");
    CompositeSearch engine(std::move(primary), std::move(fallback));
    SearchRequest request;
    request.query = "x";
    request.language = "pt";
    request.time_range = "day";
    auto result = engine.search(request, nullptr);
    REQUIRE(result.error == SearchFailure::None);
    CHECK(result.provider == "fallback");
    CHECK(result.http_attempts == 2);
    CHECK(second->received.language == "pt");
    CHECK(second->received.time_range == "day");
    const auto outcome = makeSearchSuccess(request, result);
    CHECK(outcome.output->at("provider") == "fallback");
    CHECK(outcome.output->at("http_attempts") == 2);
    REQUIRE(outcome.summary);
    CHECK(outcome.summary->find("fallback") != std::string::npos);
    CHECK(outcome.evidence[0].text == "evidence");
}

TEST_CASE("composite validates primary metadata before deciding fallback",
          "[web.search.composite]") {
    for (const auto &bad_url : {false, true}) {
        auto primary = std::make_unique<FakeEngine>();
        auto fallback = std::make_unique<FakeEngine>();
        auto *first = primary.get();
        auto *second = fallback.get();
        first->response = success("primary");
        if (bad_url)
            first->response.results[0].url = "javascript:alert(1)";
        else
            first->response.retrieved_at = "invalid";
        second->response = success("fallback");
        CompositeSearch engine(std::move(primary), std::move(fallback));
        const auto result = engine.search(SearchRequest{}, nullptr);
        CHECK(result.provider == "fallback");
        CHECK(second->calls == 1);
    }
}

TEST_CASE("composite reports two failures without inspecting details", "[web.search.composite]") {
    auto primary = std::make_unique<FakeEngine>();
    auto fallback = std::make_unique<FakeEngine>();
    primary->response = SearchResponse::failure(SearchFailure::NetworkError);
    primary->response.http_attempts = 1;
    primary->response.detail = "secret=not-a-diagnostic";
    fallback->response = SearchResponse::failure(SearchFailure::UnsupportedFilter);
    fallback->response.unsupported_fields = {"language"};
    CompositeSearch engine(std::move(primary), std::move(fallback));
    auto response = engine.search(SearchRequest{}, nullptr);
    CHECK(response.error == SearchFailure::NetworkError);
    CHECK(response.http_attempts == 1);
    const auto outcome = makeSearchFailure(response);
    REQUIRE(outcome.summary);
    CHECK(outcome.summary->find("secret") == std::string::npos);
    CHECK(outcome.summary->find("language") != std::string::npos);
}

TEST_CASE("composite stops for unsupported input, cancellation and exhausted deadline",
          "[web.search.composite]") {
    auto primary = std::make_unique<FakeEngine>();
    auto fallback = std::make_unique<FakeEngine>();
    auto *first = primary.get();
    auto *second = fallback.get();
    auto now = std::chrono::steady_clock::time_point{};
    CompositeSearch engine(std::move(primary), std::move(fallback), [&] { return now; });
    first->response = SearchResponse::failure(SearchFailure::UnsupportedFilter);
    CHECK(engine.search(SearchRequest{}, nullptr).error == SearchFailure::UnsupportedFilter);
    CHECK(second->calls == 0);
    first->response = {};
    first->response.cancelled = true;
    CHECK(engine.search(SearchRequest{}, nullptr).cancelled);
    CHECK(second->calls == 0);
    first->response = SearchResponse::failure(SearchFailure::Timeout);
    first->response.http_attempts = 1;
    first->on_call = [&] { now += std::chrono::seconds(25); };
    CHECK(engine.search(SearchRequest{}, nullptr).error == SearchFailure::Timeout);
    CHECK(second->calls == 0);
}

TEST_CASE("composite shares its total deadline between engines", "[web.search.composite]") {
    auto primary = std::make_unique<FakeEngine>();
    auto fallback = std::make_unique<FakeEngine>();
    auto *first = primary.get();
    auto *second = fallback.get();
    auto now = SearchDeadline{};
    first->response = SearchResponse::failure(SearchFailure::Timeout);
    first->response.http_attempts = 1;
    first->on_call = [&] { now += std::chrono::seconds(10); };
    second->response = success("fallback");
    CompositeSearch engine(std::move(primary), std::move(fallback), [&] { return now; });
    const auto result = engine.search(SearchRequest{}, nullptr);
    CHECK(result.error == SearchFailure::None);
    CHECK(first->deadline == SearchDeadline{} + std::chrono::seconds(25));
    CHECK(second->deadline == SearchDeadline{} + std::chrono::seconds(25));
    CHECK(second->deadline - now == std::chrono::seconds(15));
}

TEST_CASE("composite retains zero HTTP attempts during primary cooldown",
          "[web.search.composite]") {
    auto primary = std::make_unique<FakeEngine>();
    auto fallback = std::make_unique<FakeEngine>();
    primary->response = SearchResponse::failure(SearchFailure::RateLimited);
    primary->response.cooldown_seconds = 42;
    fallback->response = success("fallback");
    CompositeSearch engine(std::move(primary), std::move(fallback));
    const auto response = engine.search(SearchRequest{}, nullptr);
    CHECK(response.http_attempts == 1);
    REQUIRE(response.primary_failure);
    CHECK(response.primary_failure->cooldown_seconds == 42);
}

TEST_CASE("composite does not start fallback after cancellation", "[web.search.composite]") {
    struct Token : octopus::core::CancellationToken {
        bool cancelled = false;

        bool isCancellationRequested() const noexcept override { return cancelled; }
    } token;

    auto primary = std::make_unique<FakeEngine>();
    auto fallback = std::make_unique<FakeEngine>();
    auto *second = fallback.get();
    primary->response = SearchResponse::failure(SearchFailure::NetworkError);
    primary->on_call = [&] { token.cancelled = true; };
    CompositeSearch engine(std::move(primary), std::move(fallback));
    CHECK(engine.search(SearchRequest{}, &token).cancelled);
    CHECK(second->calls == 0);
}
