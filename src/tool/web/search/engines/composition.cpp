#include "../composition.hpp"

#include "../transport/curl.hpp"
#include "searxng/searxng.hpp"

#include <charconv>
#include <cstdlib>
#include <string_view>

namespace octopus::tool::web_search {

SearxngHostSettings resolveSearxngSettings(const char *list, const char *single,
                                           const char *cooldown) {
    SearxngHostSettings settings;
    if (list) {
        const std::string values(list);
        std::size_t begin = 0;
        while (begin <= values.size() && settings.endpoints.size() <= 20) {
            const auto end = values.find(',', begin);
            settings.endpoints.push_back(values.substr(begin, end - begin));
            if (end == std::string::npos)
                break;
            begin = end + 1;
        }
    } else {
        settings.endpoints.push_back(single ? single : "https://search.lumy.live/search");
    }
    settings.endpoints = resolveSearxngEndpoints(std::move(settings.endpoints));
    if (cooldown) {
        const std::string_view text(cooldown);
        unsigned value = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && value >= 1 &&
            value <= 3600)
            settings.fallback = std::chrono::seconds(value);
    }
    return settings;
}

SearchDependencies composeSearch() {
    const auto settings = resolveSearxngSettings(std::getenv("OCTOPUS_SEARXNG_URLS"),
                                                 std::getenv("OCTOPUS_SEARXNG_URL"),
                                                 std::getenv("OCTOPUS_SEARXNG_COOLDOWN_SECONDS"));
    const auto *ca_bundle = std::getenv("OCTOPUS_SEARXNG_CA_BUNDLE");
    HttpOptions options;
    if (ca_bundle)
        options.ca_file = ca_bundle;
    auto transport = std::make_unique<CurlHttpTransport>(std::move(options));
    auto engine =
        std::make_unique<SearxngPool>(*transport, settings.endpoints, SearxngPool::SteadyClock{},
                                      SearxngPool::WallClock{}, settings.fallback);
    return {std::move(transport), std::move(engine)};
}

} /* namespace octopus::tool::web_search */
