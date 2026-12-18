#include "octopus/tool/module.hpp"

#include <random>

namespace {

octopus::tool::Outcome execute(const nlohmann::json &, const octopus::core::CancellationToken *,
                               octopus::tool::ActivitySink *,
                               const octopus::infra::os::ExecutionContext *) {
    std::random_device seed;
    std::mt19937 generator(seed());
    std::uniform_int_distribution<int> distribution(1000, 99999);
    return octopus::tool::Outcome::success("Hello, world! Random number " +
                                           std::to_string(distribution(generator)));
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module = [] {
        octopus::tool::ToolModule ops{};
        ops.version = octopus::tool::kToolModuleVersion;
        ops.execute = execute;
        return ops;
    }();
    return &module;
}
