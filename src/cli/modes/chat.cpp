#include "octopus/cli/chat.hpp"

#include "octopus/cli/ask.hpp"
#include "octopus/cli/input_editor.hpp"
#include "octopus/cli/terminal_renderer.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <istream>
#include <ostream>
#include <string>
#include <unistd.h>
#include <utility>

namespace octopus {

namespace {

const char *finishReasonName(llm::FinishReason reason) {
    switch (reason) {
    case llm::FinishReason::Stop:
        return "stop";
    case llm::FinishReason::MaxTokens:
        return "max_tokens";
    case llm::FinishReason::EndOfGeneration:
        return "end_of_generation";
    case llm::FinishReason::LoopDetected:
        return "loop_detected";
    case llm::FinishReason::Cancelled:
        return "cancelled";
    }
    return "unknown";
}

std::string diagnosticDigits(const std::string &text, const std::string &key, std::size_t limit) {
    const auto found = text.find(key);
    if (found == std::string::npos)
        return {};
    const auto start = found + key.size();
    auto end = start;
    while (end < text.size() && text[end] >= '0' && text[end] <= '9')
        ++end;
    if (end == start || end - start > limit)
        return {};
    return text.substr(start, end - start);
}

class ToolActivity final : public tool::ActivityObserver {
  public:
    explicit ToolActivity(TranscriptRenderer &renderer) : renderer_(renderer) {}

    void started(const tool::ActivityStart &event) override {
        renderer_.updateActivity(event.descriptor.action + " " + event.descriptor.target);
    }

    void updated(const tool::ActivityStart &, const tool::ActivityDetail &detail) override {
        renderer_.updateActivityDetail(detail.stream, detail.text);
    }

    void finished(const tool::ActivityStart &event, const tool::Result &result) override {
        const bool failed =
            result.status != tool::Status::Success && result.status != tool::Status::Cancelled;
        std::string text;
        if (result.status == tool::Status::Cancelled)
            text = "Cancelled ";
        if (result.duration)
            text += formatToolDuration(*result.duration);
        text += failed ? (text.empty() ? "error" : ", error") : "";
        if (event.identity == "web.search" && result.error) {
            const auto &code = result.error->code;
            if (code == "web.search.rate_limited")
                text += " (web search rate limited or cooling down)";
            else if (code == "web.search.provider_rejected")
                text += " (web search provider rejected the request)";
            else if (code == "web.search.provider_unavailable")
                text += " (web search provider unavailable)";
            else if (code == "web.search.not_configured")
                text += " (web search not configured)";
            else if (code == "web.search.timeout")
                text += " (web search timed out)";
            else if (code == "web.search.network_error")
                text += " (web search network error)";
            else if (code == "web.search.invalid_response")
                text += " (invalid web search response)";
            else if (code == "web.search.response_too_large")
                text += " (web search response too large)";
            else if (code == "web.search.budget_exhausted")
                text += " (web search attempt budget exhausted)";
            else if (code == "web.search.duplicate_query")
                text += " (duplicate web search)";
            else if (code == "web.search.unsupported_filter") {
                text += " (unsupported filter";
                if (result.error->details) {
                    const auto &fields = *result.error->details;
                    std::size_t begin = 0;
                    bool valid = !fields.empty();
                    while (valid && begin < fields.size()) {
                        const auto end = fields.find(',', begin);
                        const auto field = fields.substr(begin, end - begin);
                        valid = field == "category" || field == "language" || field == "country" ||
                                field == "time_range";
                        if (end == std::string::npos)
                            break;
                        begin = end + 1;
                        if (begin == fields.size())
                            valid = false;
                    }
                    if (valid)
                        text += ": " + fields;
                }
                text += ")";
            }
            if (result.error->details) {
                const auto status = diagnosticDigits(*result.error->details, "HTTP ", 3);
                if (status.size() == 3)
                    text += " HTTP " + status;
                const auto wait = diagnosticDigits(*result.error->details, "cooldown_seconds=", 20);
                if (!wait.empty())
                    text += " (retry after " + wait + " s)";
            }
        }
        text += ".";
        renderer_.finishActivity(text, failed);
    }

  private:
    TranscriptRenderer &renderer_;
};

constexpr const char *kUserPrompt = "❯ ";
constexpr const char *kAsciiUserPrompt = "> ";
constexpr const char *kContinuationPrompt = "... ";

volatile std::sig_atomic_t g_generation_cancelled = 0;

void handleGenerationSigint(int) { g_generation_cancelled = 1; }

class SignalCancellationToken final : public llm::CancellationToken {
  public:
    bool isCancellationRequested() const noexcept override { return g_generation_cancelled != 0; }
};

class ScopedGenerationCancelHandler final {
  public:
    ScopedGenerationCancelHandler()
        : previous_handler_(std::signal(SIGINT, handleGenerationSigint)) {
        g_generation_cancelled = 0;
    }

    ScopedGenerationCancelHandler(const ScopedGenerationCancelHandler &) = delete;
    ScopedGenerationCancelHandler &operator=(const ScopedGenerationCancelHandler &) = delete;

    ~ScopedGenerationCancelHandler() { std::signal(SIGINT, previous_handler_); }

    const llm::CancellationToken &token() const noexcept { return token_; }

  private:
    using SignalHandler = void (*)(int);

    SignalHandler previous_handler_;
    SignalCancellationToken token_;
};

bool completionFailed(const llm::CompletionResult &completion) { return !completion.hasValue(); }

bool completionCancelled(const llm::CompletionResult &completion) {
    return completion.hasValue() &&
           completion.value().finish_reason == llm::FinishReason::Cancelled;
}

void reportBackendError(const llm::CompletionResult &completion, std::ostream &err) {
    err << (completion.error().empty() ? "LLM backend error" : completion.error()) << '\n';
}

/**
 * Intermediate chunks can contain model tool protocol. The CLI renders only
 * the completed, parsed assistant response after the runtime finishes.
 */
class ChatOutputSink final : public llm::CompletionSink {
  public:
    void onText(const llm::CompletionChunk &) override {}
};

} /* namespace */

ChatRunResult runCliChat(const CliOptions &options, llm::Runtime &runtime, std::istream &in,
                         std::ostream &out, std::ostream &err, chat::Runtime *tool_runtime,
                         ApprovalBridge *approval_bridge) {
    ChatPresentation presentation;
    presentation.capabilities = detectTerminalCapabilities(in, out);
    if (&out == &std::cout) {
        presentation.width_query = [] { return queryTerminalWidth(STDOUT_FILENO); };
    }
    if (&in == &std::cin && &out == &std::cout && presentation.capabilities.color &&
        (!presentation.capabilities.terminal_foreground ||
         !presentation.capabilities.response_background)) {
        const auto colors = queryTerminalColors(STDIN_FILENO, STDOUT_FILENO);
        if (colors.foreground)
            presentation.capabilities.terminal_foreground = colors.foreground;
        if (colors.background) {
            presentation.capabilities.terminal_background = colors.background;
            presentation.capabilities.response_background =
                deriveResponseBackground(*colors.background);
        }
    }
    return runCliChat(options, runtime, in, out, err, std::move(presentation), tool_runtime,
                      approval_bridge);
}

ChatRunResult runCliChat(const CliOptions &options, llm::Runtime &runtime, std::istream &in,
                         std::ostream &out, std::ostream &err, ChatPresentation presentation,
                         chat::Runtime *tool_runtime, ApprovalBridge *approval_bridge) {
    const char *debug_setting = std::getenv("OCTOPUS_DEBUG_TOOLS");
    const bool debug_tools = debug_setting && std::string(debug_setting) == "1";
    std::size_t turn_number = 0, generation_number = 0;
    chat::ToolTrace trace;
    chat::GenerationTrace generation_trace;
    if (debug_tools) {
        generation_trace = [&](std::chrono::steady_clock::duration elapsed,
                               const llm::CompletionResult &completion) {
            nlohmann::json record = {
                {"event", "generation"},
                {"turn", turn_number},
                {"round", ++generation_number},
                {"duration_ms", std::chrono::duration<double, std::milli>(elapsed).count()}};
            if (completion.hasValue()) {
                const auto &value = completion.value();
                record["status"] =
                    value.finish_reason == llm::FinishReason::Cancelled ? "cancelled" : "success";
                record["finish_reason"] = finishReasonName(value.finish_reason);
                record["generated_tokens"] = value.generated_tokens;
                record["tool_calls"] = value.response.tool_calls.size();
            } else {
                record["status"] = "failure";
                record["error"] = completion.error();
                record["generated_tokens"] = nullptr;
                record["tool_calls"] = nullptr;
                record["finish_reason"] = nullptr;
            }
            err << record.dump() << '\n';
            err.flush();
        };
        trace = [&](const tool::Call &call, const nlohmann::json &payload,
                    std::optional<std::chrono::steady_clock::duration> duration) {
            auto record = payload;
            record["event"] = "tool_result";
            record["turn"] = turn_number;
            record["round"] = generation_number;
            record["duration_ms"] =
                duration
                    ? nlohmann::json(std::chrono::duration<double, std::milli>(*duration).count())
                    : nlohmann::json(nullptr);
            record["call_id"] = call.id;
            record["tool"] = call.identity;
            record["arguments"] = call.arguments;
            err << record.dump() << '\n';
            err.flush();
        };
    }
    ChatRunResult result;
    llm::Conversation conversation;
    const bool interactive_session = presentation.capabilities.interactive_session;
    const auto approval_capabilities = presentation.capabilities;
    InputEditor input_editor(
        in, out,
        interactive_session
            ? InputEditorPrompts{presentation.capabilities.utf8 ? kUserPrompt : kAsciiUserPrompt,
                                 kContinuationPrompt}
            : InputEditorPrompts{});
    TranscriptRenderer renderer(out, std::move(presentation.capabilities),
                                std::move(presentation.width_query));
    ApprovalBridge fallback_bridge;
    ApprovalBridge &bridge = approval_bridge ? *approval_bridge : fallback_bridge;
    TerminalApprovalRequester requester(in, out, renderer, interactive_session, !debug_tools,
                                        approval_capabilities);
    auto approval_guard = bridge.attach([&](const auto &approval, const auto *token) {
        return requester.request(approval, token);
    });
    bool previous_input_cancelled = false;
    bool first_input = true;
    bool after_cancel_hint = false;
    while (true) {
        if (interactive_session && !first_input && !after_cancel_hint)
            out << '\n';
        first_input = false;
        after_cancel_hint = false;
        const auto input = input_editor.read();
        if (interactive_session && input.status == InputEditorStatus::Submitted)
            out << '\n';
        if (input.status == InputEditorStatus::EndOfFile) {
            return result;
        }
        if (input.status == InputEditorStatus::Cancelled) {
            if (previous_input_cancelled) {
                return result;
            }
            previous_input_cancelled = true;
            if (interactive_session) {
                out << "Press again to exit\n";
                after_cancel_hint = true;
            }
            continue;
        }
        previous_input_cancelled = false;

        if (input.text.empty()) {
            continue;
        }

        /**
         * The plain LLM path uses this conversation; tool_runtime owns its own
         * history, including tool calls and their correlated results.
         */
        conversation.messages.push_back({llm::Role::User, input.text});
        ChatOutputSink sink;
        llm::CompletionRequest request = makeConversationRequest(options, conversation);
        ScopedGenerationCancelHandler cancel_handler;
        request.cancellation = &cancel_handler.token();
        renderer.beginTurn();
        if (!debug_tools)
            renderer.startSpinner();
        ToolActivity activity(renderer);
        ++turn_number;
        generation_number = 0;
        auto turn = [&]() -> chat::TurnResult {
            if (tool_runtime)
                return tool_runtime->turn(input.text, request.cancellation, &sink,
                                          debug_tools ? nullptr : &activity, trace,
                                          generation_trace);
            auto completion = runtime.completeStreaming(request, sink);
            const auto status = !completion.hasValue() ? chat::TurnStatus::InfrastructureFailure
                                : completion.value().finish_reason == llm::FinishReason::Cancelled
                                    ? chat::TurnStatus::Cancelled
                                    : chat::TurnStatus::Completed;
            return {status, std::move(completion)};
        }();
        auto completion = std::move(turn.completion);
        if (turn.status == chat::TurnStatus::Denied) {
            renderer.clearActivity();
            conversation.messages.pop_back();
            result.last_completion = std::move(completion);
            renderer.finishInterruptedTurn();
            continue;
        }
        if (turn.status == chat::TurnStatus::InterruptedBudget ||
            turn.status == chat::TurnStatus::InterruptedProtocol) {
            renderer.clearActivity();
            err << "Turn interrupted: " << sanitizeTerminalText(completion.error()) << '\n';
            conversation.messages.pop_back();
            result.last_completion = std::move(completion);
            renderer.finishInterruptedTurn();
            continue;
        }

        if (completionFailed(completion)) {
            result.exit_code = 1;
            renderer.clearActivity();
            reportBackendError(completion, err);
            renderer.finishInterruptedTurn();
            result.last_completion = std::move(completion);
            return result;
        }
        if (completionCancelled(completion)) {
            renderer.clearActivity();
            conversation.messages.pop_back();
            result.last_completion = std::move(completion);
            renderer.finishInterruptedTurn();
            continue;
        }

        renderer.stopSpinner();
        renderer.renderAssistant(completion.value().response.text);
        renderer.finishTurn();
        conversation.messages.push_back({llm::Role::Assistant, completion.value().response.text});
        result.last_completion = std::move(completion);
    }
}

} /* namespace octopus */
