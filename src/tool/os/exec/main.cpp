#include "octopus/tool/module.hpp"
#include "process.hpp"

namespace {

std::string validate(const nlohmann::json &args) {
    if (args.at("command").get<std::string>().find('\0') != std::string::npos)
        return "command contains NUL";
    return {};
}

octopus::tool::Outcome execute(const nlohmann::json &args,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *sink) {
    return octopus::tool::os_exec::run({"/bin/sh", {"-c", args.at("command").get<std::string>()}},
                                       cancel, sink);
}

octopus::tool::ActivityDescriptor label(const nlohmann::json &args) {
    return {"Running", args.at("command").get<std::string>()};
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module{octopus::tool::kToolModuleVersion, validate,
                                                  execute, label};
    return &module;
}
