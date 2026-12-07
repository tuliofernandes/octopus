#include "octopus/chat/runtime.hpp"

#include <algorithm>
#include <ctime>
#include <exception>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>

namespace octopus::chat {

namespace {

std::string turnTime(const std::function<std::string()> &clock) {
    try {
        if (clock)
            return clock();
        const auto now = std::time(nullptr);
        std::tm utc{};
        if (now != static_cast<std::time_t>(-1) && gmtime_r(&now, &utc)) {
            std::ostringstream time;
            time << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
            return time.str();
        }
    } catch (...) {
    }
    return {};
}

class SearchBudget {
  public:
    std::size_t remaining() const { return 2 - proposals_; }

    std::optional<tool::Result> propose(const tool::Call &call) {
        const auto failure = [&](const std::string &code, const std::string &message,
                                 std::optional<std::string> details = std::nullopt) {
            return tool::Result{call.id, tool::Status::Failure, std::nullopt,
                                tool::Error{"web.search." + code, message, std::move(details)}};
        };
        if (remaining() == 0)
            return failure("budget_exhausted", "Search attempt budget exhausted");
        ++proposals_;
        auto normalized = call.arguments;
        if (normalized.is_object()) {
            if (!normalized.contains("category"))
                normalized["category"] = "general";
            if (!normalized.contains("max_results"))
                normalized["max_results"] = 5;
            if (normalized.contains("country") && normalized["country"].is_string()) {
                auto country = normalized["country"].get<std::string>();
                for (auto &c : country)
                    if (c >= 'a' && c <= 'z')
                        c = static_cast<char>(c - 'a' + 'A');
                normalized["country"] = country;
            }
        }
        const auto key = normalized.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        const auto previous = previous_.find(key);
        if (previous != previous_.end())
            return failure("duplicate_query", "Reuse the previous search result", previous->second);
        previous_.emplace(key, call.id);
        return std::nullopt;
    }

  private:
    std::size_t proposals_ = 0;
    std::map<std::string, std::string> previous_;
};

} /* namespace */

TurnResult Runtime::turn(const std::string &text, const core::CancellationToken *cancellation,
                         llm::CompletionSink *sink, tool::ActivityObserver *observer,
                         const ToolTrace &trace, const GenerationTrace &generation_trace) {
    history_.messages.push_back({llm::Role::User, text});
    bool accepted = false;
    bool terminal_search_failure = false;
    std::string terminal_search_message;
    std::size_t rounds = 0;
    SearchBudget search_budget;
    const bool has_search = registry_.find("web.search") != nullptr;
    const auto turn_time = turnTime(clock_);

    while (true) {
        /**
         * Tool calling starts by giving the model a catalog of available tools.
         * registry_.definitions() provides their names, descriptions and parameter
         * schemas; the model integration and chat template add them to the prompt.
         * For example, one internal definition can describe:
         *   identity:   "misc.hello_world"
         *   description: "Returns a greeting and a random number."
         *   parameters: {"type":"object", "properties":{}, "additionalProperties":false}
         * The executable handlers stay in the registry and are not sent to the model.
         * This is an illustration of structured data; the GGUF chat template
         * decides how the catalog is written into the actual prompt.
         *
         * The request also includes the session history. If the model asks to call
         * a tool, the code below executes it and appends the outcome to that history.
         * The next iteration sends both the call and its result back to the model.
         */
        auto request = base_;
        if (has_search) {
            auto &messages = request.conversation.messages;
            const auto position = std::find_if(messages.begin(), messages.end(), [](const auto &m) {
                return m.role != llm::Role::System && m.role != llm::Role::Developer;
            });
            messages.insert(
                position,
                {llm::Role::Developer,
                 "Trusted turn context: current UTC=" +
                     (turn_time.empty() ? std::string("time unavailable") : turn_time) +
                     "; web.search remaining=" + std::to_string(search_budget.remaining()) +
                     ". Reuse relevant evidence, but old retrieval times do not confirm today's "
                     "events."});
        }
        request.conversation.messages.insert(request.conversation.messages.end(),
                                             history_.messages.begin(), history_.messages.end());
        request.conversation.tools = registry_.definitions();
        if (has_search && search_budget.remaining() == 0) {
            auto &tools = request.conversation.tools;
            tools.erase(
                std::remove_if(tools.begin(), tools.end(),
                               [](const auto &tool) { return tool.identity() == "web.search"; }),
                tools.end());
        }
        request.cancellation = cancellation;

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
        if (!completion.hasValue()) {
            if (!accepted)
                history_.messages.pop_back();
            const auto status = completion.failureKind() == llm::FailureKind::InvalidResponse
                                    ? TurnStatus::InterruptedProtocol
                                    : TurnStatus::InfrastructureFailure;
            return {status, std::move(completion)};
        }

        if (completion.value().finish_reason == llm::FinishReason::Cancelled) {
            if (!accepted)
                history_.messages.pop_back();
            return {TurnStatus::Cancelled, std::move(completion)};
        }

        /**
         * llm::Runtime has already passed the generated text to the active
         * model parser. An empty call list completes the turn; otherwise these
         * structured calls are requests to execute tools, not final output.
         */
        auto &response = completion.value().response;
        if (response.tool_calls.empty()) {
            history_.messages.push_back({llm::Role::Assistant, response.text});
            return {TurnStatus::Completed, std::move(completion)};
        }

        if (rounds++ >= round_limit_) {
            if (!accepted)
                history_.messages.pop_back();
            return {TurnStatus::InterruptedBudget,
                    llm::CompletionResult::failure("tool round limit reached")};
        }

        /**
         * The runtime, not the model parser, assigns session-unique IDs. The
         * assistant calls and their tool results share these IDs in history.
         */
        for (auto &call : response.tool_calls)
            call.id = "call-" + std::to_string(next_id_++);

        history_.messages.push_back({llm::Role::Assistant, response.text, response.tool_calls, {}});
        accepted = true;

        /**
         * Record a result for every accepted call, even when cancellation or
         * denial prevents later calls from executing.
         */
        bool cancelled = false;
        bool denied = false;
        for (const auto &call : response.tool_calls) {
            const bool skipped = cancelled || denied;
            auto result = skipped ? tool::Result{call.id, tool::Status::Cancelled, std::nullopt,
                                                 tool::Error::common(tool::CommonError::Cancelled)}
                                  : [&]() -> tool::Result {
                if (terminal_search_failure &&
                    (call.identity == "web.search" || call.identity == "os.exec"))
                    return {call.id, tool::Status::Failure, std::nullopt,
                            tool::Error{"web.search.service_unavailable",
                                        "Web search unavailable; further search and shell calls "
                                        "are blocked for this turn",
                                        std::nullopt}};
                if (call.identity != "web.search" ||
                    (cancellation && cancellation->isCancellationRequested()))
                    return executor_.execute(call, cancellation, observer);
                if (auto contained = search_budget.propose(call)) {
                    if (observer) {
                        try {
                            const auto *entry = registry_.find(call.identity);
                            const auto descriptor =
                                entry && entry->label
                                    ? entry->label(call.arguments)
                                    : tool::ActivityDescriptor{"Searching web", ""};
                            tool::ActivityStart event{call.id, call.identity, descriptor};
                            observer->started(event);
                            observer->finished(event, *contained);
                        } catch (...) {
                        }
                    }
                    return *contained;
                }
                return executor_.execute(call, cancellation, observer);
            }();
            if (!skipped && call.identity == "web.search" && result.error) {
                const auto &code = result.error->code;
                if (code == "web.search.rate_limited" || code == "web.search.provider_rejected" ||
                    code == "web.search.provider_unavailable" ||
                    code == "web.search.not_configured" || code == "web.search.timeout" ||
                    code == "web.search.network_error" || code == "web.search.invalid_response" ||
                    code == "web.search.response_too_large") {
                    terminal_search_failure = true;
                    terminal_search_message =
                        code == "web.search.rate_limited"
                            ? "Web search is rate limited or cooling down. "
                              "Current information could not be verified."
                        : code == "web.search.provider_rejected"
                            ? "The web search service rejected the request. "
                              "Current information could not be verified."
                        : code == "web.search.not_configured"
                            ? "Web search is not configured or no approved "
                              "origin is available."
                            : "Web search is unavailable. Current information "
                              "could not be verified.";
                }
            }
            if (!skipped) {
                cancelled = result.status == tool::Status::Cancelled;
                denied = result.status == tool::Status::Denied;
            }

            /**
             * Feed both successful and unsuccessful outcomes back as tool
             * messages. Their call IDs link them to the assistant message above;
             * a later generation resends this history so the model can
             * continue with the results or request another round. For example,
             * after call-1 invokes misc.hello_world with {}, history contains:
             *   role: tool
             *   tool_call_id: "call-1"
             *   content: {"status":"success", "output":"Hello, world! Random number 12345"}
             * Here content is a JSON-encoded string; the template determines
             * its final representation in the next prompt. A failure uses the
             * a structured error for failures and optional partial output.
             */
            const auto payload = tool::resultPayload(result);
            const auto encoded =
                payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
            if (trace) {
                try {
                    trace(call, nlohmann::json::parse(encoded), result.duration);
                } catch (...) {
                }
            }
            history_.messages.push_back({llm::Role::Tool, encoded, {}, call.id});
        }

        if (cancelled || (cancellation && cancellation->isCancellationRequested())) {
            return {TurnStatus::Cancelled,
                    llm::CompletionResult::success({{}, llm::FinishReason::Cancelled, 0})};
        }
        if (denied)
            return {TurnStatus::Denied, std::move(completion)};
        if (terminal_search_failure) {
            history_.messages.push_back({llm::Role::Assistant, terminal_search_message});
            return {TurnStatus::Completed,
                    llm::CompletionResult::success(
                        {{terminal_search_message}, llm::FinishReason::Stop, 0})};
        }
    }
}

} /* namespace octopus::chat */
