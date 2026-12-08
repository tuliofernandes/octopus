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

std::string excerpt(const std::string &input, std::size_t limit) {
    auto end = std::min(input.size(), limit);
    bool truncated = end < input.size();
    if (truncated)
        while (end && (static_cast<unsigned char>(input[end]) & 0xc0) == 0x80)
            --end;
    std::string clean;
    try {
        clean = nlohmann::json::parse(
                    nlohmann::json(input.substr(0, end))
                        .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace))
                    .get<std::string>();
    } catch (...) {
        return {};
    }
    if (clean.size() > limit) {
        end = limit;
        while (end && (static_cast<unsigned char>(clean[end]) & 0xc0) == 0x80)
            --end;
        clean.resize(end);
        truncated = true;
    }
    std::string result;
    for (const unsigned char c : clean) {
        if (c < 32 || c == 127) {
            result.push_back(' ');
        } else {
            if (c == '\\' || c == '`' || c == '*' || c == '_' || c == '[' || c == ']' || c == '<' ||
                c == '>')
                result.push_back('\\');
            result.push_back(static_cast<char>(c));
        }
    }
    if (truncated)
        result += "…";
    return result;
}

bool safeUrl(const std::string &url) {
    const std::size_t prefix = url.rfind("https://", 0) == 0  ? 8
                               : url.rfind("http://", 0) == 0 ? 7
                                                              : 0;
    if (!prefix || url.size() > 2048 || url.find_first_of(" \t\r\n<>\\[]()\"") != std::string::npos)
        return false;
    const auto end = url.find_first_of("/?#", prefix);
    const auto authority = url.substr(prefix, end - prefix);
    if (authority.empty() || authority.find('@') != std::string::npos)
        return false;
    return std::none_of(url.begin(), url.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

void remember(std::vector<std::string> &evidence, const tool::Call &call,
              const tool::Result &result) {
    if (result.status != tool::Status::Success || !result.output)
        return;
    const auto append = [&](std::string value) {
        if (value.empty() || std::find(evidence.begin(), evidence.end(), value) != evidence.end())
            return;
        if (evidence.size() == 4)
            evidence.erase(evidence.begin());
        evidence.push_back(std::move(value));
    };
    const auto &output = *result.output;
    if (call.identity == "web.search" && output.is_object() && output.contains("results") &&
        output["results"].is_array()) {
        std::size_t sources = 0;
        for (const auto &row : output["results"]) {
            if (!row.is_object() || !row.contains("url") || !row["url"].is_string())
                continue;
            const auto &url = row["url"].get_ref<const std::string &>();
            if (!safeUrl(url))
                continue;
            std::string item = "Source: " + url;
            if (row.contains("title") && row["title"].is_string())
                item += " — " + excerpt(row["title"].get_ref<const std::string &>(), 160);
            if (row.contains("snippets") && row["snippets"].is_array() &&
                !row["snippets"].empty() && row["snippets"][0].is_string())
                item += "\n  Excerpt: " +
                        excerpt(row["snippets"][0].get_ref<const std::string &>(), 300);
            append(std::move(item));
            if (++sources == 2)
                break;
        }
    } else if (output.is_string()) {
        append("Tool output: " + excerpt(output.get_ref<const std::string &>(), 400));
    } else if (output.is_object() && output.contains("stdout") && output["stdout"].is_string()) {
        append("Tool output: " + excerpt(output["stdout"].get_ref<const std::string &>(), 400));
    }
}

void rememberFailure(std::vector<std::string> &diagnostics, const tool::Result &result) {
    if (!result.error || result.status == tool::Status::Success ||
        result.status == tool::Status::Cancelled || result.status == tool::Status::Denied)
        return;
    const auto &code = result.error->code;
    if (code.empty() || code.size() > 80 ||
        !std::all_of(code.begin(), code.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_';
        }))
        return;
    const auto value = code + ": " + excerpt(result.error->message, 160);
    if (std::find(diagnostics.begin(), diagnostics.end(), value) != diagnostics.end())
        return;
    if (diagnostics.size() == 2)
        diagnostics.erase(diagnostics.begin());
    diagnostics.push_back(value);
}

std::string fallback(const std::vector<std::string> &evidence,
                     const std::vector<std::string> &diagnostics, bool search_limit) {
    std::string text =
        search_limit ? "The local web search budget was exhausted; I could not finish a synthesis."
                     : "The local tool round limit was reached; I could not finish a synthesis.";
    if (evidence.empty()) {
        text += " No usable excerpts were available.";
    } else {
        text += " Available excerpts (not independently verified):";
        for (const auto &item : evidence)
            text += "\n- " + item;
    }
    if (!diagnostics.empty()) {
        text += "\nRecent tool errors:";
        for (const auto &item : diagnostics)
            text += "\n- " + item;
    }
    return text;
}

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
    std::vector<std::string> evidence;
    std::vector<std::string> diagnostics;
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
        const bool search_limit = has_search && search_budget.remaining() == 0;
        const bool finalizing = accepted && (search_limit || rounds >= round_limit_);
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
                     "events." +
                     (finalizing ? " The local tool budget for this turn is exhausted. Do not "
                                   "call tools. Answer the user's request from the available tool "
                                   "results and history; cite supporting URLs, identify missing "
                                   "evidence, and do not invent facts."
                                 : "")});
        }
        if (finalizing && !has_search) {
            auto &messages = request.conversation.messages;
            const auto position = std::find_if(messages.begin(), messages.end(), [](const auto &m) {
                return m.role != llm::Role::System && m.role != llm::Role::Developer;
            });
            messages.insert(
                position,
                {llm::Role::Developer,
                 "The local tool budget for this turn is exhausted. Do not call tools. "
                 "Answer the user's request from the available tool results and history; "
                 "cite supporting URLs, identify missing evidence, and do not invent facts."});
        }
        request.conversation.messages.insert(request.conversation.messages.end(),
                                             history_.messages.begin(), history_.messages.end());
        request.conversation.tools = registry_.definitions();
        if (finalizing) {
            request.conversation.tools.clear();
        } else if (has_search && search_budget.remaining() == 0) {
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
        if (finalizing && !completion.hasValue() &&
            completion.failureKind() == llm::FailureKind::InvalidResponse) {
            if (cancellation && cancellation->isCancellationRequested())
                return {TurnStatus::Cancelled,
                        llm::CompletionResult::success({{}, llm::FinishReason::Cancelled, 0})};
            auto text = fallback(evidence, diagnostics, search_limit);
            history_.messages.push_back({llm::Role::Assistant, text});
            return {TurnStatus::Completed, llm::CompletionResult::success(
                                               {{std::move(text)}, llm::FinishReason::Stop, 0})};
        }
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

        if (cancellation && cancellation->isCancellationRequested()) {
            if (!accepted)
                history_.messages.pop_back();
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
            auto text = fallback(evidence, diagnostics, search_limit);
            history_.messages.push_back({llm::Role::Assistant, text});
            return {TurnStatus::Completed, llm::CompletionResult::success(
                                               {{std::move(text)}, llm::FinishReason::Stop, 0})};
        }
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
                if (has_search && search_budget.remaining() == 0 && call.identity != "web.search")
                    return {call.id, tool::Status::Failure, std::nullopt,
                            tool::Error{"tool.budget_exhausted",
                                        "No more tool calls are accepted in this turn",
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
            remember(evidence, call, result);
            rememberFailure(diagnostics, result);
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
