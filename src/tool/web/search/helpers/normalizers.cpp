#include "normalizers.hpp"

namespace octopus::tool::web_search {

namespace {

nlohmann::json canonicalArguments(nlohmann::json args) {
    if (args.is_object()) {
        if (!args.contains("category"))
            args["category"] = "general";
        if (!args.contains("max_results"))
            args["max_results"] = 5;
        if (args.contains("country") && args["country"].is_string()) {
            auto country = args["country"].get<std::string>();
            for (auto &c : country)
                if (c >= 'a' && c <= 'z')
                    c = static_cast<char>(c - 'a' + 'A');
            args["country"] = std::move(country);
        }
    }
    return args;
}

} /* namespace */

std::string proposalKey(const nlohmann::json &args) {
    return canonicalArguments(args).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

SearchRequest normalizeRequest(const nlohmann::json &input) {
    const auto args = canonicalArguments(input);
    SearchRequest request;
    request.query = args.at("query").get<std::string>();
    request.max_results = args.value("max_results", 5);
    request.category = args.value("category", std::string("general"));
    if (args.contains("language"))
        request.language = args.at("language").get<std::string>();
    if (args.contains("country")) {
        request.country = args.at("country").get<std::string>();
    }
    if (args.contains("time_range"))
        request.time_range = args.at("time_range").get<std::string>();
    return request;
}

} /* namespace octopus::tool::web_search */
