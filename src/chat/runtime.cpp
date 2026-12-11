#include "octopus/chat/runtime.hpp"

#include "octopus/llm/context.hpp"
#include "tool_batch.hpp"
#include "turn_finalization.hpp"
#include "turn_request.hpp"

#include <exception>

namespace octopus::chat {

TurnResult Runtime::turn(const std::string &text, const core::CancellationToken *cancellation,
                         llm::CompletionSink *sink, tool::ActivityObserver *observer,
                         const ToolTrace &trace, const GenerationTrace &generation_trace) {
    llm::appendUserInput(history_, text);
    bool accepted = false;
    ToolDispatch dispatcher(registry_, executor_, round_limit_, next_id_);
    const auto &search_policy = dispatcher.searchPolicy();
    TurnFinalization finalization;
    const auto turn_time = turnTime(clock_);

    while (true) {
        const bool search_limit = search_policy.exhausted();
        const bool finalizing = accepted && (search_limit || dispatcher.roundLimitReached());
        auto request =
            makeTurnRequest(base_, history_, search_policy, turn_time, finalizing, cancellation);

        const auto start = generation_trace ? std::chrono::steady_clock::now()
                                            : std::chrono::steady_clock::time_point{};
        auto completion = [&]() -> llm::CompletionResult {
            try {
                return sink ? llm_.completeStreaming(request, *sink) : llm_.complete(request);
            } catch (const std::exception &error) {
                return llm::CompletionResult::failure(error.what());
            } catch (...) {
                return llm::CompletionResult::failure("unknown inference exception");
            }
        }();
        if (generation_trace) {
            const auto elapsed = std::chrono::steady_clock::now() - start;
            try {
                generation_trace(elapsed, completion);
            } catch (...) {
            }
        }

        /**
         * Before a tool round is accepted, failure or cancellation discards the
         * pending user message. Afterwards, keep the history of accepted work.
         */
        if (finalizing && !completion.hasValue() &&
            completion.failureKind() == llm::FailureKind::InvalidResponse) {
            if (cancellation && cancellation->isCancellationRequested())
                return {TurnStatus::Cancelled,
                        llm::CompletionResult::success({{}, llm::FinishReason::Cancelled, 0})};
            auto text = finalization.fallback(search_limit);
            llm::appendAssistantResponse(history_, text);
            return {TurnStatus::Completed, llm::CompletionResult::success(
                                               {{std::move(text)}, llm::FinishReason::Stop, 0})};
        }
        if (!completion.hasValue()) {
            if (!accepted)
                llm::discardLastMessage(history_);
            const auto status = completion.failureKind() == llm::FailureKind::InvalidResponse
                                    ? TurnStatus::InterruptedProtocol
                                    : TurnStatus::InfrastructureFailure;
            return {status, std::move(completion)};
        }

        if (completion.value().finish_reason == llm::FinishReason::Cancelled) {
            if (!accepted)
                llm::discardLastMessage(history_);
            return {TurnStatus::Cancelled, std::move(completion)};
        }

        if (cancellation && cancellation->isCancellationRequested()) {
            if (!accepted)
                llm::discardLastMessage(history_);
            return {TurnStatus::Cancelled,
                    llm::CompletionResult::success({{}, llm::FinishReason::Cancelled, 0})};
        }

        /**
         * llm::Runtime has already passed the generated text to the active
         * model parser. An empty call list completes the turn; otherwise these
         * structured calls are requests to execute tools, not final output.
         */
        auto &response = completion.value().response;
        if (finalizing && (!response.tool_calls.empty() ||
                           response.text.find_first_not_of(" \t\r\n") == std::string::npos ||
                           completion.value().finish_reason == llm::FinishReason::MaxTokens ||
                           completion.value().finish_reason == llm::FinishReason::LoopDetected)) {
            auto text = finalization.fallback(search_limit);
            llm::appendAssistantResponse(history_, text);
            return {TurnStatus::Completed, llm::CompletionResult::success(
                                               {{std::move(text)}, llm::FinishReason::Stop, 0})};
        }
        if (response.tool_calls.empty()) {
            llm::appendAssistantResponse(history_, response.text);
            return {TurnStatus::Completed, std::move(completion)};
        }

        const auto batch = dispatcher.dispatch(
            response.tool_calls, cancellation, observer,
            [&](const auto &calls) {
                llm::appendAssistantResponse(history_, response.text, calls);
                accepted = true;
            },
            [&](const auto &call, const auto &result) {
                finalization.remember(result);
                const auto encoded = llm::appendToolResult(history_, result);
                if (trace) {
                    try {
                        trace(call, nlohmann::json::parse(encoded), result.duration);
                    } catch (...) {
                    }
                }
            });

        if (batch == BatchStatus::RoundLimit) {
            if (!accepted)
                llm::discardLastMessage(history_);
            return {TurnStatus::InterruptedBudget,
                    llm::CompletionResult::failure("tool round limit reached")};
        }

        if (batch == BatchStatus::Cancelled) {
            return {TurnStatus::Cancelled,
                    llm::CompletionResult::success({{}, llm::FinishReason::Cancelled, 0})};
        }
        if (batch == BatchStatus::Denied)
            return {TurnStatus::Denied, std::move(completion)};
        if (search_policy.terminalMessage()) {
            const auto &terminal_message = *search_policy.terminalMessage();
            llm::appendAssistantResponse(history_, terminal_message);
            return {TurnStatus::Completed, llm::CompletionResult::success(
                                               {{terminal_message}, llm::FinishReason::Stop, 0})};
        }
    }
}

} /* namespace octopus::chat */
