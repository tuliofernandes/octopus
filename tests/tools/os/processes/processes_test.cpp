#include "octopus/tool/tool.hpp"
#include "tool/os/processes/linux.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unistd.h>

using namespace octopus::tool;

TEST_CASE("os.processes validates sorting and returns bounded ordered process metrics") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    CHECK(executor.execute({"invalid", "os.processes", {{"sort_by", "invalid"}, {"limit", 10}}})
              .status == Status::InvalidArguments);
    CHECK(executor.execute({"invalid", "os.processes", {{"sort_by", "memory"}, {"limit", 0}}})
              .status == Status::InvalidArguments);
#ifdef __linux__
    for (const char *sort : {"memory", "cpu"}) {
        auto result =
            executor.execute({"list", "os.processes", {{"sort_by", sort}, {"limit", 10}}});
        REQUIRE(result.status == Status::Success);
        CHECK(result.output.at("cpu_percent_basis") == "lifetime_average_one_core");
        const auto &processes = result.output.at("processes");
        REQUIRE(processes.is_array());
        CHECK(processes.size() <= 10);
        double previous = std::numeric_limits<double>::infinity();
        const char *metric = std::string(sort) == "memory" ? "memory_percent" : "cpu_percent";
        for (const auto &process : processes) {
            CHECK(process.at("pid").get<int>() > 0);
            CHECK_FALSE(process.at("name").get<std::string>().empty());
            const auto value = process.at(metric).get<double>();
            CHECK(std::isfinite(value));
            CHECK(value >= 0);
            CHECK(value <= previous);
            previous = value;
        }
    }
#else
    CHECK(
        executor.execute({"list", "os.processes", {{"sort_by", "memory"}, {"limit", 10}}}).status ==
        Status::Failure);
#endif
}

TEST_CASE("Linux process stat parser handles parentheses and rejects truncated data") {
    using octopus::tool::os_processes::parseProcessStat;
    const auto process =
        parseProcessStat("42 (odd ) name) S 0 0 0 0 0 0 0 0 0 0 200 100 0 0 0 0 0 0 500 4096 42");
    REQUIRE(process.has_value());
    CHECK(process->pid == 42);
    CHECK(process->name == "odd ) name");
    CHECK(process->user_ticks == 200);
    CHECK(process->system_ticks == 100);
    CHECK(process->start_ticks == 500);
    CHECK(process->resident_pages == 42);
    CHECK_FALSE(parseProcessStat("42 (broken) S 0 0"));
    CHECK_FALSE(parseProcessStat("42 (broken S 0 0"));
}

TEST_CASE("Linux process metrics use lifetime CPU and resident percentage") {
    using namespace octopus::tool::os_processes;
    const ProcessCounters counters{42, "sample", 200, 100, 500, 42};
    const auto values = processMetrics(counters, 20.0, 100, 4096, 1720320);
    REQUIRE(values.has_value());
    CHECK(values->memory_bytes == 172032);
    CHECK(values->memory_percent == 10.0);
    CHECK(values->cpu_percent == 20.0);
    CHECK_FALSE(processMetrics(counters, 5.0, 100, 4096, 1720320));
    CHECK_FALSE(processMetrics(counters, 20.0, 0, 4096, 1720320));
    CHECK_FALSE(processMetrics(counters, 20.0, 100, 0, 1720320));
    CHECK_FALSE(processMetrics(counters, 20.0, 100, 4096, 0));
}
