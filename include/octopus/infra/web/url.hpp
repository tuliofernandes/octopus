#pragma once
#include <optional>
#include <string>

namespace octopus::infra::web {
std::optional<std::string> urlHost(const std::string &url);
} /* namespace octopus::infra::web */
