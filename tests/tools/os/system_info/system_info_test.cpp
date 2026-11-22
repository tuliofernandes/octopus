#include "octopus/tool/tool.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sys/utsname.h>

using namespace octopus::tool;

TEST_CASE("os.system_info distinguishes operating system distribution from kernel") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    const auto result =
        Executor(registry, policy).execute({"system", "os.system_info", nlohmann::json::object()});
    REQUIRE(result.status == Status::Success);
    struct utsname actual{};
    REQUIRE(uname(&actual) == 0);
    CHECK(result.output.at("kernel").at("name") == actual.sysname);
    CHECK(result.output.at("kernel").at("release") == actual.release);
    CHECK(result.output.at("kernel").at("architecture") == actual.machine);
    REQUIRE(result.output.contains("distribution"));
    if (!result.output.at("distribution").is_null()) {
        CHECK(result.output.at("distribution").contains("pretty_name"));
        CHECK(result.output.at("distribution").contains("version_id"));
    }
}
