#include "tool_batch.hpp"

#include "octopus/llm/context.hpp"

namespace octopus::chat {
namespace {

void notifyRejection(const tool::Registry &registry, const tool::Call &call,
                     const tool::Result &result, tool::ActivityObserver *observer) {
    if (!observer)
        return;
    try {
        const auto *entry = registry.find(call.identity);
        const auto descriptor = entry && entry->label
                                    ? entry->label(call.arguments)
                                    : tool::ActivityDescriptor{"Running", call.identity};
        const tool::ActivityStart event{call.id, call.identity, descriptor};
        observer->started(event);
        observer->finished(event, result);
    } catch (...) {
    }
}

} /* namespace */

BatchResult executeToolBatch(const std::vector<tool::Call> &calls, llm::Conversation &history,
                             const tool::Registry &registry, const tool::Executor &executor,
                             SearchTurnPolicy &policy, TurnFinalization &finalization,
                             const core::CancellationToken *cancel,
                             tool::ActivityObserver *observer, const ToolTrace &trace) {
    BatchResult batch;
    for (const auto &call : calls) {
        const bool skipped = batch.cancelled || batch.denied;
        auto result = [&]() -> tool::Result {
            if (skipped)
                return {call.id, tool::Status::Cancelled, std::nullopt,
                        tool::Error::common(tool::CommonError::Cancelled)};
            auto admission = policy.admit(call, cancel);
            if (admission.rejection) {
                if (admission.notify_activity)
                    notifyRejection(registry, call, *admission.rejection, observer);
                return std::move(*admission.rejection);
            }
            return executor.execute(call, cancel, observer);
        }();
        if (!skipped) {
            policy.observe(call, result);
            batch.cancelled = result.status == tool::Status::Cancelled;
            batch.denied = result.status == tool::Status::Denied;
        }
        finalization.remember(result);
        const auto encoded = llm::appendToolResult(history, result);
        if (trace) {
            try {
                trace(call, nlohmann::json::parse(encoded), result.duration);
            } catch (...) {
            }
        }
    }
    return batch;
}

} /* namespace octopus::chat */
