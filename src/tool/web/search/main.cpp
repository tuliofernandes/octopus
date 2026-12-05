#include "octopus/tool/module.hpp"
#include "perplexity.hpp"
#include "search.hpp"

namespace {

octopus::tool::Outcome execute(const nlohmann::json &args,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *) {
    octopus::tool::web_search::CurlHttpTransport http;
    octopus::tool::web_search::PerplexitySearchEngine engine(http);
    return octopus::tool::web_search::run(args, engine, cancel);
}

octopus::tool::ActivityDescriptor label(const nlohmann::json &args) {
    return {"Searching web", args.at("query").get<std::string>()};
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module = [] {
        octopus::tool::ToolModule m{};
        m.version = octopus::tool::kToolModuleVersion;
        m.execute = execute;
        m.label = label;
        m.validate_semantics = octopus::tool::web_search::validate;
        return m;
    }();
    return &module;
}
