#include "octopus/infra/web/http.hpp"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>

using namespace octopus::infra::web;

TEST_CASE("HTTPS POST preserves bytes and isolates the next GET", "[web.search.http]") {
    const auto *url = std::getenv("OCTOPUS_TEST_HTTPS_URL");
    const auto *ca = std::getenv("OCTOPUS_TEST_HTTPS_CA");
    if (!url || !ca)
        SKIP("Run web-search-http-fixture CTest");
    auto http = makeHttpTransport(HttpOptions{ca});
    HttpRequest request;
    request.url = std::string(url) + "/post";
    request.headers = {{"Content-Type", "application/json"}, {"X-Tavily-Access-Mode", "keyless"}};
    request.body = R"({"query":"C++ & ciência","max_results":1})";
    const auto response = http->post(request, nullptr);
    REQUIRE(response.error == HttpFailure::None);
    REQUIRE(response.status == 200);
    CHECK(response.body == request.body);

    HttpRequest get;
    get.url = std::string(url) + "/ok";
    get.headers = {{"Accept", "application/json, text/html;q=0.9"},
                   {"Accept-Language", "en"},
                   {"User-Agent", "Octopus/1.0"}};
    REQUIRE(http->get(get, nullptr).status == 200);
    request.url = std::string(url) + "/post/compressed_oversize";
    CHECK(http->post(request, nullptr).error == HttpFailure::ResponseTooLarge);
    request.url = std::string(url) + "/post/delay";
    request.timeout_ms = 120;
    const auto start = std::chrono::steady_clock::now();
    CHECK(http->post(request, nullptr).error == HttpFailure::Timeout);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(600));
    request.timeout_ms = 0;
    CHECK(http->post(request, nullptr).error == HttpFailure::Timeout);
    request.timeout_ms = -1;
    CHECK(http->post(request, nullptr).error == HttpFailure::Timeout);
    get.url = std::string(url) + "/delay";
    get.timeout_ms = 120;
    CHECK(http->get(get, nullptr).error == HttpFailure::Timeout);
    get.timeout_ms = 0;
    CHECK(http->get(get, nullptr).error == HttpFailure::Timeout);
    get.url = std::string(url) + "/ok";
    get.timeout_ms.reset();
    CHECK(http->get(get, nullptr).status == 200);

    struct Token : octopus::core::CancellationToken {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        bool isCancellationRequested() const noexcept override {
            return std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(120);
        }
    } token;

    request.timeout_ms.reset();
    CHECK(http->post(request, &token).cancelled);
}
