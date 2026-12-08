#pragma once

#include "../engine.hpp"

#include <nlohmann/json.hpp>

namespace octopus::tool::web_search {

SearchRequest normalizeRequest(const nlohmann::json &args);
std::string proposalKey(const nlohmann::json &args);

} /* namespace octopus::tool::web_search */
