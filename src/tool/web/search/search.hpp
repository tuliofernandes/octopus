#pragma once

#include "engine.hpp"
#include "octopus/tool/tool.hpp"

namespace octopus::tool::web_search {

Outcome run(const nlohmann::json &args, SearchEngine &engine,
            const core::CancellationToken *cancel);
} /* namespace octopus::tool::web_search */
