#include "search.hpp"

#include "helpers/errors.hpp"
#include "helpers/normalizers.hpp"
#include "helpers/responses.hpp"
#include "helpers/validators.hpp"

namespace octopus::tool::web_search {

Outcome run(const nlohmann::json &args, SearchEngine &engine,
            const core::CancellationToken *cancel) {
    if (!validateArguments(args).empty())
        return makeInvalidSearchRequest();
    if (cancel && cancel->isCancellationRequested())
        return Outcome::cancelled();
    const auto request = normalizeRequest(args);
    auto response = engine.search(request, cancel);
    if (response.cancelled || (cancel && cancel->isCancellationRequested()))
        return Outcome::cancelled();
    if (response.error != SearchFailure::None)
        return makeSearchFailure(response);
    return makeSearchSuccess(request, std::move(response));
}

} /* namespace octopus::tool::web_search */
