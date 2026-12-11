#include "tool_batch.hpp"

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

BatchStatus ToolDispatch::dispatch(std::vector<tool::Call> &calls,
                                   const core::CancellationToken *cancel,
                                   tool::ActivityObserver *observer, const Accepted &accepted,
                                   const ResultSink &result_sink) {
    if (roundLimitReached())
        return BatchStatus::RoundLimit;
    ++rounds_;

    for (auto &call : calls)
        call.id = "call-" + std::to_string(next_id_++);
    accepted(calls);

    auto status = BatchStatus::Dispatched;
    for (const auto &call : calls) {
        const bool skipped = status != BatchStatus::Dispatched;
        auto result = [&]() -> tool::Result {
            if (skipped)
                return {call.id, tool::Status::Cancelled, std::nullopt,
                        tool::Error::common(tool::CommonError::Cancelled)};
            auto admission = search_policy_.admit(call, cancel);
            if (admission.rejection) {
                if (admission.notify_activity)
                    notifyRejection(registry_, call, *admission.rejection, observer);
                return std::move(*admission.rejection);
            }
            return executor_.execute(call, cancel, observer);
        }();
        if (!skipped) {
            search_policy_.observe(call, result);
            if (result.status == tool::Status::Cancelled)
                status = BatchStatus::Cancelled;
            else if (result.status == tool::Status::Denied)
                status = BatchStatus::Denied;
        }
        result_sink(call, result);
    }
    if (status == BatchStatus::Cancelled || (cancel && cancel->isCancellationRequested()))
        return BatchStatus::Cancelled;
    return status;
}

} /* namespace octopus::chat */
