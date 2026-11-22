#include "linux.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <locale>
#include <sstream>
#include <unistd.h>
#include <vector>

namespace octopus::tool::os_processes {

namespace {

bool number(std::string_view text, std::uint64_t &value) {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

} /* namespace */

std::optional<ProcessCounters> parseProcessStat(std::string_view text) {
    const auto open = text.find(" (");
    const auto close = text.rfind(") ");
    if (open == std::string_view::npos || close == std::string_view::npos || close <= open + 2)
        return std::nullopt;
    ProcessCounters result{};
    if (!number(text.substr(0, open), result.pid) || result.pid == 0)
        return std::nullopt;
    result.name = std::string(text.substr(open + 2, close - open - 2));
    std::array<std::string_view, 22> fields{};
    auto rest = text.substr(close + 2);
    for (auto &field : fields) {
        const auto start = rest.find_first_not_of(' ');
        if (start == std::string_view::npos)
            return std::nullopt;
        rest.remove_prefix(start);
        const auto end = rest.find(' ');
        field = rest.substr(0, end);
        if (end == std::string_view::npos)
            rest = {};
        else
            rest.remove_prefix(end + 1);
    }
    if (fields[0].size() != 1 || !number(fields[11], result.user_ticks) ||
        !number(fields[12], result.system_ticks) || !number(fields[19], result.start_ticks) ||
        !number(fields[21], result.resident_pages))
        return std::nullopt;
    return result;
}

std::optional<ProcessMetrics> processMetrics(const ProcessCounters &counters, double uptime,
                                             long ticks, long page_size,
                                             std::uint64_t total_bytes) {
    if (ticks <= 0 || page_size <= 0 || total_bytes == 0 || !std::isfinite(uptime) ||
        counters.resident_pages >
            std::numeric_limits<std::uint64_t>::max() / static_cast<std::uint64_t>(page_size))
        return std::nullopt;
    const auto age = uptime - static_cast<double>(counters.start_ticks) / ticks;
    if (age <= 0 || !std::isfinite(age))
        return std::nullopt;
    const auto rss = counters.resident_pages * static_cast<std::uint64_t>(page_size);
    const auto cpu =
        (static_cast<double>(counters.user_ticks) + counters.system_ticks) / ticks / age * 100.0;
    const auto memory = static_cast<double>(rss) / total_bytes * 100.0;
    if (!std::isfinite(cpu) || !std::isfinite(memory))
        return std::nullopt;
    return ProcessMetrics{rss, memory, cpu};
}

#ifdef __linux__

namespace {

std::optional<std::string> readBounded(const std::filesystem::path &path, std::size_t limit) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return std::nullopt;
    std::string value(limit + 1, '\0');
    input.read(value.data(), static_cast<std::streamsize>(value.size()));
    const auto size = static_cast<std::size_t>(input.gcount());
    if (size > limit || input.bad())
        return std::nullopt;
    value.resize(size);
    return value;
}

struct Process {
    std::uint64_t pid, memory_bytes;
    std::string name;
    double memory_percent, cpu_percent;
};

} /* namespace */

octopus::tool::Outcome collect(const nlohmann::json &args,
                               const octopus::core::CancellationToken *cancel) {
    const auto memory_info = readBounded("/proc/meminfo", 65536);
    const auto uptime_info = readBounded("/proc/uptime", 256);
    if (!memory_info || !uptime_info)
        return {octopus::tool::Status::Failure,
                {{"error", "cannot read process metrics from procfs"}}};
    const auto memory_pos = memory_info->find("MemTotal:");
    if (memory_pos == std::string::npos)
        return {octopus::tool::Status::Failure, {{"error", "MemTotal unavailable"}}};
    std::istringstream mem(memory_info->substr(memory_pos + 9));
    mem.imbue(std::locale::classic());
    std::uint64_t memory_kib = 0;
    std::string unit;
    if (!(mem >> memory_kib >> unit) || unit != "kB" || memory_kib == 0 ||
        memory_kib > std::numeric_limits<std::uint64_t>::max() / 1024)
        return {octopus::tool::Status::Failure, {{"error", "invalid MemTotal"}}};
    const auto total_bytes = memory_kib * 1024;
    std::istringstream uptime_stream(*uptime_info);
    uptime_stream.imbue(std::locale::classic());
    double uptime = 0;
    const long ticks = sysconf(_SC_CLK_TCK);
    const long page_size = sysconf(_SC_PAGESIZE);
    if (!(uptime_stream >> uptime) || !std::isfinite(uptime) || uptime <= 0 || ticks <= 0 ||
        page_size <= 0)
        return {octopus::tool::Status::Failure, {{"error", "invalid process clock or uptime"}}};
    const auto limit = args.at("limit").get<std::size_t>();
    const bool sort_memory = args.at("sort_by") == "memory";
    const auto before = [sort_memory](const Process &a, const Process &b) {
        const double left = sort_memory ? a.memory_percent : a.cpu_percent;
        const double right = sort_memory ? b.memory_percent : b.cpu_percent;
        return left == right ? a.pid < b.pid : left > right;
    };
    std::vector<Process> best;
    std::size_t scanned = 0, skipped = 0;
    bool incomplete = false;
    std::error_code error;
    std::filesystem::directory_iterator it("/proc", error), end;
    if (error)
        return {octopus::tool::Status::Failure,
                {{"error", "cannot enumerate procfs"}, {"detail", error.message()}}};
    for (; it != end; it.increment(error)) {
        if (error) {
            incomplete = true;
            break;
        }
        if (cancel && cancel->isCancellationRequested())
            return {octopus::tool::Status::Cancelled, "cancelled"};
        const auto name = it->path().filename().string();
        std::uint64_t pid = 0;
        const auto parsed = std::from_chars(name.data(), name.data() + name.size(), pid);
        if (name.empty() || parsed.ec != std::errc{} || parsed.ptr != name.data() + name.size() ||
            pid == 0)
            continue;
        if (++scanned > 65536) {
            incomplete = true;
            break;
        }
        const auto stat = readBounded(it->path() / "stat", 16384);
        const auto counters =
            stat ? octopus::tool::os_processes::parseProcessStat(*stat) : std::nullopt;
        const auto metrics = counters
                                 ? processMetrics(*counters, uptime, ticks, page_size, total_bytes)
                                 : std::nullopt;
        if (!counters || counters->pid != pid || !metrics) {
            ++skipped;
            continue;
        }
        Process process{pid, metrics->memory_bytes, counters->name, metrics->memory_percent,
                        metrics->cpu_percent};
        const auto position = std::lower_bound(best.begin(), best.end(), process, before);
        if (position != best.end() || best.size() < limit) {
            best.insert(position, std::move(process));
            if (best.size() > limit)
                best.pop_back();
        }
    }
    if (error)
        incomplete = true;
    nlohmann::json processes = nlohmann::json::array();
    for (const auto &process : best)
        processes.push_back({{"pid", process.pid},
                             {"name", process.name},
                             {"cpu_percent", process.cpu_percent},
                             {"memory_percent", process.memory_percent},
                             {"memory_bytes", process.memory_bytes}});
    return {octopus::tool::Status::Success,
            {{"processes", processes},
             {"cpu_percent_basis", "lifetime_average_one_core"},
             {"memory_percent_basis", "resident_over_total"},
             {"source", "linux_procfs"},
             {"incomplete", incomplete || skipped != 0},
             {"skipped", skipped}}};
}

#else

octopus::tool::Outcome collect(const nlohmann::json &, const octopus::core::CancellationToken *) {
    return {octopus::tool::Status::Failure,
            {{"error", "process metrics unavailable on this platform"}}};
}

#endif

} /* namespace octopus::tool::os_processes */
