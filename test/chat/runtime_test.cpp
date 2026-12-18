#include "../integration/permission_probe_check.hpp"
#include "octopus/chat/instructions.hpp"
#include "octopus/chat/request.hpp"
#include "octopus/chat/runtime.hpp"
#include "octopus/cli/chat.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace {

std::string shellQuote(const std::string &value) {
    std::string result = "'";
    for (const char ch : value)
        result += ch == '\'' ? "'\"'\"'" : std::string(1, ch);
    return result + "'";
}

std::string validateEmpty(const nlohmann::json &args) {
    return args.is_object() && args.empty() ? "" : "expected an empty object";
}

class Compiler : public octopus::llm::PromptCompiler {
  public:
    mutable std::vector<octopus::llm::Conversation> requests;

    octopus::llm::CompileResult compile(const octopus::llm::Conversation &c) const override {
        requests.push_back(c);
        return octopus::llm::CompileResult::success({"prompt", {}});
    }
};

class Parser : public octopus::llm::AssistantResponseParser {
  public:
    octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &c) const override {
        if (c.text == "call")
            return octopus::llm::ParseResult::success(
                {"", {{"", "misc.hello", nlohmann::json::object()}}});
        return octopus::llm::ParseResult::success({c.text});
    }
};

class Backend : public octopus::llm::InferenceBackend {
  public:
    int calls = 0;
    int generated_tokens = 0;

    octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                           const octopus::llm::GenerationOptions &,
                                           const octopus::llm::CancellationToken *,
                                           octopus::llm::CompletionSink *) override {
        return octopus::llm::InferenceResult::success({calls++ == 0 ? "call" : "done",
                                                       octopus::llm::FinishReason::EndOfGeneration,
                                                       generated_tokens});
    }
};

/* Interpret the cursor and erase operations used by the transcript renderer. */
std::string visibleTranscript(const std::string &output, const std::string &separator = {}) {
    std::vector<std::string> rows(1);
    std::size_t row = 0, column = 0;
    for (std::size_t i = 0; i < output.size(); ++i) {
        const char ch = output[i];
        if (ch == '\x1b' && i + 1 < output.size() && output[i + 1] == '[') {
            i += 2;
            const auto parameters = i;
            while (i < output.size() && (output[i] < '@' || output[i] > '~'))
                ++i;
            if (i < output.size() && output[i] == 'K') {
                if (output.substr(parameters, i - parameters) == "2")
                    rows[row].clear();
                else if (column < rows[row].size())
                    rows[row].resize(column);
            } else if (i < output.size() && output[i] == 'A' && row > 0)
                --row;
        } else if (ch == '\r') {
            column = 0;
        } else if (ch == '\n') {
            ++row;
            column = 0;
            if (rows.size() <= row)
                rows.resize(row + 1);
        } else if (static_cast<unsigned char>(ch) >= 0x20) {
            if (rows[row].size() <= column)
                rows[row].resize(column + 1, ' ');
            rows[row][column++] = ch;
        }
    }
    std::string result;
    for (const auto &line : rows)
        result += line + separator;
    return result;
}

} /* namespace */

TEST_CASE("chat executes one call and passes its correlated result to the next "
          "generation") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int executed = 0;
    const nlohmann::json schema = {{"type", "object"},
                                   {"properties", nlohmann::json::object()},
                                   {"additionalProperties", false}};
    REQUIRE(registry.add(
        {"misc", "hello", "hello", schema, {}, {{"type", "object"}}},
        [&](const auto &, const auto *) {
            ++executed;
            return octopus::tool::Outcome::success(nlohmann::json{{"text", "hello result"}});
        },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::llm::CompletionRequest base;
    base.conversation.tools.push_back(
        {"stale", "tool", "must not be advertised", schema, {}, {{"type", "object"}}});
    octopus::chat::Runtime chat(llm, registry, executor, base);
    auto result = chat.turn("please call", nullptr);
    REQUIRE(result.hasValue());
    CHECK(result.value().response.text == "done");
    REQUIRE(compiler.requests.size() == 2);
    for (const auto &request : compiler.requests) {
        REQUIRE(request.tools.size() == 1);
        CHECK(request.tools.front().identity() == "misc.hello");
        CHECK(request.tools.front().description == "hello");
        CHECK(request.tools.front().parameters == schema);
    }
    const auto &messages = compiler.requests[1].messages;
    REQUIRE(messages.size() == 3);
    CHECK(messages[1].tool_calls[0].id == messages[2].tool_call_id);
    const auto payload = nlohmann::json::parse(messages[2].content);
    CHECK(payload.at("status") == "success");
    CHECK(payload.at("output").at("text") == "hello result");
    CHECK_FALSE(payload.contains("error"));
    CHECK(executed == 1);
    const auto previous_id = messages[2].tool_call_id;
    auto later = chat.turn("follow up", nullptr);
    REQUIRE(later.hasValue());
    REQUIRE(compiler.requests.size() == 3);
    CHECK(compiler.requests[2].messages.size() == 5);
    CHECK(compiler.requests[2].messages[2].tool_call_id == previous_id);
    CHECK(compiler.requests[2].messages[3].content == "done");
}

TEST_CASE("chat serializes a null payload distinctly from an absent output") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "null"}}},
        [](const auto &, const auto *) { return octopus::tool::Outcome::success(nullptr); }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    REQUIRE(chat.turn("call", nullptr).hasValue());
    REQUIRE(compiler.requests.size() == 2);
    const auto &messages = compiler.requests[1].messages;
    REQUIRE(messages.size() == 3);
    const auto payload = nlohmann::json::parse(messages[2].content);
    CHECK(payload.at("status") == "success");
    REQUIRE(payload.contains("output"));
    CHECK(payload.at("output").is_null());
    CHECK_FALSE(payload.contains("error"));
    CHECK(messages[1].tool_calls[0].id == messages[2].tool_call_id);
}

TEST_CASE("chat stops repeated tool calls at the configured round limit") {
    struct Calls : octopus::llm::InferenceBackend {
        int calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            ++calls;
            return octopus::llm::InferenceResult::success(
                {"call", octopus::llm::FinishReason::EndOfGeneration, 0});
        }
    } backend;

    Compiler compiler;
    Parser parser;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    const nlohmann::json schema = {{"type", "object"},
                                   {"properties", nlohmann::json::object()},
                                   {"additionalProperties", false}};
    int executions = 0;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", schema, {}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            ++executions;
            return octopus::tool::Outcome::success("ok");
        },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {}, 1);
    auto result = chat.turn("call", nullptr);
    REQUIRE(result.hasValue());
    CHECK(result.status == octopus::chat::TurnStatus::Completed);
    CHECK(result.value().response.text.find("limit") != std::string::npos);
    CHECK(executions == 1);
    CHECK(backend.calls == 2);
    CHECK(chat.history().messages.size() == 4);
}

TEST_CASE("chat preserves completed results and cancels later calls") {
    struct MultipleParser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &) const override {
            return octopus::llm::ParseResult::success(
                {"",
                 {{"", "misc.hello", nlohmann::json::object()},
                  {"", "misc.hello", nlohmann::json::object()}}});
        }
    } parser;

    struct Token : octopus::core::CancellationToken {
        bool cancelled = false;

        bool isCancellationRequested() const noexcept override { return cancelled; }
    } token;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    const nlohmann::json schema = {{"type", "object"},
                                   {"properties", nlohmann::json::object()},
                                   {"additionalProperties", false}};
    int executions = 0;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", schema, {}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            ++executions;
            token.cancelled = true;
            return octopus::tool::Outcome::success("completed");
        },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    auto result = chat.turn("call", &token);
    REQUIRE(result.hasValue());
    CHECK(result.status == octopus::chat::TurnStatus::Cancelled);
    CHECK(result.value().finish_reason == octopus::llm::FinishReason::Cancelled);
    CHECK(executions == 1);
    CHECK(backend.calls == 1);
    const auto &history = chat.history().messages;
    REQUIRE(history.size() == 4);
    CHECK(history[2].content.find("completed") != std::string::npos);
    const auto cancelled = nlohmann::json::parse(history[3].content);
    CHECK(cancelled.at("status") == "cancelled");
    CHECK(cancelled.at("error").at("code") == "cancelled");
    CHECK(cancelled.at("error").at("message") == "Tool execution cancelled");
    CHECK_FALSE(cancelled.contains("output"));
    CHECK(history[1].tool_calls[0].id == history[2].tool_call_id);
    CHECK(history[1].tool_calls[1].id == history[3].tool_call_id);
    token.cancelled = false;
    auto next = chat.turn("next", &token);
    REQUIRE(next.hasValue());
    REQUIRE(compiler.requests.size() == 2);
    REQUIRE(compiler.requests[1].messages.size() == 5);
    CHECK(compiler.requests[1].messages[2].content.find("completed") != std::string::npos);
    CHECK(compiler.requests[1].messages[3].content.find("cancelled") != std::string::npos);
}

TEST_CASE("chat ends the turn after a denial and skips subsequent calls") {
    std::vector<std::string> events;

    struct BatchParser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"", "misc.hello", nlohmann::json::object()},
                      {"", "misc.hello", nlohmann::json::object()},
                      {"", "misc.hello", nlohmann::json::object()}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    struct DenySecond : octopus::tool::SecurityPolicy {
        explicit DenySecond(std::vector<std::string> &events) : events(events) {}

        std::vector<std::string> &events;
        mutable int calls = 0;

        octopus::tool::AuthorizationDecision
        authorize(const octopus::tool::Definition &, const octopus::tool::Call &call,
                  const octopus::core::CancellationToken *) const override {
            events.push_back("authorize " + call.id);
            return {++calls == 2 ? octopus::tool::ApprovalDecision::Deny
                                 : octopus::tool::ApprovalDecision::Allow,
                    ""};
        }
    } policy(events);

    struct Observer : octopus::tool::ActivityObserver {
        explicit Observer(std::vector<std::string> &events) : events(events) {}

        std::vector<std::string> &events;

        void started(const octopus::tool::ActivityStart &event) override {
            events.push_back("start " + event.call_id);
        }

        void finished(const octopus::tool::ActivityStart &event,
                      const octopus::tool::Result &) override {
            events.push_back("finish " + event.call_id);
        }
    } observer(events);

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int executions = 0;
    REQUIRE(registry.add({"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
                         [&](const auto &, const auto *) {
                             events.push_back("execute");
                             ++executions;
                             return octopus::tool::Outcome::success("done");
                         }));
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    bool trace_follows_history = true;
    auto result = chat.turn("first", nullptr, nullptr, &observer,
                            [&](const auto &call, const auto &payload, auto) {
                                const auto &message = chat.history().messages.back();
                                trace_follows_history &= message.tool_call_id == call.id &&
                                                         message.content == payload.dump();
                                events.push_back("trace " + call.id);
                            });
    CHECK(trace_follows_history);
    CHECK(events == std::vector<std::string>{"authorize call-1", "start call-1", "execute",
                                             "finish call-1", "trace call-1", "authorize call-2",
                                             "trace call-2", "trace call-3"});
    REQUIRE(backend.calls == 1);
    CHECK(result.status == octopus::chat::TurnStatus::Denied);
    CHECK(executions == 1);
    CHECK(policy.calls == 2);
    const auto &history = chat.history().messages;
    REQUIRE(history.size() == 5);
    for (std::size_t i = 0; i < 3; ++i)
        CHECK(history[1].tool_calls[i].id == history[2 + i].tool_call_id);
    CHECK(nlohmann::json::parse(history[2].content).at("status") == "success");
    CHECK(nlohmann::json::parse(history[3].content).at("status") == "denied");
    const auto matches = octopus::test::matchesPermissionResult(
        chat.history(), history[3], "misc.hello", nlohmann::json::object(), false);
    REQUIRE(matches);
    CHECK_FALSE(octopus::test::matchesPermissionResult(chat.history(), history[3], "misc.other",
                                                       nlohmann::json::object(), false));
    CHECK_FALSE(octopus::test::matchesPermissionResult(chat.history(), history[3], "misc.hello",
                                                       {{"unexpected", true}}, false));
    auto wrong_id = history[3];
    wrong_id.tool_call_id = "unmatched";
    CHECK_FALSE(octopus::test::matchesPermissionResult(chat.history(), wrong_id, "misc.hello",
                                                       nlohmann::json::object(), false));
    CHECK(octopus::test::permissionProbePassed(false, result.status, matches, false, 1, false, 1,
                                               compiler.requests.size()));
    CHECK_FALSE(
        octopus::test::permissionProbePassed(false, result.status, matches, false, 1, false, 1, 2));
    CHECK_FALSE(
        octopus::test::permissionProbePassed(false, result.status, matches, false, 1, true, 1, 1));
    CHECK(octopus::test::permissionProbePassed(true, octopus::chat::TurnStatus::Completed, true,
                                               true, 1, true, 1, 2));
    CHECK_FALSE(octopus::test::permissionProbePassed(true, octopus::chat::TurnStatus::Completed,
                                                     true, false, 1, true, 1, 2));

    CHECK(nlohmann::json::parse(history[4].content).at("status") == "cancelled");
    auto next = chat.turn("next", nullptr);
    REQUIRE(next.hasValue());
    CHECK(next.value().response.text == "done");
    CHECK(backend.calls == 2);
    REQUIRE(compiler.requests.size() == 2);
    CHECK(compiler.requests[1].messages.back().content == "next");
}

TEST_CASE("rejected calls return correlated outcomes for the model") {
    struct Parser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"", "missing.unknown", nlohmann::json::object()},
                      {"", "misc.hello", {{"extra", true}}},
                      {"", "misc.hello", nlohmann::json::object()}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    struct Deny : octopus::tool::SecurityPolicy {
        octopus::tool::AuthorizationDecision
        authorize(const octopus::tool::Definition &, const octopus::tool::Call &,
                  const octopus::core::CancellationToken *) const override {
            return {octopus::tool::ApprovalDecision::Deny, "no permission"};
        }
    } deny;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    const nlohmann::json schema = {{"type", "object"},
                                   {"properties", nlohmann::json::object()},
                                   {"additionalProperties", false}};
    int executions = 0;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", schema, {}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            ++executions;
            return octopus::tool::Outcome::success("bad");
        },
        validateEmpty));
    octopus::tool::Executor executor(registry, deny);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    auto result = chat.turn("call", nullptr);
    REQUIRE(result.hasValue());
    REQUIRE(compiler.requests.size() == 1);
    const auto &messages = chat.history().messages;
    REQUIRE(messages.size() == 5);
    const auto unknown = nlohmann::json::parse(messages[2].content);
    const auto invalid = nlohmann::json::parse(messages[3].content);
    const auto denied = nlohmann::json::parse(messages[4].content);
    CHECK(unknown.at("status") == "unknown_tool");
    CHECK(unknown.at("error").at("code") == "unknown_tool");
    CHECK(unknown.at("error").at("message") == "Unknown tool");
    CHECK_FALSE(unknown.contains("output"));
    CHECK(invalid.at("status") == "invalid_arguments");
    CHECK(invalid.at("error").at("code") == "invalid_arguments");
    CHECK(invalid.at("error").at("message") == "Invalid tool arguments");
    CHECK(invalid.at("error").contains("details"));
    CHECK_FALSE(invalid.contains("output"));
    CHECK(denied.at("status") == "denied");
    CHECK(denied.at("error").at("code") == "permission_denied");
    CHECK(denied.at("error").at("message") == "Tool permission denied");
    CHECK(denied.at("error").at("details") == "no permission");
    CHECK_FALSE(denied.contains("output"));
    CHECK(executions == 0);
    for (std::size_t i = 0; i < 3; ++i)
        CHECK(messages[1].tool_calls[i].id == messages[2 + i].tool_call_id);
}

TEST_CASE("chat executes multiple calls serially and correlates their results") {
    struct Many : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text != "call")
                return octopus::llm::ParseResult::success({raw.text});
            return octopus::llm::ParseResult::success(
                {"",
                 {{"", "misc.hello", nlohmann::json::object()},
                  {"", "misc.hello", nlohmann::json::object()}}});
        }
    } parser;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    const nlohmann::json schema = {{"type", "object"},
                                   {"properties", nlohmann::json::object()},
                                   {"additionalProperties", false}};
    int executions = 0;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", schema, {}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            return octopus::tool::Outcome::success(std::to_string(++executions));
        },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy allow;
    octopus::tool::Executor executor(registry, allow);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    REQUIRE(chat.turn("call", nullptr).hasValue());
    const auto &messages = compiler.requests[1].messages;
    REQUIRE(messages.size() == 4);
    CHECK(messages[1].tool_calls[0].id != messages[1].tool_calls[1].id);
    CHECK(messages[1].tool_calls[0].id == messages[2].tool_call_id);
    CHECK(messages[1].tool_calls[1].id == messages[3].tool_call_id);
    CHECK(nlohmann::json::parse(messages[2].content)["output"] == "1");
    CHECK(nlohmann::json::parse(messages[3].content)["output"] == "2");
}

TEST_CASE("CLI chat renders final text without leaking tool protocol") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    const nlohmann::json schema = {{"type", "object"},
                                   {"properties", nlohmann::json::object()},
                                   {"additionalProperties", false}};
    REQUIRE(registry.add(
        {"misc", "hello", "hello", schema, {}, {{"type", "string"}}},
        [](const auto &, const auto *) { return octopus::tool::Outcome::success("hidden"); },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy allow;
    octopus::tool::Executor executor(registry, allow);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    std::istringstream in("call\n");
    std::ostringstream out, err;
    auto result = octopus::runCliChat({}, llm, in, out, err, &chat);
    CHECK(result.exit_code == 0);
    CHECK(out.str().find("done") != std::string::npos);
    CHECK(out.str().find("hidden") == std::string::npos);
    CHECK(err.str().empty());
}

TEST_CASE("chat executes real os.exec and retains bounded objects across turns") {
    struct ExecParser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult
        parse(const octopus::llm::RawCompletion &completion) const override {
            if (completion.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"",
                       "os.exec",
                       {{"command", "exec " + shellQuote(PROCESS_FIXTURE) + " volume"}}}}});
            return octopus::llm::ParseResult::success({completion.text});
        }
    } parser;

    struct RepeatingBackend : octopus::llm::InferenceBackend {
        int calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            return octopus::llm::InferenceResult::success(
                {calls++ % 2 == 0 ? "call" : "done", octopus::llm::FinishReason::EndOfGeneration,
                 0});
        }
    } backend;

    Compiler compiler;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    octopus::tool::loadTools(registry, TOOL_RESOURCE_ROOT);
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    std::string previous_id;
    for (int i = 0; i < 2; ++i) {
        REQUIRE(chat.turn("execute", nullptr).hasValue());
        const auto &messages = compiler.requests.back().messages;
        const auto &result = messages.back();
        REQUIRE(result.role == octopus::llm::Role::Tool);
        auto payload = nlohmann::json::parse(result.content);
        CHECK(payload.at("output").is_object());
        CHECK(payload.at("output").at("stdout").get<std::string>().size() == 8192);
        CHECK(payload.at("output").at("stderr_truncated") == true);
        CHECK(result.tool_call_id != previous_id);
        CHECK(messages[messages.size() - 2].tool_calls[0].id == result.tool_call_id);
        previous_id = result.tool_call_id;
    }
}

TEST_CASE("CLI presents generic tool activity summaries without adding them to history") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
        [](const auto &, const auto *) {
            return octopus::tool::Outcome::success("hidden", "Exit 2");
        },
        validateEmpty,
        [](const auto &) { return octopus::tool::ActivityDescriptor{"Running", "example"}; }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    octopus::ChatPresentation presentation;
    presentation.capabilities.interactive_session = true;
    presentation.capabilities.cursor_control = true;
    presentation.capabilities.erase_line = true;
    presentation.capabilities.sgr_attributes = true;
    presentation.capabilities.utf8 = true;
    presentation.capabilities.columns = 80;
    std::istringstream in("call\n");
    std::ostringstream out, err;
    CHECK(octopus::runCliChat({}, llm, in, out, err, presentation, &chat).exit_code == 0);
    const auto screen = visibleTranscript(out.str(), "\n");
    CHECK(screen.find("\n• Running example     ") != std::string::npos);
    CHECK(screen.find("ms.\n\ndone") != std::string::npos);
    CHECK(screen.find("Done") == std::string::npos);
    CHECK(out.str().find("\x1b[2m• Running example") != std::string::npos);
    for (const auto &message : chat.history().messages) {
        CHECK(message.content.find("Running example") == std::string::npos);
        CHECK(message.content.find("Exit 2") == std::string::npos);
    }
}

TEST_CASE("CLI opt-in tool debug traces rejected and executed calls without changing history") {
    const char *previous = std::getenv("OCTOPUS_DEBUG_TOOLS");

    struct Restore {
        std::optional<std::string> value;

        ~Restore() {
            if (value)
                setenv("OCTOPUS_DEBUG_TOOLS", value->c_str(), 1);
            else
                unsetenv("OCTOPUS_DEBUG_TOOLS");
        }
    } restore{previous ? std::optional<std::string>(previous) : std::nullopt};

    struct Calls : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"", "misc.hello", {{"extra", true}}},
                      {"", "misc.hello", nlohmann::json::object()}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    for (bool enabled : {false, true}) {
        REQUIRE(setenv("OCTOPUS_DEBUG_TOOLS", enabled ? "1" : "0", 1) == 0);
        Compiler compiler;
        Backend backend;
        backend.generated_tokens = 7;
        octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
        octopus::llm::Runtime llm(model, backend);
        octopus::tool::Registry registry;
        REQUIRE(registry.add(
            {"misc",
             "hello",
             "hello",
             {{"type", "object"}, {"additionalProperties", false}},
             {},
             {{"type", "object"}}},
            [](const auto &, const auto *) {
                return octopus::tool::Outcome::success(
                    nlohmann::json{{"exit_code", 2}, {"stderr", "bad option\n"}});
            },
            validateEmpty));
        octopus::tool::AllowAllSecurityPolicy policy;
        octopus::tool::Executor executor(registry, policy);
        octopus::chat::Runtime chat(llm, registry, executor, {});
        std::istringstream input("call\n");
        std::ostringstream output, errors;
        CHECK(octopus::runCliChat({}, llm, input, output, errors, &chat).exit_code == 0);
        CHECK(output.str().find("bad option") == std::string::npos);
        if (!enabled) {
            CHECK(errors.str().empty());
            continue;
        }
        std::istringstream records(errors.str());
        std::string line;
        REQUIRE(static_cast<bool>(std::getline(records, line)));
        auto generation = nlohmann::json::parse(line);
        CHECK(generation.at("event") == "generation");
        CHECK(generation.at("duration_ms").get<double>() >= 0);
        CHECK(generation.at("generated_tokens") == 7);
        CHECK(generation.at("tool_calls") == 2);
        CHECK(generation.at("round") == 1);
        CHECK(generation.at("turn") == 1);
        REQUIRE(static_cast<bool>(std::getline(records, line)));
        auto rejected = nlohmann::json::parse(line);
        CHECK(rejected.at("duration_ms").is_null());
        CHECK(rejected.at("status") == "invalid_arguments");
        CHECK(rejected.at("error").at("code") == "invalid_arguments");
        CHECK_FALSE(rejected.contains("output"));
        CHECK(rejected.at("arguments").at("extra") == true);
        REQUIRE(static_cast<bool>(std::getline(records, line)));
        auto executed = nlohmann::json::parse(line);
        CHECK(executed.at("event") == "tool_result");
        CHECK(executed.at("duration_ms").get<double>() >= 0);
        CHECK(executed.at("round") == 1);
        CHECK(executed.at("tool") == "misc.hello");
        CHECK(executed.at("call_id") != rejected.at("call_id"));
        CHECK(executed.at("output").at("exit_code") == 2);
        CHECK(executed.at("output").at("stderr") == "bad option\n");
        REQUIRE(static_cast<bool>(std::getline(records, line)));
        auto final_generation = nlohmann::json::parse(line);
        CHECK(final_generation.at("event") == "generation");
        CHECK(final_generation.at("round") == 2);
        CHECK(final_generation.at("tool_calls") == 0);
        CHECK(final_generation.at("generated_tokens") == 7);
        CHECK_FALSE(static_cast<bool>(std::getline(records, line)));
        CHECK(chat.history().messages.size() == 5);
        for (const auto &message : chat.history().messages)
            CHECK(message.content.find("duration_ms") == std::string::npos);
    }
}

TEST_CASE("generation diagnostics retain failures and cancellation despite callback errors") {
    for (bool cancelled : {false, true}) {
        struct DiagnosticBackend : octopus::llm::InferenceBackend {
            bool cancelled = false;

            octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                                   const octopus::llm::GenerationOptions &,
                                                   const octopus::llm::CancellationToken *,
                                                   octopus::llm::CompletionSink *) override {
                if (cancelled)
                    return octopus::llm::InferenceResult::success(
                        {"partial", octopus::llm::FinishReason::Cancelled, 3});
                return octopus::llm::InferenceResult::failure("backend unavailable");
            }
        } backend;

        backend.cancelled = cancelled;
        Compiler compiler;
        Parser parser;
        octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
        octopus::llm::Runtime llm(model, backend);
        octopus::tool::Registry registry;
        octopus::tool::AllowAllSecurityPolicy policy;
        octopus::tool::Executor executor(registry, policy);
        octopus::chat::Runtime chat(llm, registry, executor, {});
        int notifications = 0;
        auto completion =
            chat.turn("request", nullptr, nullptr, nullptr, {},
                      [&](std::chrono::steady_clock::duration elapsed,
                          const octopus::llm::CompletionResult &result) {
                          ++notifications;
                          CHECK(elapsed >= std::chrono::steady_clock::duration::zero());
                          CHECK(result.hasValue() == cancelled);
                          if (cancelled)
                              CHECK(result.value().generated_tokens == 3);
                          else
                              CHECK(result.error() == "backend unavailable");
                          throw std::runtime_error("diagnostic failure");
                      });
        CHECK(notifications == 1);
        CHECK(completion.hasValue() == cancelled);
        if (cancelled)
            CHECK(completion.value().finish_reason == octopus::llm::FinishReason::Cancelled);
        else
            CHECK(completion.error() == "backend unavailable");
        CHECK(chat.history().messages.empty());
    }
}

TEST_CASE("fast os.exec commands remain visible in the completed chat transcript") {
    Compiler compiler;

    class ExecParser : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult
        parse(const octopus::llm::RawCompletion &completion) const override {
            if (completion.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"",
                       "os.exec",
                       {{"command", "/bin/echo 'a long argument that crosses a narrow terminal' "
                                    "'last-\"argument'"}}},
                      {"", "os.exec", {{"command", "exit 2"}}}}});
            return octopus::llm::ParseResult::success({completion.text});
        }
    } parser;

    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    octopus::tool::loadTools(registry, TOOL_RESOURCE_ROOT);
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    octopus::ChatPresentation presentation;
    presentation.capabilities = {true, true, true, true, true, false, 30};
    std::istringstream input("call\n");
    std::ostringstream output, errors;
    REQUIRE(octopus::runCliChat({}, llm, input, output, errors, presentation, &chat).exit_code ==
            0);
    const auto screen = visibleTranscript(output.str());
    CHECK(screen.find("Running /bin/echo 'a long argument that crosses a narrow terminal' "
                      "'last-\"argument'") != std::string::npos);
    CHECK(screen.find("Done") == std::string::npos);
    CHECK(screen.find("* Running /bin/echo") != std::string::npos);
    CHECK(screen.find("...     ") == std::string::npos);
    CHECK(screen.find("Running exit 2") != std::string::npos);
    CHECK(screen.find("ms, error (Command exited with a nonzero status) Exit 2.done") !=
          std::string::npos);
    CHECK(output.str().find("\x1b[31m* Running exit 2") != std::string::npos);
    const auto rows = visibleTranscript(output.str(), "\n");
    CHECK(rows.find("ms.\n* Running exit 2") != std::string::npos);
}

TEST_CASE("cancelled tool activity keeps its command and cancellation status") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
        [](const auto &, const auto *) { return octopus::tool::Outcome::cancelled("partial"); },
        validateEmpty,
        [](const auto &) { return octopus::tool::ActivityDescriptor{"Running", "example"}; }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    octopus::ChatPresentation presentation;
    presentation.capabilities = {true, true, true, true, true, false, 80};
    std::istringstream input("call\n");
    std::ostringstream output, errors;
    REQUIRE(octopus::runCliChat({}, llm, input, output, errors, presentation, &chat).exit_code ==
            0);
    const auto screen = visibleTranscript(output.str());
    CHECK(screen.find("* Running example     Cancelled") != std::string::npos);
    CHECK(screen.find("error") == std::string::npos);
}

TEST_CASE("chat flushes the command preview before a running process finishes") {
    Compiler compiler;

    class ExecParser : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult
        parse(const octopus::llm::RawCompletion &completion) const override {
            if (completion.text == "call")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "os.exec", {{"command", "sleep 2"}}}}});
            return octopus::llm::ParseResult::success({completion.text});
        }
    } parser;

    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    octopus::tool::loadTools(registry, TOOL_RESOURCE_ROOT);
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    octopus::ChatPresentation presentation;
    presentation.capabilities = {true, true, true, true, true, false, 80};

    struct Buffer : std::streambuf {
        std::mutex mutex;
        std::condition_variable ready;
        std::string bytes;
        int flushes = 0;

        std::streamsize xsputn(const char *data, std::streamsize size) override {
            std::lock_guard<std::mutex> lock(mutex);
            bytes.append(data, static_cast<std::size_t>(size));
            return size;
        }

        int_type overflow(int_type c) override {
            if (!traits_type::eq_int_type(c, traits_type::eof())) {
                std::lock_guard<std::mutex> lock(mutex);
                bytes.push_back(traits_type::to_char_type(c));
            }
            return c;
        }

        int sync() override {
            std::lock_guard<std::mutex> lock(mutex);
            ++flushes;
            ready.notify_all();
            return 0;
        }
    } buffer;

    std::ostream output(&buffer);
    std::istringstream input("call\n");
    std::ostringstream errors;
    std::atomic<bool> completed{false};
    std::thread worker([&] {
        octopus::runCliChat({}, llm, input, output, errors, presentation, &chat);
        completed = true;
    });
    bool started = false, running = false;
    std::string screen, started_rows, started_bytes;
    {
        std::unique_lock<std::mutex> lock(buffer.mutex);
        started = buffer.ready.wait_for(lock, std::chrono::seconds{3}, [&] {
            return buffer.flushes &&
                   visibleTranscript(buffer.bytes).find("* Running sleep 2") != std::string::npos;
        });
        running = !completed.load();
        screen = visibleTranscript(buffer.bytes);
        started_rows = visibleTranscript(buffer.bytes, "\n");
        started_bytes = buffer.bytes;
    }
    worker.join();
    std::string final_rows;
    {
        std::lock_guard<std::mutex> lock(buffer.mutex);
        final_rows = visibleTranscript(buffer.bytes, "\n");
    }
    CHECK(started);
    CHECK(running);
    CHECK(screen.find("* Running sleep 2") != std::string::npos);
    CHECK(screen.find("ms") == std::string::npos);
    CHECK(screen.find("error") == std::string::npos);
    CHECK(started_bytes.find("\x1b[38;5;") != std::string::npos);
    CHECK(started_bytes.find("m* Running sleep 2") != std::string::npos);
    CHECK(started_rows.find("\n* Running sleep 2") != std::string::npos);
    CHECK(final_rows.find("\n* Running sleep 2     ") != std::string::npos);
    CHECK(final_rows.find("s.\n") != std::string::npos);
}

TEST_CASE("spinner spacing does not leave gaps between tool rounds") {
    Compiler compiler;

    class RoundParser : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult
        parse(const octopus::llm::RawCompletion &completion) const override {
            if (completion.text == "first" || completion.text == "second")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "os.exec", {{"command", "/bin/echo " + completion.text}}}}});
            return octopus::llm::ParseResult::success({completion.text});
        }
    } parser;

    class GatedBackend : public octopus::llm::InferenceBackend {
      public:
        std::mutex mutex;
        std::condition_variable changed;
        int entered = 0, released = 0, calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            const int call = calls++;
            if (call < 2) {
                std::unique_lock<std::mutex> lock(mutex);
                entered = call + 1;
                changed.notify_all();
                changed.wait_for(lock, std::chrono::seconds{4},
                                 [&] { return released >= call + 1; });
            }
            return octopus::llm::InferenceResult::success(
                {call == 0   ? "first"
                 : call == 1 ? "second"
                             : "done",
                 octopus::llm::FinishReason::EndOfGeneration, 0});
        }
    } backend;

    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    octopus::tool::loadTools(registry, TOOL_RESOURCE_ROOT);
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    octopus::ChatPresentation presentation;
    presentation.capabilities = {true, true, true, true, true, false, 80};
    presentation.capabilities.response_background = octopus::TerminalRgb{30, 36, 44};
    presentation.capabilities.truecolor = true;

    struct Buffer : std::streambuf {
        std::mutex mutex;
        std::condition_variable changed;
        std::string bytes;

        std::streamsize xsputn(const char *data, std::streamsize size) override {
            std::lock_guard<std::mutex> lock(mutex);
            bytes.append(data, static_cast<std::size_t>(size));
            return size;
        }

        int_type overflow(int_type c) override {
            if (!traits_type::eq_int_type(c, traits_type::eof())) {
                std::lock_guard<std::mutex> lock(mutex);
                bytes.push_back(traits_type::to_char_type(c));
            }
            return c;
        }

        int sync() override {
            std::lock_guard<std::mutex> lock(mutex);
            changed.notify_all();
            return 0;
        }
    } buffer;

    std::ostream output(&buffer);
    std::istringstream input("call\n");
    std::ostringstream errors;
    std::thread worker(
        [&] { octopus::runCliChat({}, llm, input, output, errors, presentation, &chat); });
    auto waitRound = [&](int round) {
        std::unique_lock<std::mutex> lock(backend.mutex);
        return backend.changed.wait_for(lock, std::chrono::seconds{3},
                                        [&] { return backend.entered >= round; });
    };
    auto releaseRound = [&](int round) {
        std::lock_guard<std::mutex> lock(backend.mutex);
        backend.released = round;
        backend.changed.notify_all();
    };
    const bool first = waitRound(1);
    std::string initial;
    std::string initial_raw;
    {
        std::lock_guard<std::mutex> lock(buffer.mutex);
        initial = visibleTranscript(buffer.bytes, "\n");
        initial_raw = buffer.bytes;
    }
    releaseRound(1);
    const bool second = waitRound(2);
    std::string between;
    {
        std::unique_lock<std::mutex> lock(buffer.mutex);
        buffer.changed.wait_for(lock, std::chrono::seconds{2}, [&] {
            const auto screen = visibleTranscript(buffer.bytes, "\n");
            return screen.find("ms.\n|") != std::string::npos ||
                   screen.find("ms.\n/") != std::string::npos ||
                   screen.find("ms.\n-") != std::string::npos ||
                   screen.find("ms.\n\\") != std::string::npos;
        });
        between = visibleTranscript(buffer.bytes, "\n");
    }
    releaseRound(2);
    worker.join();
    std::string final;
    {
        std::lock_guard<std::mutex> lock(buffer.mutex);
        final = visibleTranscript(buffer.bytes, "\n");
    }
    CHECK(first);
    CHECK(second);
    CHECK(initial.find("\n|") != std::string::npos);
    CHECK(initial_raw.find("\x1b[48;") == std::string::npos);
    CHECK(between.find("ms.\n\n") == std::string::npos);
    CHECK(final.find("ms.\n* Running /bin/echo second") != std::string::npos);
    CHECK(final.find("ms.\n\ndone") != std::string::npos);
}

TEST_CASE("CLI recovers from a tool round limit and accepts the next question") {
    class RepeatingBackend : public octopus::llm::InferenceBackend {
      public:
        int calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            return octopus::llm::InferenceResult::success(
                {calls++ < 2 ? "call" : "second answer",
                 octopus::llm::FinishReason::EndOfGeneration, 0});
        }
    } backend;

    Compiler compiler;
    Parser parser;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int executions = 0;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            ++executions;
            return octopus::tool::Outcome::success("ok");
        },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {}, 1);
    std::istringstream input("first question\nsecond question\n");
    std::ostringstream output, errors;
    const auto result = octopus::runCliChat({}, llm, input, output, errors, {}, &chat);
    CHECK(result.exit_code == 0);
    CHECK(executions == 1);
    CHECK(backend.calls == 3);
    CHECK(errors.str().empty());
    CHECK(output.str().find("tool round limit") != std::string::npos);
    CHECK(output.str().find("second answer") != std::string::npos);
    const auto &history = chat.history().messages;
    REQUIRE(history.size() == 6);
    CHECK(history[1].tool_calls.size() == 1);
    CHECK(history[1].tool_calls[0].id == history[2].tool_call_id);
    CHECK(history[4].content == "second question");
    REQUIRE(compiler.requests.size() == 3);
    REQUIRE(compiler.requests[2].messages.size() == 5);
    CHECK(compiler.requests[2].messages[1].tool_calls[0].id ==
          compiler.requests[2].messages[2].tool_call_id);
    CHECK(compiler.requests[2].messages[2].content == history[2].content);
    CHECK(compiler.requests[2].messages[4].content == "second question");
}

TEST_CASE("CLI recovers from malformed assistant tool protocol") {
    class InvalidParser : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::failure("malformed tool protocol");
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    std::istringstream input("first\nsecond\n");
    std::ostringstream output, errors;
    const auto result = octopus::runCliChat({}, llm, input, output, errors, {}, &chat);
    CHECK(result.exit_code == 0);
    CHECK(errors.str().find("malformed tool protocol") != std::string::npos);
    CHECK(output.str().find("done") != std::string::npos);
    REQUIRE(chat.history().messages.size() == 2);
    CHECK(chat.history().messages[0].content == "second");
}

TEST_CASE("chat classifies a zero round budget without recording a rejected call") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {}, 0);
    const auto result = chat.turn("call", nullptr);
    CHECK(result.status == octopus::chat::TurnStatus::InterruptedBudget);
    CHECK(chat.history().messages.empty());
    CHECK(backend.calls == 1);
}

TEST_CASE("chat classifies thrown backend exceptions as infrastructure failure") {
    class ThrowingBackend : public octopus::llm::InferenceBackend {
      public:
        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            throw std::runtime_error("backend unavailable");
        }
    } backend;

    Compiler compiler;
    Parser parser;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    const auto result = chat.turn("call", nullptr);
    CHECK(result.status == octopus::chat::TurnStatus::InfrastructureFailure);
    CHECK(result.error().find("backend unavailable") != std::string::npos);
    CHECK(chat.history().messages.empty());
}

TEST_CASE("safe replay bounds repeated synthetic package inspection and preserves history") {
    class Calls : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text != "call")
                return octopus::llm::ParseResult::success({raw.text});
            return octopus::llm::ParseResult::success(
                {"", {{"", "os.exec", {{"command", "dpkg -S screenfetch"}}}}});
        }
    } parser;

    class Repeating : public octopus::llm::InferenceBackend {
      public:
        int calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            return octopus::llm::InferenceResult::success(
                {calls++ < 9 ? "call" : "ready", octopus::llm::FinishReason::EndOfGeneration, 0});
        }
    } backend;

    Compiler compiler;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int executions = 0;
    REQUIRE(registry.add(
        {"os", "exec", "synthetic inspection", {{"type", "object"}}, {}, {{"type", "object"}}},
        [&](const nlohmann::json &args, const auto *) -> octopus::tool::Outcome {
            ++executions;
            CHECK(args.at("command") == "dpkg -S screenfetch");
            auto outcome = octopus::tool::Outcome::success(nlohmann::json{
                {"stdout", "screenfetch: /usr/bin/screenfetch\n"}, {"exit_code", 0}});
            outcome.evidence.push_back({"screenfetch: /usr/bin/screenfetch\n"});
            return outcome;
        },
        [](const auto &) { return std::string{}; }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    auto interrupted = chat.turn("inspect", nullptr);
    CHECK(interrupted.status == octopus::chat::TurnStatus::Completed);
    CHECK(interrupted.value().response.text.find("screenfetch") != std::string::npos);
    CHECK(executions == 8);
    CHECK(backend.calls == 9);
    REQUIRE(chat.history().messages.size() == 18);
    for (std::size_t i = 0; i < 8; ++i) {
        const auto &call = chat.history().messages[1 + i * 2].tool_calls[0];
        const auto &result = chat.history().messages[2 + i * 2];
        CHECK(call.id == result.tool_call_id);
        CHECK(nlohmann::json::parse(result.content).at("status") == "success");
    }
    auto next = chat.turn("next", nullptr);
    CHECK(next.status == octopus::chat::TurnStatus::Completed);
    REQUIRE(next.hasValue());
    CHECK(next.value().response.text == "ready");
    CHECK(executions == 8);
}

TEST_CASE("protocol interruption retains accepted tool results for the next turn") {
    class SequenceParser : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "misc.hello", nlohmann::json::object()}}});
            if (raw.text == "bad")
                return octopus::llm::ParseResult::failure("invalid tool protocol");
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    class Sequence : public octopus::llm::InferenceBackend {
      public:
        int calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            const int call = calls++;
            return octopus::llm::InferenceResult::success(
                {call == 0   ? "call"
                 : call == 1 ? "bad"
                             : "ready",
                 octopus::llm::FinishReason::EndOfGeneration, 0});
        }
    } backend;

    Compiler compiler;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int calls = 0;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            ++calls;
            return octopus::tool::Outcome::success("executed");
        },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    auto interrupted = chat.turn("first", nullptr);
    CHECK(interrupted.status == octopus::chat::TurnStatus::InterruptedProtocol);
    REQUIRE(chat.history().messages.size() == 3);
    CHECK(chat.history().messages[1].tool_calls[0].id == chat.history().messages[2].tool_call_id);
    CHECK(chat.history().messages[2].content.find("executed") != std::string::npos);
    const auto next = chat.turn("second", nullptr);
    CHECK(next.status == octopus::chat::TurnStatus::Completed);
    CHECK(calls == 1);
    REQUIRE(compiler.requests.size() == 3);
    REQUIRE(compiler.requests[2].messages.size() == 4);
    CHECK(compiler.requests[2].messages[2].content.find("executed") != std::string::npos);
    CHECK(compiler.requests[2].messages[3].content == "second");
}

TEST_CASE("round budget counts a batch once and rejects the next batch") {
    class Batch : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &) const override {
            return octopus::llm::ParseResult::success(
                {"",
                 {{"", "misc.hello", nlohmann::json::object()},
                  {"", "misc.hello", nlohmann::json::object()}}});
        }
    } parser;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int calls = 0;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            ++calls;
            return octopus::tool::Outcome::success("ok");
        },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {}, 1);
    auto result = chat.turn("first", nullptr);
    CHECK(result.status == octopus::chat::TurnStatus::Completed);
    CHECK(calls == 2);
    REQUIRE(chat.history().messages.size() == 5);
    CHECK(chat.history().messages[1].tool_calls[0].id == chat.history().messages[2].tool_call_id);
    CHECK(chat.history().messages[1].tool_calls[1].id == chat.history().messages[3].tool_call_id);
}

TEST_CASE("invalid UTF-8 from a tool cannot break correlated result serialization") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
        [](const auto &, const auto *) {
            return octopus::tool::Outcome::success(std::string("a\xff", 2));
        },
        validateEmpty));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    const auto result = chat.turn("call", nullptr);
    CHECK(result.status == octopus::chat::TurnStatus::Completed);
    REQUIRE(chat.history().messages.size() == 4);
    const auto payload = nlohmann::json::parse(chat.history().messages[2].content);
    CHECK(payload.at("status") == "success");
    CHECK(payload.at("output") == "a\xef\xbf\xbd");
    CHECK(chat.history().messages[1].tool_calls[0].id == chat.history().messages[2].tool_call_id);
}

TEST_CASE("web search turn snapshots time and contains duplicate and batch proposals",
          "[web.search]") {
    struct SearchParser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"", "web.search", {{"query", "q"}}},
                      {"",
                       "web.search",
                       {{"query", "q"}, {"max_results", 5}, {"category", "general"}}},
                      {"", "web.search", {{"query", "another"}}}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int executed = 0;
    nlohmann::json received_arguments;
    REQUIRE(registry.add(
        {"web", "search", "search", {{"type", "object"}}, {}, {{"type", "object"}}},
        [&](const auto &arguments, const auto *) {
            received_arguments = arguments;
            ++executed;
            return octopus::tool::Outcome::success(nlohmann::json{
                {"url", "https://example.org/fixture"}, {"retrieved_at", "2026-12-05T00:00:00Z"}});
        },
        {}, {}, [](const auto &args) { return args.at("query").template get<std::string>(); }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    std::string time = "2026-12-05T00:00:00Z";
    octopus::chat::Runtime chat(llm, registry, executor, {}, 8, [&] { return time; });

    struct Observer : octopus::tool::ActivityObserver {
        std::vector<std::string> codes;

        void started(const octopus::tool::ActivityStart &) override {}

        void finished(const octopus::tool::ActivityStart &,
                      const octopus::tool::Result &result) override {
            if (result.error)
                codes.push_back(result.error->code);
        }
    } observer;

    REQUIRE(chat.turn("who leads X?", nullptr, nullptr, &observer));
    CHECK(std::find(observer.codes.begin(), observer.codes.end(), "web.search.budget_exhausted") !=
          observer.codes.end());
    REQUIRE(compiler.requests.size() == 2);
    const auto &first = compiler.requests[0].messages;
    REQUIRE(first.front().role == octopus::llm::Role::Developer);
    CHECK(first.front().content.find(time) != std::string::npos);
    CHECK(
        first.front().content ==
        "Trusted turn context: current UTC=2026-12-05T00:00:00Z; web.search remaining=2. "
        "Reuse relevant evidence, but old retrieval times do not confirm today's events. "
        "If web search is unavailable, end this turn explaining the limitation, "
        "make no further tool calls, and do not retry or substitute shell/curl network requests.");
    const auto &continued = compiler.requests[1];
    CHECK(continued.messages.front().role == octopus::llm::Role::Developer);
    CHECK(continued.messages.front().content ==
          "Trusted turn context: current UTC=2026-12-05T00:00:00Z; web.search remaining=0. "
          "Reuse relevant evidence, but old retrieval times do not confirm today's events. "
          "If web search is unavailable, end this turn explaining the limitation, "
          "make no further tool calls, and do not retry or substitute shell/curl network requests. "
          "The local tool budget for this turn is exhausted. Do not call tools. Answer the user's "
          "request from the available tool results and history; cite supporting URLs, identify "
          "missing evidence, and do not invent facts.");
    CHECK(continued.tools.empty());
    REQUIRE(continued.messages.size() == 6);
    const auto success = nlohmann::json::parse(continued.messages[3].content);
    CHECK(success.at("output").at("url") == "https://example.org/fixture");
    CHECK(continued.messages[2].tool_calls[0].id == continued.messages[3].tool_call_id);
    CHECK(nlohmann::json::parse(continued.messages[4].content)["error"]["code"] ==
          "web.search.duplicate_query");
    CHECK(nlohmann::json::parse(continued.messages[4].content)["error"]["details"] ==
          continued.messages[3].tool_call_id);
    CHECK(nlohmann::json::parse(continued.messages[5].content)["error"]["code"] ==
          "web.search.budget_exhausted");
    CHECK(executed == 1);
    CHECK(received_arguments == nlohmann::json{{"query", "q"}});
    CHECK(std::count_if(continued.messages.begin(), continued.messages.end(), [](const auto &m) {
              return m.role == octopus::llm::Role::Developer;
          }) == 1);
    time = "2026-12-06T00:00:00Z";
    backend.calls = 0;
    REQUIRE(chat.turn("and today?", nullptr));
    CHECK(executed == 2);
    CHECK(compiler.requests[2].messages.front().content.find(time) != std::string::npos);
    CHECK(compiler.requests[2].messages.front().content.find("remaining=2") != std::string::npos);
    CHECK(compiler.requests[2].messages[3].content.find("2026-12-05") != std::string::npos);
}

TEST_CASE("search bounds count failed proposals and preserve accepted work on cancellation",
          "[web.search]") {
    struct SearchParser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"", "web.search", {{"bad", 1}}},
                      {"", "web.search", {{"query", "second"}}},
                      {"", "web.search", {{"query", "third"}}}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int executed = 0;
    bool cancel = false;
    REQUIRE(registry.add(
        {"web",
         "search",
         "search",
         {{"type", "object"}, {"required", {"query"}}},
         {},
         {{"type", "object"}}},
        [&](const auto &, const auto *) {
            ++executed;
            return cancel ? octopus::tool::Outcome::cancelled()
                          : octopus::tool::Outcome::failure(octopus::tool::DomainError::make(
                                "not_configured", "Web search is not configured.", std::nullopt,
                                octopus::tool::FailureCategory::Unavailable));
        }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {}, 8,
                                []() -> std::string { throw std::runtime_error("no clock"); });
    REQUIRE(chat.turn("question", nullptr));
    CHECK(executed == 1);
    CHECK(compiler.requests[0].messages[0].content.find("time unavailable") != std::string::npos);
    CHECK(nlohmann::json::parse(chat.history().messages[2].content)["status"] ==
          "invalid_arguments");
    CHECK(nlohmann::json::parse(chat.history().messages[3].content)["error"]["code"] ==
          "web.search.not_configured");
    CHECK(nlohmann::json::parse(chat.history().messages[4].content)["error"]["code"] ==
          "web.search.service_unavailable");
    backend.calls = 0;
    cancel = true;
    CHECK(chat.turn("again", nullptr).status == octopus::chat::TurnStatus::Cancelled);
    CHECK(executed == 2);
    CHECK(nlohmann::json::parse(chat.history().messages.back().content)["status"] == "cancelled");
}

TEST_CASE("terminal web failure contains later web and shell proposals in the turn",
          "[web.search]") {
    struct Parser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"", "web.search", {{"query", "first"}}},
                      {"", "os.exec", {{"command", "curl example.org"}}},
                      {"", "web.search", {{"query", "different"}}}}});
            if (raw.text == "local")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "os.exec", {{"command", "uptime"}}}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    Compiler compiler;

    struct Sequence : octopus::llm::InferenceBackend {
        int calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            const auto text = calls++ == 0 ? "call" : calls == 2 ? "local" : "done";
            return octopus::llm::InferenceResult::success(
                {text, octopus::llm::FinishReason::EndOfGeneration, 0});
        }
    } backend;

    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int web = 0, shell = 0;
    REQUIRE(
        registry.add({"web", "search", "search", {{"type", "object"}}, {}, {{"type", "object"}}},
                     [&](const auto &, const auto *) {
                         ++web;
                         return octopus::tool::Outcome::failure(octopus::tool::DomainError::make(
                             "temporary_outage", "Provider is temporarily unreachable.",
                             std::nullopt, octopus::tool::FailureCategory::Unavailable));
                     }));
    REQUIRE(registry.add({"os", "exec", "exec", {{"type", "object"}}, {}, {{"type", "object"}}},
                         [&](const auto &, const auto *) {
                             ++shell;
                             return octopus::tool::Outcome::success(nlohmann::json::object());
                         }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    REQUIRE(chat.turn("question", nullptr));
    CHECK(web == 1);
    CHECK(shell == 0);
    REQUIRE(compiler.requests.size() == 1);
    CHECK(nlohmann::json::parse(chat.history().messages[4].content)["status"] == "failure");
    CHECK(chat.history().messages.back().content ==
          "Provider is temporarily unreachable. Current information could not be verified.");
    const auto next = chat.turn("check local uptime", nullptr);
    CHECK(next);
    CHECK(web == 1);
    CHECK(shell == 1);
}

TEST_CASE("chat displays a useful sanitized web filter diagnostic", "[web.search]") {
    struct Parser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "web.search", {{"query", "news"}}}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    REQUIRE(registry.add(
        {"web", "search", "search", {{"type", "object"}}, {}, {{"type", "object"}}},
        [](const auto &, const auto *) {
            return octopus::tool::Outcome::failure(
                octopus::tool::DomainError::make("unsupported_filter", "Unsupported filter",
                                                 "time_range"),
                std::nullopt, "time_range");
        },
        {},
        [](const auto &) { return octopus::tool::ActivityDescriptor{"Searching web", "news"}; }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    octopus::ChatPresentation presentation;
    presentation.capabilities = {true, true, true, true, true, false, 80};
    std::istringstream input("news\n");
    std::ostringstream output, errors;
    REQUIRE(octopus::runCliChat({}, llm, input, output, errors, presentation, &chat).exit_code ==
            0);
    CHECK(visibleTranscript(output.str()).find("Unsupported filter) time_range") !=
          std::string::npos);
}

TEST_CASE("CLI presents tool-owned messages without parsing private diagnostics", "[web.search]") {
    struct Parser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "web.search", {{"query", "news"}}}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    struct Case {
        std::string code, detail, expected;
    };

    for (const auto &test : std::vector<Case>{
             {"rate_limited", "HTTP 429; cooldown_seconds=120; secret=hidden",
              "Search is temporarily paused"},
             {"provider_rejected", "HTTP 403; secret=hidden",
              "Remote service declined this request"},
             {"unsupported_filter", "time_range", "Time filter unsupported"},
             {"unsupported_filter", "category,language,country", "Selected filters unsupported"},
             {"budget_exhausted", "", "Search attempt budget exhausted"}}) {
        Compiler compiler;
        Backend backend;
        octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
        octopus::llm::Runtime llm(model, backend);
        octopus::tool::Registry registry;
        REQUIRE(registry.add(
            {"web", "search", "search", {{"type", "object"}}, {}, {{"type", "object"}}},
            [&](const auto &, const auto *) {
                return octopus::tool::Outcome::failure(
                    octopus::tool::DomainError::make(test.code, test.expected, test.detail));
            },
            {},
            [](const auto &) {
                return octopus::tool::ActivityDescriptor{"Searching web", "news"};
            }));
        octopus::tool::AllowAllSecurityPolicy policy;
        octopus::tool::Executor executor(registry, policy);
        octopus::chat::Runtime chat(llm, registry, executor, {});
        octopus::ChatPresentation presentation;
        presentation.capabilities = {true, true, true, true, true, false, 160};
        std::istringstream input("news\n");
        std::ostringstream output, errors;
        REQUIRE(
            octopus::runCliChat({}, llm, input, output, errors, presentation, &chat).exit_code ==
            0);
        const auto screen = visibleTranscript(output.str());
        INFO(test.code);
        CHECK(screen.find(test.expected) != std::string::npos);
        CHECK(screen.find("secret=hidden") == std::string::npos);
    }
}

TEST_CASE("oversized web response terminates the turn without shell substitution", "[web.search]") {
    struct Parser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"", "web.search", {{"query", "x"}}},
                      {"", "os.exec", {{"command", "curl example.org"}}}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    Compiler compiler;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int shell = 0;
    REQUIRE(
        registry.add({"web", "search", "search", {{"type", "object"}}, {}, {{"type", "object"}}},
                     [](const auto &, const auto *) {
                         return octopus::tool::Outcome::failure(octopus::tool::DomainError::make(
                             "response_too_large", "Response too large.", std::nullopt,
                             octopus::tool::FailureCategory::Unavailable));
                     }));
    REQUIRE(registry.add({"os", "exec", "exec", {{"type", "object"}}, {}, {{"type", "object"}}},
                         [&](const auto &, const auto *) {
                             ++shell;
                             return octopus::tool::Outcome::success(nlohmann::json::object());
                         }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    REQUIRE(chat.turn("question", nullptr));
    CHECK(shell == 0);
    CHECK(compiler.requests.size() == 1);
}

TEST_CASE("exhausted web budget requests one tool-free conclusion and contains insistence",
          "[web.search]") {
    struct SearchParser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "first" || raw.text == "second" || raw.text == "insist")
                return octopus::llm::ParseResult::success(
                    {"",
                     {{"", "web.search", {{"query", raw.text}}},
                      {"", "os.exec", {{"command", "curl example.org"}}}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    struct Sequence : octopus::llm::InferenceBackend {
        int calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            const char *text = calls == 0 ? "first" : calls == 1 ? "second" : "insist";
            ++calls;
            return octopus::llm::InferenceResult::success(
                {text, octopus::llm::FinishReason::Stop, 1});
        }
    } backend;

    Compiler compiler;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int web = 0, shell = 0;
    REQUIRE(registry.add(
        {"web", "search", "search", {{"type", "object"}}, {}, {{"type", "object"}}},
        [&](const auto &, const auto *) {
            ++web;
            auto outcome = octopus::tool::Outcome::success(nlohmann::json{
                {"results",
                 {{{"title", "Source"},
                   {"url", "https://example.org/source"},
                   {"snippets", {web <= 2 ? "Verified passage" : "Next turn passage"}}},
                  {{"title", "Second"}, {"url", "https://example.org/second"}},
                  {{"title", "Third"}, {"url", "https://example.org/third"}}}}});
            outcome.evidence = {{web <= 2 ? "Verified passage" : "Next turn passage",
                                 "https://example.org/source", "Source"},
                                {"", "https://example.org/second", "Second"},
                                {"", "https://example.org/third", "Third"}};
            return outcome;
        }));
    REQUIRE(registry.add({"os", "exec", "exec", {{"type", "object"}}, {}, {{"type", "object"}}},
                         [&](const auto &, const auto *) {
                             ++shell;
                             return octopus::tool::Outcome::success(nlohmann::json::object());
                         }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});
    const auto result = chat.turn("question", nullptr);
    REQUIRE(result);
    CHECK(result.status == octopus::chat::TurnStatus::Completed);
    CHECK(web == 2);
    CHECK(backend.calls == 3);
    REQUIRE(compiler.requests.size() == 3);
    CHECK(compiler.requests.back().tools.empty());
    CHECK(result.value().response.text.find("Verified passage") != std::string::npos);
    CHECK(result.value().response.text.find("https://example.org/source") != std::string::npos);
    CHECK(result.value().response.text.find("budget") != std::string::npos);
    CHECK(result.value().response.text.find("https://example.org/second") != std::string::npos);
    CHECK(result.value().response.text.find("https://example.org/third") == std::string::npos);
    CHECK(shell == 1);
    CHECK(compiler.requests.back().messages.front().role == octopus::llm::Role::Developer);
    CHECK(compiler.requests.back().messages.front().content.find("Do not call tools") !=
          std::string::npos);
    for (const auto &message : chat.history().messages)
        CHECK(message.content.find("The local tool budget for this turn") == std::string::npos);
    const auto &history = chat.history().messages;
    REQUIRE(history.size() == 8);
    CHECK(history[1].tool_calls[0].id == history[2].tool_call_id);
    CHECK(history[1].tool_calls[1].id == history[3].tool_call_id);
    CHECK(history[4].tool_calls[0].id == history[5].tool_call_id);
    CHECK(history[4].tool_calls[1].id == history[6].tool_call_id);
    backend.calls = 0;
    const auto next = chat.turn("next", nullptr);
    REQUIRE(next);
    CHECK(next.value().response.text.find("Next turn passage") != std::string::npos);
    CHECK(next.value().response.text.find("Verified passage") == std::string::npos);
    CHECK(web == 4);
    CHECK(shell == 2);
    CHECK(compiler.requests[3].messages.front().content.find("remaining=2") != std::string::npos);
}

TEST_CASE("exhausted general rounds conclude once without executing further tools",
          "[tool.budget]") {
    struct RepeatBackend : octopus::llm::InferenceBackend {
        int calls = 0;

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            ++calls;
            return octopus::llm::InferenceResult::success(
                {"call", octopus::llm::FinishReason::Stop, 1});
        }
    } backend;

    Compiler compiler;
    Parser parser;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int executed = 0;
    REQUIRE(registry.add({"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
                         [&](const auto &, const auto *) {
                             ++executed;
                             return octopus::tool::Outcome::success("Useful observed result");
                         }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {}, 2);
    auto result = chat.turn("question", nullptr);
    REQUIRE(result);
    CHECK(result.status == octopus::chat::TurnStatus::Completed);
    CHECK(executed == 2);
    CHECK(backend.calls == 3);
    REQUIRE(compiler.requests.size() == 3);
    CHECK(compiler.requests.back().tools.empty());
    CHECK(result.value().response.text.find("Useful observed result") != std::string::npos);
    CHECK(result.value().response.text.find("limit") != std::string::npos);
}

TEST_CASE("tool-free finalization preserves cancellation and rejects whitespace", "[tool.budget]") {
    struct Token : octopus::core::CancellationToken {
        bool requested = false;

        bool isCancellationRequested() const noexcept override { return requested; }
    } token;

    struct Program : octopus::llm::InferenceBackend {
        Token &token;
        bool cancel;
        int calls = 0;

        Program(Token &token, bool cancel) : token(token), cancel(cancel) {}

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            if (calls++ == 0)
                return octopus::llm::InferenceResult::success(
                    {"call", octopus::llm::FinishReason::Stop, 0});
            if (cancel)
                token.requested = true;
            return octopus::llm::InferenceResult::success(
                {cancel ? "invalid" : " \n\t", octopus::llm::FinishReason::Stop, 0});
        }
    };

    struct ResponseParser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "invalid")
                return octopus::llm::ParseResult::failure("invalid protocol");
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "misc.hello", nlohmann::json::object()}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    for (bool cancel : {true, false}) {
        token.requested = false;
        Program backend(token, cancel);
        Compiler compiler;
        octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
        octopus::llm::Runtime llm(model, backend);
        octopus::tool::Registry registry;
        REQUIRE(
            registry.add({"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
                         [](const auto &, const auto *) {
                             return octopus::tool::Outcome::success("evidence");
                         }));
        octopus::tool::AllowAllSecurityPolicy policy;
        octopus::tool::Executor executor(registry, policy);
        octopus::chat::Runtime chat(llm, registry, executor, {}, 1);
        const auto result = chat.turn("question", &token);
        if (cancel) {
            CHECK(result.status == octopus::chat::TurnStatus::Cancelled);
            REQUIRE(result);
            CHECK(result.value().finish_reason == octopus::llm::FinishReason::Cancelled);
        } else {
            CHECK(result.status == octopus::chat::TurnStatus::Completed);
            REQUIRE(result);
            CHECK(result.value().response.text.find("evidence") != std::string::npos);
        }
    }
}

TEST_CASE("budget fallback keeps a bounded diagnostic for failed tools", "[tool.budget]") {
    struct Repeat : octopus::llm::InferenceBackend {
        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            return octopus::llm::InferenceResult::success(
                {"call", octopus::llm::FinishReason::Stop, 0});
        }
    } backend;

    Compiler compiler;
    Parser parser;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    REQUIRE(registry.add({"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "object"}}},
                         [](const auto &, const auto *) {
                             return octopus::tool::Outcome::failure(
                                 octopus::tool::DomainError::make(
                                     "command_failed", "Command failed", "private details"));
                         }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {}, 1);
    const auto result = chat.turn("question", nullptr);
    REQUIRE(result);
    CHECK(result.value().response.text.find("command_failed") != std::string::npos);
    CHECK(result.value().response.text.find("Command failed") != std::string::npos);
    CHECK(result.value().response.text.find("private details") == std::string::npos);
}

TEST_CASE("finalization handles protocol and finish reasons without hiding backend failures",
          "[tool.budget]") {
    struct ResponseParser : octopus::llm::AssistantResponseParser {
        octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &raw) const override {
            if (raw.text == "invalid")
                return octopus::llm::ParseResult::failure("invalid protocol");
            if (raw.text == "call")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "misc.hello", nlohmann::json::object()}}});
            return octopus::llm::ParseResult::success({raw.text});
        }
    } parser;

    struct Backend : octopus::llm::InferenceBackend {
        int calls = 0;
        std::string mode;

        explicit Backend(std::string value) : mode(std::move(value)) {}

        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            if (calls++ == 0)
                return octopus::llm::InferenceResult::success(
                    {"call", octopus::llm::FinishReason::Stop, 0});
            if (mode == "backend")
                return octopus::llm::InferenceResult::failure("offline backend");
            if (mode == "invalid")
                return octopus::llm::InferenceResult::success(
                    {"invalid", octopus::llm::FinishReason::Stop, 0});
            if (mode == "cancel")
                return octopus::llm::InferenceResult::success(
                    {"partial", octopus::llm::FinishReason::Cancelled, 0});
            if (mode == "max")
                return octopus::llm::InferenceResult::success(
                    {"truncated text", octopus::llm::FinishReason::MaxTokens, 0});
            if (mode == "loop")
                return octopus::llm::InferenceResult::success(
                    {"loop text", octopus::llm::FinishReason::LoopDetected, 0});
            return octopus::llm::InferenceResult::success(
                {"useful final answer", octopus::llm::FinishReason::Stop, 0});
        }
    };

    for (const auto &mode : {"backend", "invalid", "cancel", "max", "loop", "answer"}) {
        Backend backend(mode);
        Compiler compiler;
        octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
        octopus::llm::Runtime llm(model, backend);
        octopus::tool::Registry registry;
        REQUIRE(
            registry.add({"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
                         [](const auto &, const auto *) {
                             return octopus::tool::Outcome::success("observed");
                         }));
        octopus::tool::AllowAllSecurityPolicy policy;
        octopus::tool::Executor executor(registry, policy);
        octopus::chat::Runtime chat(llm, registry, executor, {}, 1);
        const auto result = chat.turn("question", nullptr);
        INFO(mode);
        REQUIRE(compiler.requests.size() == 2);
        CHECK(compiler.requests[1].tools.empty());
        if (std::string(mode) == "backend") {
            CHECK(result.status == octopus::chat::TurnStatus::InfrastructureFailure);
            CHECK(result.error() == "offline backend");
        } else if (std::string(mode) == "cancel") {
            CHECK(result.status == octopus::chat::TurnStatus::Cancelled);
        } else {
            REQUIRE(result);
            CHECK(result.status == octopus::chat::TurnStatus::Completed);
            if (std::string(mode) == "answer")
                CHECK(result.value().response.text == "useful final answer");
            else
                CHECK(result.value().response.text.find("observed") != std::string::npos);
        }
    }
}

TEST_CASE("budget fallback bounds and safely renders untrusted tool output", "[tool.budget]") {
    struct Repeat : octopus::llm::InferenceBackend {
        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            return octopus::llm::InferenceResult::success(
                {"call", octopus::llm::FinishReason::Stop, 0});
        }
    } backend;

    Compiler compiler;
    Parser parser;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    std::string long_output = std::string(398, 'a') + "é" + std::string(200000, 'x');
    long_output[10] = '\x1b';
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
        [&](const auto &, const auto *) { return octopus::tool::Outcome::success(long_output); }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {}, 1);
    const auto result = chat.turn("question", nullptr);
    REQUIRE(result);
    const auto &text = result.value().response.text;
    CHECK(text.size() < 1000);
    CHECK(text.find('\x1b') == std::string::npos);
    CHECK(text.find("…") != std::string::npos);
    CHECK_NOTHROW(nlohmann::json(text).dump());
}

TEST_CASE("chat uses failure category and policy scope rather than domain code strings",
          "[web.search]") {
    using namespace octopus;

    struct Case {
        std::string category, code;
        tool::FailureCategory failure;
        bool stops;
    };

    for (const auto &test :
         std::vector<Case>{{"web", "rate_limited", tool::FailureCategory::Unspecified, false},
                           {"web", "new_failure", tool::FailureCategory::Unavailable, true},
                           {"other", "rate_limited", tool::FailureCategory::Unavailable, false}}) {
        struct Calls : llm::AssistantResponseParser {
            std::string identity;

            explicit Calls(std::string value) : identity(std::move(value)) {}

            llm::ParseResult parse(const llm::RawCompletion &raw) const override {
                if (raw.text == "call")
                    return llm::ParseResult::success({"",
                                                      {{"", identity, nlohmann::json::object()},
                                                       {"", "os.exec", {{"command", "uptime"}}}}});
                return llm::ParseResult::success({raw.text});
            }
        } parser(test.category + ".search");

        Compiler compiler;
        Backend backend;
        llm::ModelIntegration model({true, false, false}, compiler, parser);
        llm::Runtime llm(model, backend);
        tool::Registry registry;
        REQUIRE(registry.add(
            {test.category, "search", "search", {{"type", "object"}}, {}, {{"type", "object"}}},
            [&](const auto &, const auto *) {
                return tool::Outcome::failure(tool::DomainError::make(
                    test.code, "Public failure.", "private details", test.failure));
            }));
        int shell = 0;
        REQUIRE(registry.add({"os", "exec", "exec", {{"type", "object"}}, {}, {{"type", "object"}}},
                             [&](const auto &, const auto *) {
                                 ++shell;
                                 return tool::Outcome::success(nlohmann::json::object());
                             }));
        tool::AllowAllSecurityPolicy security;
        tool::Executor executor(registry, security);
        chat::Runtime runtime(llm, registry, executor, {});
        const auto result = runtime.turn("question", nullptr);
        REQUIRE(result);
        CHECK(shell == (test.stops ? 0 : 1));
        CHECK(result.value().response.text ==
              (test.stops ? "Public failure. Current information could not be verified." : "done"));
        CHECK(result.value().response.text.find("private details") == std::string::npos);
    }
}

TEST_CASE("finalization consumes typed evidence without knowing tool output fields",
          "[tool.budget]") {
    struct Repeat : Backend {
        octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                               const octopus::llm::GenerationOptions &,
                                               const octopus::llm::CancellationToken *,
                                               octopus::llm::CompletionSink *) override {
            return octopus::llm::InferenceResult::success(
                {"call", octopus::llm::FinishReason::Stop, 0});
        }
    } backend;

    Compiler compiler;
    Parser parser;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    REQUIRE(registry.add(
        {"misc", "hello", "opaque", {{"type", "object"}}, {}, {{"type", "object"}}},
        [](const auto &, const auto *) {
            auto result = octopus::tool::Outcome::success(nlohmann::json{{"opaque_field", 42}});
            result.evidence = {{"Owned excerpt", "https://example.org/fact", "Source"},
                               {"unsafe", "javascript:alert(1)", "unsafe"}};
            return result;
        }));
    octopus::tool::AllowAllSecurityPolicy security;
    octopus::tool::Executor executor(registry, security);
    octopus::chat::Runtime runtime(llm, registry, executor, {}, 1);
    const auto result = runtime.turn("question", nullptr);
    REQUIRE(result);
    CHECK(result.value().response.text.find("Owned excerpt") != std::string::npos);
    CHECK(result.value().response.text.find("https://example.org/fact") != std::string::npos);
    CHECK(result.value().response.text.find("javascript:") == std::string::npos);
    CHECK(result.value().response.text.find("opaque_field") == std::string::npos);
}

TEST_CASE("chat composes tool-owned guidance only for the effective catalog", "[prompt]") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    const std::string guidance = "Use the greeting only when requested.";
    REQUIRE(registry.add(
        {"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}, guidance},
        [](const auto &, const auto *) { return octopus::tool::Outcome::success("hello"); }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    auto base = octopus::chat::makeConversationRequest({}, {}, std::nullopt);
    base.conversation.tools.push_back({"stale",
                                       "tool",
                                       "stale",
                                       {{"type", "object"}},
                                       {},
                                       {{"type", "string"}},
                                       "STALE_GUIDANCE"});
    octopus::chat::Runtime chat(llm, registry, executor, base, 1);
    REQUIRE(chat.turn("greet", nullptr));
    REQUIRE(chat.turn("follow up", nullptr));
    REQUIRE(compiler.requests.size() == 3);
    const auto &follow_up_request = compiler.requests.back();
    REQUIRE(follow_up_request.messages.size() >= 2);
    CHECK(follow_up_request.messages[1].role == octopus::llm::Role::Developer);
    CHECK(follow_up_request.messages[1].content.find(
              "recall it from the conversation without calling tools.") != std::string::npos);

    for (std::size_t i = 0; i < compiler.requests.size(); ++i) {
        const auto &request = compiler.requests[i];
        std::size_t guidance_count = 0;
        bool reached_history = false;
        for (const auto &message : request.messages) {
            CHECK(message.content.find("STALE_GUIDANCE") == std::string::npos);
            if (message.role != octopus::llm::Role::System &&
                message.role != octopus::llm::Role::Developer)
                reached_history = true;
            if (message.content.find(guidance) != std::string::npos) {
                CHECK(message.role == octopus::llm::Role::Developer);
                CHECK_FALSE(reached_history);
                ++guidance_count;
            }
        }
        CHECK(guidance_count == (i == 1 ? 0 : 1));
        REQUIRE(request.tools.size() == (i == 1 ? 0 : 1));
        if (i != 1)
            CHECK(request.tools.front().identity() == "misc.hello");
    }
    const auto &continuation = compiler.requests[1].messages;
    REQUIRE(continuation.size() >= 3);
    const auto &proposal = continuation[continuation.size() - 2];
    CHECK(proposal.role == octopus::llm::Role::Assistant);
    REQUIRE(proposal.tool_calls.size() == 1);
    CHECK(continuation.back().role == octopus::llm::Role::Tool);
    CHECK(continuation.back().tool_call_id == proposal.tool_calls.front().id);

    const auto &follow_up = compiler.requests[2].messages;
    REQUIRE(follow_up.size() >= 2);
    CHECK(follow_up[follow_up.size() - 2].role == octopus::llm::Role::Assistant);
    CHECK(follow_up[follow_up.size() - 2].content == "done");
    CHECK(follow_up.back().role == octopus::llm::Role::User);
    CHECK(follow_up.back().content == "follow up");

    for (const auto &message : chat.history().messages)
        CHECK(message.content.find(guidance) == std::string::npos);
}

TEST_CASE("base instructions keep general style without tool-specific guidance") {
    const auto guidance = octopus::chat::builtinDeveloperInstruction();
    CHECK(guidance.find("web.search") == std::string::npos);
    CHECK(guidance.find("os.exec") == std::string::npos);
    CHECK(guidance.find("prioritizing ease and clarity") != std::string::npos);
    octopus::llm::Conversation conversation;
    octopus::chat::appendBuiltinInstructions(conversation, std::nullopt);
    for (const auto &message : conversation.messages) {
        CHECK(message.content.find("web.search") == std::string::npos);
        CHECK(message.content.find("os.exec") == std::string::npos);
    }
}

TEST_CASE("bounded history reserves space before dispatch and preserves accepted tool work") {
    Compiler compiler;
    Parser parser;
    Backend backend;
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime llm(model, backend);
    octopus::tool::Registry registry;
    int executions = 0;
    REQUIRE(registry.add({"misc", "hello", "hello", {{"type", "object"}}, {}, {{"type", "string"}}},
                         [&](const auto &, const auto *) {
                             ++executions;
                             return octopus::tool::Outcome::success("performed");
                         }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(llm, registry, executor, {});

    auto rejected = chat.turn("first", nullptr, nullptr, nullptr, {}, {}, 32768);
    CHECK(rejected.status == octopus::chat::TurnStatus::InterruptedBudget);
    CHECK(chat.history().messages.empty());
    CHECK(executions == 0);

    backend.calls = 0;
    REQUIRE(chat.turn("second", nullptr, nullptr, nullptr, {}, {}, 256 * 1024));
    REQUIRE(chat.history().messages.size() == 4);
    chat.withdrawLastAnswer();
    REQUIRE(chat.history().messages.size() == 3);
    CHECK(chat.history().messages.back().role == octopus::llm::Role::Tool);
    CHECK(chat.history().messages.back().content.find("performed") != std::string::npos);
    CHECK(executions == 1);
}
