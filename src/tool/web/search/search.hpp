#pragma once

#include "engine.hpp"
#include "octopus/tool/tool.hpp"

namespace octopus::tool::web_search {

std::string validate(const nlohmann::json &args);
SearchRequest normalize(const nlohmann::json &args);
Outcome run(const nlohmann::json &args, SearchEngine &engine,
            const core::CancellationToken *cancel);
bool validDate(const std::string &value);
bool validUrl(const std::string &value);
std::string utcNow();

} /* namespace octopus::tool::web_search */
