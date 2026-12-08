#pragma once

#include "../engine.hpp"
#include "octopus/tool/tool.hpp"

namespace octopus::tool::web_search {

std::string describeSearchDiagnostic(const SearchDiagnostic &diagnostic);
Outcome makeSearchFailure(const SearchResponse &response);
Outcome makeSearchFailure(SearchFailure failure, std::optional<std::string> details = std::nullopt);
Outcome makeInvalidSearchRequest();

} /* namespace octopus::tool::web_search */
