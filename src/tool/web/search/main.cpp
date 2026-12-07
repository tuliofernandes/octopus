#include "composition.hpp"
#include "octopus/tool/module.hpp"
#include "search.hpp"

namespace {

void *create() {
    return new octopus::tool::web_search::SearchDependencies(
        octopus::tool::web_search::composeSearch());
}

void destroy(void *state) {
    delete static_cast<octopus::tool::web_search::SearchDependencies *>(state);
}

octopus::tool::Outcome execute(void *state, const nlohmann::json &args,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *) {
    auto &dependencies = *static_cast<octopus::tool::web_search::SearchDependencies *>(state);
    return octopus::tool::web_search::run(args, *dependencies.engine, cancel);
}

octopus::tool::ActivityDescriptor label(const nlohmann::json &args) {
    return {"Searching web", args.at("query").get<std::string>()};
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module = [] {
        octopus::tool::ToolModule m{};
        m.version = octopus::tool::kToolModuleVersion;
        m.create = create;
        m.destroy = destroy;
        m.execute_stateful = execute;
        m.label = label;
        m.validate_semantics = octopus::tool::web_search::validate;
        return m;
    }();
    return &module;
}
