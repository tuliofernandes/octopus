#include "octopus/tool/tool.hpp"
#include "tool/support/conformance.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace octopus::tool;

TEST_CASE("hello world meets its tool contract", "[tool-conformance][misc.hello_world]") {
    octopus::test::checkConformance(TOOL_RESOURCE_ROOT, "misc.hello_world",
                                    {{"greeting", nlohmann::json::object(), Status::Success,
                                      [](const Result &result) {
                                          REQUIRE(result.output);
                                          const auto greeting = result.output->get<std::string>();
                                          const std::string prefix = "Hello, world! Random number ";
                                          REQUIRE(greeting.rfind(prefix, 0) == 0);
                                          const auto digits = greeting.substr(prefix.size());
                                          REQUIRE_FALSE(digits.empty());
                                          REQUIRE(digits.find_first_not_of("0123456789") ==
                                                  std::string::npos);
                                          CHECK(std::stoi(digits) >= 1000);
                                          CHECK(std::stoi(digits) <= 99999);
                                      }},
                                     {"extra field", {{"extra", true}}, Status::InvalidArguments},
                                     {"non-object", 42, Status::InvalidArguments}});
}
