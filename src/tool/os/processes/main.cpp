#include "linux.hpp"
#include "octopus/tool/module.hpp"

#include <string>

namespace {

std::string validate(const nlohmann::json &) { return {}; }

octopus::tool::Outcome execute(const nlohmann::json &args,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *) {
    return octopus::tool::os_processes::collect(args, cancel);
}

octopus::tool::ActivityDescriptor label(const nlohmann::json &args) {
    return {"Inspecting", "processes by " + args.at("sort_by").get<std::string>()};
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module{octopus::tool::kToolModuleVersion, validate,
                                                  execute, label};
    return &module;
}
