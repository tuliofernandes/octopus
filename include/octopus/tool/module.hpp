#pragma once

#include "octopus/tool/tool.hpp"

#include <nlohmann/json.hpp>
#include <string>

namespace octopus::tool {

/* Tool modules must be built with the same C++ ABI and dependencies as Octopus. */
struct ToolModule {
    unsigned version;
    /* Arguments are validated and authorized; cancellation and sink are borrowed synchronously. */
    Outcome (*execute)(const nlohmann::json &, const core::CancellationToken *, ActivitySink *,
                       const infra::os::ExecutionContext *);
    ActivityDescriptor (*label)(const nlohmann::json &) = nullptr;
    /* Optional rules that cannot be expressed in the parameter schema. */
    std::string (*validate_semantics)(const nlohmann::json &) = nullptr;
    /* A stateful module creates one context per loaded registry. */
    void *(*create)() = nullptr;
    void (*destroy)(void *) = nullptr;
    Outcome (*execute_stateful)(void *, const nlohmann::json &, const core::CancellationToken *,
                                ActivitySink *, const infra::os::ExecutionContext *) = nullptr;
    /* Pure canonicalization of valid or invalid arguments; no execution or authorization. */
    std::string (*proposal_key)(const nlohmann::json &) = nullptr;
};

using ToolModuleEntry = const ToolModule *(*)();
inline constexpr unsigned kToolModuleVersion = 7;

} /* namespace octopus::tool */
