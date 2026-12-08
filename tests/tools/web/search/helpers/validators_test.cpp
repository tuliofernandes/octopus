#include "../../../../../src/tool/web/search/helpers/validators.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace octopus::tool;
using namespace octopus::tool::web_search;

TEST_CASE("search validators enforce argument and metadata bounds", "[web.search.domain]") {
    CHECK_FALSE(validateArguments({{"query", std::string("\xc0\xaf", 2)}}).empty());
    CHECK_FALSE(validateArguments({{"query", std::string(601, 'x')}}).empty());
    CHECK(validateArguments({{"query", "ciência"}, {"country", "br"}, {"language", "pt"}}).empty());
    CHECK_FALSE(validDate("2026-12-06T12:00:00"));
    CHECK_FALSE(validDate("2026-13-06"));
    CHECK(validDate("2024-02-29"));
    CHECK_FALSE(validUrl("https://user:secret@example.org/"));
    CHECK_FALSE(validUrl("javascript:alert(1)"));
    CHECK(validUrl("https://example.org/fact"));
}
