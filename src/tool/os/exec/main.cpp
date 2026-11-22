#include "octopus/tool/module.hpp"
#include "process.hpp"

namespace {

std::string validate(const nlohmann::json &args) {
    if (args.at("program").get<std::string>().find('\0') != std::string::npos)
        return "program contains NUL";
    for (const auto &arg : args.at("args"))
        if (arg.get<std::string>().find('\0') != std::string::npos)
            return "argument contains NUL";
    return {};
}

octopus::tool::Outcome execute(const nlohmann::json &args,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *sink) {
    return octopus::tool::os_exec::run(
        {args.at("program").get<std::string>(), args.at("args").get<std::vector<std::string>>()},
        cancel, sink);
}

octopus::tool::ActivityDescriptor label(const nlohmann::json &args) {
    std::string text = args.at("program").get<std::string>();
    for (const auto &arg : args.at("args")) {
        const auto value = arg.get<std::string>();
        text += " " + (value.empty() ? std::string("<empty>") : value);
    }
    return {"Running", std::move(text)};
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module{octopus::tool::kToolModuleVersion, validate,
                                                  execute, label};
    return &module;
}
