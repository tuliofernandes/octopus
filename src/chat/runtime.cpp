#include "octopus/chat/runtime.hpp"

#include "octopus/llm/context.hpp"
#include "tool_batch.hpp"
#include "turn_finalization.hpp"
#include "turn_request.hpp"

#include <exception>
#include <numeric>

namespace octopus::chat {

namespace {

constexpr std::size_t result_reservation = 128 * 1024;
constexpr std::size_t message_metadata = 128;

std::size_t encodedSize(std::string_view text) {
    return nlohmann::json(text)
        .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace)
        .size();
}

std::size_t messageSize(std::string_view text, const std::vector<tool::Call> &calls = {}) {
    std::size_t size = message_metadata + encodedSize(text);
    for (const auto &call : calls) {
        size +=
            message_metadata + encodedSize(call.identity) +
            call.arguments.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).size();
    }
    return size;
}

} /* namespace */

std::size_t Runtime::historyBytes() const {
    return std::accumulate(history_.messages.begin(), history_.messages.end(), std::size_t{0},
                           [](auto bytes, const auto &message) {
                               return bytes + messageSize(message.content, message.tool_calls);
                           });
}

void Runtime::withdrawLastAnswer() {
    auto &messages = history_.messages;
    if (messages.empty() || messages.back().role != llm::Role::Assistant ||
        !messages.back().tool_calls.empty())
        return;
    llm::discardLastMessage(history_);
    if (!messages.empty() && messages.back().role == llm::Role::User)
        llm::discardLastMessage(history_);
}

TurnResult Runtime::turn(const std::string &text, const core::CancellationToken *cancellation,
                         llm::CompletionSink *sink, tool::ActivityObserver *observer,
                         const ToolTrace &trace, const GenerationTrace &generation_trace,
                         std::size_t history_limit) {
    bool accepted = false;
    const auto available = [&] {
        const auto used = historyBytes();
        return history_limit > used ? history_limit - used : 0;
    };
    const auto exceeded = [] {
        return TurnResult{TurnStatus::InterruptedBudget,
                          llm::CompletionResult::failure("conversation history limit reached")};
    };
    if (history_limit && messageSize(text) > available())
        return exceeded();
    llm::appendUserInput(history_, text);
    const auto appendAnswer = [&](const std::string &answer) {
        if (history_limit && messageSize(answer) > available()) {
            if (!accepted)
                llm::discardLastMessage(history_);
            return false;
        }
        llm::appendAssistantResponse(history_, answer);
        return true;
    };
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
            if (!appendAnswer(text))
                return exceeded();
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
            if (!appendAnswer(text))
                return exceeded();
            return {TurnStatus::Completed, llm::CompletionResult::success(
                                               {{std::move(text)}, llm::FinishReason::Stop, 0})};
        }
        if (response.tool_calls.empty()) {
            if (!appendAnswer(response.text))
                return exceeded();
            return {TurnStatus::Completed, std::move(completion)};
        }

        if (history_limit) {
            const auto bytes = available();
            const auto proposal = messageSize(response.text, response.tool_calls);
            if (proposal > bytes ||
                response.tool_calls.size() > (bytes - proposal) / result_reservation) {
                if (!accepted)
                    llm::discardLastMessage(history_);
                return exceeded();
            }
        }
        const auto batch = dispatcher.dispatch(
            response.tool_calls, cancellation, observer,
            [&](const auto &calls) {
                llm::appendAssistantResponse(history_, response.text, calls);
                accepted = true;
            },
            [&](const auto &call, const auto &result) {
                finalization.remember(result);
                const auto encoded = llm::appendToolResult(
                    history_, result, history_limit ? result_reservation - message_metadata : 0);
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
            if (!appendAnswer(terminal_message))
                return exceeded();
            return {TurnStatus::Completed, llm::CompletionResult::success(
                                               {{terminal_message}, llm::FinishReason::Stop, 0})};
        }
    }
}

} /* namespace octopus::chat */
