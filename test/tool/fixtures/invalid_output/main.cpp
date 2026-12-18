#include "octopus/tool/module.hpp"

namespace {

octopus::tool::Outcome execute(const nlohmann::json &, const octopus::core::CancellationToken *,
                               octopus::tool::ActivitySink *,
                               const octopus::infra::os::ExecutionContext *) {
    return octopus::tool::Outcome::success(42);
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module{octopus::tool::kToolModuleVersion, execute};
    return &module;
}
