#include "octopus/infra/os/process.hpp"
#include "octopus/tool/module.hpp"

namespace {

octopus::tool::Outcome execute(const nlohmann::json &args,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *sink,
                               const octopus::infra::os::ExecutionContext *context) {
    using namespace octopus;
    const auto observer = [sink](infra::os::ProcessStream stream, std::string text) {
        if (sink)
            sink->update({stream == infra::os::ProcessStream::Stdout ? "stdout" : "stderr",
                          std::move(text)});
    };
    auto response = infra::os::runProcess(
        {"/bin/sh", {"-c", args.at("command").get<std::string>()}, context}, cancel, observer);
    if (const auto *error = std::get_if<infra::os::ProcessError>(&response))
        return tool::Outcome::failure(
            tool::DomainError::make("process_error", "Process operation failed", error->detail));
    auto &output = std::get<infra::os::ProcessOutput>(response);
    nlohmann::json result = {
        {"exit_code",
         output.exit_code ? nlohmann::json(*output.exit_code) : nlohmann::json(nullptr)},
        {"signal", output.signal ? nlohmann::json(*output.signal) : nlohmann::json(nullptr)},
        {"stdout", output.stdout_text},
        {"stderr", output.stderr_text},
        {"stdout_truncated", output.stdout_truncated},
        {"stderr_truncated", output.stderr_truncated},
        {"capture_incomplete", output.capture_incomplete}};
    if (output.cancelled && !output.exit_code && !output.signal)
        return tool::Outcome::cancelled(std::move(result), "Cancelled before launch");
    std::string summary = output.exit_code ? "Exit " + std::to_string(*output.exit_code)
                                           : "Signal " + std::to_string(output.signal.value_or(0));
    if (output.cancelled)
        return tool::Outcome::cancelled(std::move(result), std::move(summary));
    if (output.exit_code && *output.exit_code == 0) {
        auto outcome = tool::Outcome::success(std::move(result), std::move(summary));
        outcome.evidence.push_back({std::move(output.stdout_text)});
        return outcome;
    }
    auto error = tool::DomainError::make(output.exit_code ? "nonzero_exit" : "signalled",
                                         output.exit_code ? "Command exited with a nonzero status"
                                                          : "Command terminated by a signal",
                                         summary);
    return tool::Outcome::failure(std::move(error), std::move(result), std::move(summary));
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
