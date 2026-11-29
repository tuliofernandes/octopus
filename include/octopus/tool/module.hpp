#pragma once

#include "octopus/tool/tool.hpp"

#include <nlohmann/json.hpp>
#include <string>

namespace octopus::tool {

/* Tool modules must be built with the same C++ ABI and dependencies as Octopus. */
struct ToolModule {
    unsigned version;
    /* Arguments are validated and authorized; cancellation and sink are borrowed synchronously. */
    Outcome (*execute)(const nlohmann::json &, const core::CancellationToken *, ActivitySink *);
    ActivityDescriptor (*label)(const nlohmann::json &) = nullptr;
    /* Optional rules that cannot be expressed in the parameter schema. */
    std::string (*validate_semantics)(const nlohmann::json &) = nullptr;
};

using ToolModuleEntry = const ToolModule *(*)();
inline constexpr unsigned kToolModuleVersion = 4;

} /* namespace octopus::tool */
