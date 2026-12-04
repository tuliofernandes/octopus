#include "tool/support/conformance.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("conformance detects a real module with incompatible output",
          "[tool-conformance-fixture]") {
    using namespace octopus;
    test::checkConformance(CONFORMANCE_FIXTURE_ROOT, "test.invalid_output",
                           {{"invalid output", nlohmann::json::object(), tool::Status::Failure,
                             [](const tool::Result &result) {
                                 CHECK_FALSE(result.output);
                                 REQUIRE(result.error);
                                 CHECK(result.error->code == "contract_violation");
                             }},
                            {"invalid arguments", 42, tool::Status::InvalidArguments}});
}
