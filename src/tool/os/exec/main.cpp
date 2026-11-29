#include "octopus/tool/module.hpp"
#include "process.hpp"

#include <system_error>

namespace {

octopus::tool::Outcome execute(const nlohmann::json &args,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *sink) {
    try {
        return octopus::tool::os_exec::run(
            {"/bin/sh", {"-c", args.at("command").get<std::string>()}}, cancel, sink);
    } catch (const std::system_error &error) {
        return octopus::tool::Outcome::failure(octopus::tool::DomainError::make(
            "process_error", "Process operation failed", error.what()));
    }
}

octopus::tool::ActivityDescriptor label(const nlohmann::json &args) {
    return {"Running", args.at("command").get<std::string>()};
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module = [] {
        octopus::tool::ToolModule ops{};
        ops.version = octopus::tool::kToolModuleVersion;
        ops.execute = execute;
        ops.label = label;
        return ops;
    }();
    return &module;
}
