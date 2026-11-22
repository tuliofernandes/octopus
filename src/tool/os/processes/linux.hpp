#pragma once

#include "octopus/tool/tool.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace octopus::tool::os_processes {

struct ProcessCounters {
    std::uint64_t pid;
    std::string name;
    std::uint64_t user_ticks, system_ticks, start_ticks, resident_pages;
};

struct ProcessMetrics {
    std::uint64_t memory_bytes;
    double memory_percent, cpu_percent;
};

std::optional<ProcessCounters> parseProcessStat(std::string_view text);
std::optional<ProcessMetrics> processMetrics(const ProcessCounters &counters, double uptime,
                                             long ticks, long page_size, std::uint64_t total_bytes);
Outcome collect(const nlohmann::json &args, const core::CancellationToken *cancel);

} /* namespace octopus::tool::os_processes */
