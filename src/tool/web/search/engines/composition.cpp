#include "../composition.hpp"

#include "../transport/curl.hpp"
#include "duckduckgo/duckduckgo.hpp"

namespace octopus::tool::web_search {

SearchDependencies composeSearch() {
    auto transport = std::make_unique<CurlHttpTransport>();
    auto engine = std::make_unique<DuckDuckGoLite>(*transport);
    return {std::move(transport), std::move(engine)};
}

} /* namespace octopus::tool::web_search */
