#include "search_turn_policy.hpp"

#include <algorithm>

namespace octopus::chat {

ToolAdmission SearchTurnPolicy::admit(const tool::Call &call,
                                      const core::CancellationToken *cancel) {
    const auto reject = [&](std::string code, std::string message,
                            std::optional<std::string> details = std::nullopt,
                            bool notify = false) {
        return ToolAdmission{
            tool::Result{call.id, tool::Status::Failure, std::nullopt,
                         tool::Error{std::move(code), std::move(message), std::move(details)}},
            notify};
    };
    if (terminal_message_ && (call.identity == "web.search" || call.identity == "os.exec"))
        return reject(
            "web.search.service_unavailable",
            "Web search unavailable; further search and shell calls are blocked for this turn");
    if (exhausted() && call.identity != "web.search")
        return reject("tool.budget_exhausted", "No more tool calls are accepted in this turn");
    if (call.identity != "web.search" || (cancel && cancel->isCancellationRequested()))
        return {};
    if (remaining() == 0)
        return reject("web.search.budget_exhausted", "Search attempt budget exhausted",
                      std::nullopt, true);
    ++proposals_;
    const auto key = registry_.proposalKey(call);
    const auto previous = previous_.find(key);
    if (previous != previous_.end())
        return reject("web.search.duplicate_query", "Reuse the previous search result",
                      previous->second, true);
    previous_.emplace(key, call.id);
    return {};
}

void SearchTurnPolicy::observe(const tool::Call &call, const tool::Result &result) {
    if (call.identity != "web.search" || result.status != tool::Status::Failure || !result.error ||
        result.error->category != tool::FailureCategory::Unavailable)
        return;
    terminal_message_ = result.error->message + " Current information could not be verified.";
}

std::vector<tool::Definition> SearchTurnPolicy::availableTools(bool finalizing) const {
    if (finalizing)
        return {};
    auto catalog = registry_.definitions();
    if (exhausted()) {
        catalog.erase(
            std::remove_if(catalog.begin(), catalog.end(),
                           [](const auto &tool) { return tool.identity() == "web.search"; }),
            catalog.end());
    }
    return catalog;
}

} /* namespace octopus::chat */
