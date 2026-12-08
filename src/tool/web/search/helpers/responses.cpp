#include "responses.hpp"

#include "errors.hpp"
#include "validators.hpp"

#include <set>

namespace octopus::tool::web_search {

namespace {

void shorten(std::string &s) {
    auto n = s.size() / 2;
    while (n && (static_cast<unsigned char>(s[n]) & 0xc0) == 0x80)
        --n;
    s.resize(n);
}

void boundOutputSize(nlohmann::json &output) {
    while (output.dump().size() > 16384 && !output["results"].empty()) {
        output["truncated"] = true;
        auto &last = output["results"].back();
        if (!last["snippets"].empty() &&
            last["snippets"].back().get_ref<const std::string &>().size() > 64) {
            auto text = last["snippets"].back().get<std::string>();
            shorten(text);
            last["snippets"].back() = std::move(text);
        } else
            output["results"].erase(output["results"].size() - 1);
    }
}

} /* namespace */

Outcome makeSearchSuccess(const SearchRequest &request, SearchResponse response) {
    const auto diagnostic = validateResponseMetadata(response);
    if (!diagnostic.empty())
        return makeSearchFailure(SearchFailure::InvalidResponse, diagnostic);
    const auto basis = response.recency_basis == RecencyBasis::Upstream      ? "upstream"
                       : response.recency_basis == RecencyBasis::Publication ? "publication"
                                                                             : "none";
    nlohmann::json output = {
        {"provider", response.provider},         {"query", request.query},
        {"retrieved_at", response.retrieved_at}, {"recency_basis", basis},
        {"partial", response.partial},           {"results", nlohmann::json::array()},
        {"truncated", response.truncated}};
    if (response.search_origin) {
        output["search_origin"] = *response.search_origin;
        output["http_status"] = response.http_status;
        output["http_attempts"] = response.http_attempts;
    }
    std::set<std::string> urls;
    for (auto &source : response.results) {
        if (!validSourceMetadata(source))
            return makeSearchFailure(SearchFailure::InvalidResponse, "Invalid source metadata");
        if (!urls.insert(source.url).second)
            continue;
        if (output["results"].size() >= static_cast<std::size_t>(request.max_results)) {
            output["truncated"] = true;
            break;
        }
        nlohmann::json row = {{"title", source.title},
                              {"url", source.url},
                              {"snippets", source.snippets},
                              {"published_at", source.published_at
                                                   ? nlohmann::json(*source.published_at)
                                                   : nlohmann::json(nullptr)},
                              {"updated_at", source.updated_at ? nlohmann::json(*source.updated_at)
                                                               : nlohmann::json(nullptr)}};
        output["results"].push_back(std::move(row));
    }
    boundOutputSize(output);
    std::optional<std::string> summary;
    if (response.primary_failure)
        summary = "fallback used; primary: " + describeSearchDiagnostic(*response.primary_failure);
    auto outcome = Outcome::success(std::move(output), std::move(summary));
    for (const auto &row : outcome.output->at("results")) {
        outcome.evidence.push_back(
            {row["snippets"].empty() ? std::string{} : row["snippets"][0].get<std::string>(),
             row["url"].get<std::string>(), row["title"].get<std::string>()});
    }
    return outcome;
}

} /* namespace octopus::tool::web_search */
