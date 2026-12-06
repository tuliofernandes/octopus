#include "../composition.hpp"

#include "../transport/curl.hpp"
#include "searxng/searxng.hpp"

#include <cstdlib>

namespace octopus::tool::web_search {

SearchDependencies composeSearch() {
    const auto *override_url = std::getenv("OCTOPUS_SEARXNG_URL");
    const auto *ca_bundle = std::getenv("OCTOPUS_SEARXNG_CA_BUNDLE");
    HttpOptions options;
    if (ca_bundle)
        options.ca_file = ca_bundle;
    auto transport = std::make_unique<CurlHttpTransport>(std::move(options));
    auto engine = std::make_unique<SearxngSearchEngine>(
        *transport, SearxngConfig{override_url ? override_url : "https://search.lumy.live/search"});
    return {std::move(transport), std::move(engine)};
}

} /* namespace octopus::tool::web_search */
