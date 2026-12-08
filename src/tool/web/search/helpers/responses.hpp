#pragma once

#include "../engine.hpp"
#include "octopus/tool/tool.hpp"

namespace octopus::tool::web_search {

Outcome makeSearchSuccess(const SearchRequest &request, SearchResponse response);

} /* namespace octopus::tool::web_search */
