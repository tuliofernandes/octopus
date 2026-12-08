#pragma once

#include "../engine.hpp"

#include <nlohmann/json.hpp>
#include <string>

namespace octopus::tool::web_search {

std::string validateArguments(const nlohmann::json &args);
std::string validateResponseMetadata(const SearchResponse &response);
bool validSourceMetadata(const Source &source);
bool validDate(const std::string &value);
bool validUrl(const std::string &value);

} /* namespace octopus::tool::web_search */
