#pragma once
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace octopus::infra::web {
std::uint64_t retrySeconds(const std::optional<std::string> &header,
                           std::chrono::system_clock::time_point wall);
} /* namespace octopus::infra::web */
