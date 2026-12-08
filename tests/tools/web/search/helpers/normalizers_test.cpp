#include "../../../../../src/tool/web/search/helpers/normalizers.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

TEST_CASE("search canonical keys tolerate invalid proposals and share domain defaults",
          "[web.search.domain]") {
    CHECK(proposalKey({{"query", "q"}, {"country", "br"}}) ==
          proposalKey(
              {{"query", "q"}, {"country", "BR"}, {"category", "general"}, {"max_results", 5}}));
    CHECK(proposalKey({{"query", "q"}}) != proposalKey({{"query", "other"}}));
    CHECK(normalizeRequest({{"query", "ciência"}, {"country", "br"}}).country == "BR");
    CHECK_NOTHROW(proposalKey(42));
    CHECK_NOTHROW(proposalKey({{"query", 7}, {"country", nullptr}}));
}
