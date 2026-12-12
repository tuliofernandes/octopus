#include "octopus/cli/chat.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

class RecordingCompiler final : public octopus::llm::PromptCompiler {
  public:
    octopus::llm::CompileResult
    compile(const octopus::llm::Conversation &conversation) const override {
        conversations.push_back(conversation);
        return octopus::llm::CompileResult::success({"compiled", {}});
    }

    mutable std::vector<octopus::llm::Conversation> conversations;
};

class PassThroughParser final : public octopus::llm::AssistantResponseParser {
  public:
    octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &completion) const override {
        return octopus::llm::ParseResult::success({completion.text});
    }
};

class RecordingBackend final : public octopus::llm::InferenceBackend {
  public:
    explicit RecordingBackend(std::vector<octopus::llm::InferenceResult> results)
        : results_(std::move(results)) {}

    octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                           const octopus::llm::GenerationOptions &,
                                           const octopus::llm::CancellationToken *,
                                           octopus::llm::CompletionSink *sink) override {
        if (next_result_ >= results_.size()) {
            return octopus::llm::InferenceResult::failure("unexpected backend call");
        }

        const auto result = results_[next_result_];
        ++next_result_;
        if (sink != nullptr && result.hasValue() &&
            result.value().finish_reason != octopus::llm::FinishReason::Cancelled &&
            !result.value().text.empty()) {
            sink->onText({result.value().text});
        }
        return result;
    }

  private:
    std::vector<octopus::llm::InferenceResult> results_;
    std::size_t next_result_ = 0;
};

class StreamingBackend final : public octopus::llm::InferenceBackend {
  public:
    StreamingBackend(std::vector<std::vector<std::string>> chunks,
                     std::vector<octopus::llm::InferenceResult> results)
        : chunks_(std::move(chunks)), results_(std::move(results)) {}

    octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                           const octopus::llm::GenerationOptions &,
                                           const octopus::llm::CancellationToken *,
                                           octopus::llm::CompletionSink *sink) override {
        if (sink == nullptr) {
            ++blocking_calls;
            return octopus::llm::InferenceResult::failure("streaming sink is required");
        }
        if (next_result_ >= results_.size()) {
            return octopus::llm::InferenceResult::failure("unexpected backend call");
        }

        for (const auto &chunk : chunks_[next_result_]) {
            sink->onText({chunk});
        }

        const auto result = results_[next_result_];
        ++next_result_;
        return result;
    }

    int blocking_calls = 0;

  private:
    std::vector<std::vector<std::string>> chunks_;
    std::vector<octopus::llm::InferenceResult> results_;
    std::size_t next_result_ = 0;
};

class CancellingStreamingBackend final : public octopus::llm::InferenceBackend {
  public:
    octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &,
                                           const octopus::llm::GenerationOptions &,
                                           const octopus::llm::CancellationToken *cancellation,
                                           octopus::llm::CompletionSink *sink) override {
        ++calls;
        if (sink != nullptr) {
            sink->onText({"Partial"});
        }
        std::raise(SIGINT);
        cancellation_observed = cancellation != nullptr && cancellation->isCancellationRequested();
        return octopus::llm::InferenceResult::success(
            {"Partial", octopus::llm::FinishReason::Cancelled, 0});
    }

    int calls = 0;
    bool cancellation_observed = false;
};

template <typename Backend> class RuntimeHarness final {
  public:
    template <typename... Args>
    explicit RuntimeHarness(Args &&...args)
        : integration_({}, compiler, parser), backend(std::forward<Args>(args)...),
          runtime(integration_, backend) {}

    RecordingCompiler compiler;
    PassThroughParser parser;

  private:
    octopus::llm::ModelIntegration integration_;

  public:
    Backend backend;
    octopus::llm::Runtime runtime;
};

octopus::llm::InferenceResult successfulCompletion(std::string text) {
    return octopus::llm::InferenceResult::success(
        {std::move(text), octopus::llm::FinishReason::EndOfGeneration, 0});
}

} /* namespace */

TEST_CASE("CLI chat sends one user line and exits cleanly on EOF", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(
        std::vector<octopus::llm::InferenceResult>{successfulCompletion("Hello from Octopus.")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    REQUIRE(harness.compiler.conversations.size() == 1);
    REQUIRE(harness.compiler.conversations[0].messages.size() == 3);
    CHECK(harness.compiler.conversations[0].messages[0].role == octopus::llm::Role::System);
    CHECK(harness.compiler.conversations[0].messages[1].role == octopus::llm::Role::Developer);
    CHECK(harness.compiler.conversations[0].messages[2].role == octopus::llm::Role::User);
    CHECK(harness.compiler.conversations[0].messages[2].content == "Hello");
    CHECK(out.str() == "Hello from Octopus.\n\n");
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat preserves assistant replies in later turn history", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(std::vector<octopus::llm::InferenceResult>{
        successfulCompletion("You said hello."), successfulCompletion("You said: Hello")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\nWhat did I say?\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    REQUIRE(harness.compiler.conversations.size() == 2);
    const auto &messages = harness.compiler.conversations[1].messages;
    REQUIRE(messages.size() == 5);
    CHECK(messages[2].role == octopus::llm::Role::User);
    CHECK(messages[2].content == "Hello");
    CHECK(messages[3].role == octopus::llm::Role::Assistant);
    CHECK(messages[3].content == "You said hello.");
    CHECK(messages[4].role == octopus::llm::Role::User);
    CHECK(messages[4].content == "What did I say?");
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat renders streaming chunks without duplicating final text", "[chat]") {
    RuntimeHarness<StreamingBackend> harness(
        std::vector<std::vector<std::string>>{{"<raw>", " hidden"}},
        std::vector<octopus::llm::InferenceResult>{successfulCompletion("Hello from Octopus.")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    CHECK(harness.backend.blocking_calls == 0);
    CHECK(out.str() == "Hello from Octopus.\n\n");
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat clears its spinner before one highlighted Markdown response", "[chat]") {
    RuntimeHarness<StreamingBackend> harness(
        std::vector<std::vector<std::string>>{{"raw protocol text"}},
        std::vector<octopus::llm::InferenceResult>{successfulCompletion("# Final answer")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\n");
    std::ostringstream out;
    std::ostringstream err;
    octopus::ChatPresentation presentation;
    presentation.capabilities = {true, true, true, true, true, true, std::size_t{80}};
    presentation.capabilities.response_background = {16, 24, 32};
    presentation.capabilities.truecolor = true;
    presentation.width_query = [] { return std::optional<std::size_t>{80}; };

    const auto result =
        octopus::runCliChat(options, harness.runtime, in, out, err, std::move(presentation));

    CHECK(result.exit_code == 0);
    CHECK(out.str() == "❯ \n\r\x1b[2K\xE2\xA0\x8B\x1b[0m"
                       "\r\x1b[2K\x1b[0m"
                       "\x1b[48;2;16;24;32m\x1b[K\x1b[0m\n"
                       "\x1b[48;2;16;24;32m"
                       "\x1b[1;36;48;2;16;24;32mFinal answer\x1b[0m"
                       "\x1b[48;2;16;24;32m\x1b[K\x1b[0m\n"
                       "\x1b[48;2;16;24;32m\x1b[K\x1b[0m\n\n❯ ");
    CHECK(out.str().find("raw protocol text") == std::string::npos);
    CHECK(out.str().find("Thought for") == std::string::npos);
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat ignores blank lines without calling the backend", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(
        std::vector<octopus::llm::InferenceResult>{successfulCompletion("Only once.")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("\nHello\n\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    CHECK(harness.compiler.conversations.size() == 1);
    CHECK(out.str() == "Only once.\n\n");
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat joins continued lines into one user message", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(
        std::vector<octopus::llm::InferenceResult>{successfulCompletion("Joined.")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("First line\\\nsecond line\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    REQUIRE(harness.compiler.conversations.size() == 1);
    REQUIRE(harness.compiler.conversations[0].messages.size() == 3);
    CHECK(harness.compiler.conversations[0].messages[2].content == "First line\nsecond line");
    CHECK(out.str() == "Joined.\n\n");
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat records final streaming result as assistant history", "[chat]") {
    RuntimeHarness<StreamingBackend> harness(
        std::vector<std::vector<std::string>>{{"First", " answer."}, {"Second", " answer."}},
        std::vector<octopus::llm::InferenceResult>{successfulCompletion("First answer."),
                                                   successfulCompletion("Second answer.")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\nAgain\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    REQUIRE(harness.compiler.conversations.size() == 2);
    REQUIRE(harness.compiler.conversations[1].messages.size() == 5);
    CHECK(harness.compiler.conversations[1].messages[3].role == octopus::llm::Role::Assistant);
    CHECK(harness.compiler.conversations[1].messages[3].content == "First answer.");
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat reports backend errors and stops without assistant history", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(std::vector<octopus::llm::InferenceResult>{
        octopus::llm::InferenceResult::failure("model failed")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 1);
    REQUIRE(harness.compiler.conversations.size() == 1);
    REQUIRE(harness.compiler.conversations[0].messages.size() == 3);
    CHECK(harness.compiler.conversations[0].messages.back().role == octopus::llm::Role::User);
    CHECK(out.str().empty());
    CHECK(err.str().find("model failed") != std::string::npos);
}

TEST_CASE("CLI chat clears interactive activity before backend diagnostics", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(std::vector<octopus::llm::InferenceResult>{
        octopus::llm::InferenceResult::failure("model failed")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\n");
    std::ostringstream out;
    std::ostringstream err;
    octopus::ChatPresentation presentation;
    presentation.capabilities = {true, true, true, true, false, true, std::size_t{80}};

    const auto result =
        octopus::runCliChat(options, harness.runtime, in, out, err, std::move(presentation));

    CHECK(result.exit_code == 1);
    CHECK(out.str() == "❯ \n\r\x1b[2K\xE2\xA0\x8B\x1b[0m\r\x1b[2K\x1b[0m");
    CHECK(out.str().find("Thought for") == std::string::npos);
    CHECK(err.str() == "model failed\n");
}

TEST_CASE("CLI chat ends a partial streamed line before reporting an error", "[chat]") {
    RuntimeHarness<StreamingBackend> harness(
        std::vector<std::vector<std::string>>{{"Partial answer"}},
        std::vector<octopus::llm::InferenceResult>{
            octopus::llm::InferenceResult::failure("decode failed")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 1);
    CHECK(out.str().empty());
    CHECK(err.str().find("decode failed") != std::string::npos);
}

TEST_CASE("CLI chat treats loop-detected output as assistant history", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(std::vector<octopus::llm::InferenceResult>{
        octopus::llm::InferenceResult::success(
            {"Useful prefix.", octopus::llm::FinishReason::LoopDetected, 0}),
        successfulCompletion("The prefix was useful.")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\nWhat was useful?\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    REQUIRE(harness.compiler.conversations.size() == 2);
    REQUIRE(harness.compiler.conversations[1].messages.size() == 5);
    CHECK(harness.compiler.conversations[1].messages[3].role == octopus::llm::Role::Assistant);
    CHECK(harness.compiler.conversations[1].messages[3].content == "Useful prefix.");
    CHECK(out.str().find("Useful prefix.\n\n") != std::string::npos);
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat exits cleanly on EOF before a message", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(
        std::vector<octopus::llm::InferenceResult>{successfulCompletion("unused")});
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    CHECK(harness.compiler.conversations.empty());
    CHECK(out.str().empty());
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat handles cancelled generation without assistant history", "[chat]") {
    RuntimeHarness<CancellingStreamingBackend> harness;
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Interactive;
    std::istringstream in("Hello\nAgain\n");
    std::ostringstream out;
    std::ostringstream err;

    const auto result = octopus::runCliChat(options, harness.runtime, in, out, err);

    CHECK(result.exit_code == 0);
    CHECK(harness.backend.cancellation_observed);
    REQUIRE(harness.compiler.conversations.size() == 2);
    REQUIRE(harness.compiler.conversations[1].messages.size() == 3);
    CHECK(harness.compiler.conversations[1].messages[2].role == octopus::llm::Role::User);
    CHECK(harness.compiler.conversations[1].messages[2].content == "Again");
    CHECK(out.str().empty());
    CHECK(err.str().empty());
}

TEST_CASE("CLI chat presents the public summary of a successful web fallback", "[chat]") {
    class Parser final : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult
        parse(const octopus::llm::RawCompletion &completion) const override {
            if (completion.text == "search")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "web.search", {{"query", "reference"}}}}});
            return octopus::llm::ParseResult::success({completion.text});
        }
    } parser;

    bool fallback = false;
    SECTION("primary provider succeeds") {}
    SECTION("fallback provider succeeds") { fallback = true; }
    const std::string summary = "fallback used; primary: provider_unavailable";
    RecordingCompiler compiler;
    RecordingBackend backend(
        {successfulCompletion("search"), successfulCompletion("Here is a reference.")});
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime runtime(model, backend);
    octopus::tool::Registry registry;
    REQUIRE(registry.add(
        {"web", "search", "Search", {{"type", "object"}}, {}, {{"type", "object"}}},
        [&](const auto &, const auto *) {
            return octopus::tool::Outcome::success({{"private_diagnostic", "internal details"}},
                                                   fallback ? std::optional<std::string>{summary}
                                                            : std::nullopt);
        },
        {},
        [](const auto &) {
            return octopus::tool::ActivityDescriptor{"Searching web", "reference"};
        }));
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(runtime, registry, executor, {});
    octopus::ChatPresentation presentation;
    presentation.capabilities = {true, true, true, false, false, false, 160};
    std::istringstream in("Find a reference\n");
    std::ostringstream out, err;

    const auto result = octopus::runCliChat({}, runtime, in, out, err, presentation, &chat);

    CHECK(result.exit_code == 0);
    CHECK(out.str().find("Searching web reference") != std::string::npos);
    CHECK((out.str().find(summary) != std::string::npos) == fallback);
    CHECK(out.str().find("internal details") == std::string::npos);
    CHECK(err.str().empty());
}

TEST_CASE("redirected chat denies tool approval without consuming the next user line", "[chat]") {
    class Parser final : public octopus::llm::AssistantResponseParser {
      public:
        octopus::llm::ParseResult
        parse(const octopus::llm::RawCompletion &completion) const override {
            if (completion.text == "call")
                return octopus::llm::ParseResult::success(
                    {"", {{"", "test.command", {{"command", "id"}}}}});
            return octopus::llm::ParseResult::success({completion.text});
        }
    } parser;

    RecordingCompiler compiler;
    RecordingBackend backend(
        {successfulCompletion("call"), successfulCompletion("second response")});
    octopus::llm::ModelIntegration model({true, false, false}, compiler, parser);
    octopus::llm::Runtime runtime(model, backend);
    octopus::tool::Registry registry;
    int executions = 0;
    REQUIRE(registry.add({"test",
                          "command",
                          "command",
                          {{"type", "object"}},
                          {"process.exec"},
                          {{"type", "string"}}},
                         [&](const auto &, const auto *) {
                             ++executions;
                             return octopus::tool::Outcome::success("ran");
                         }));
    octopus::ApprovalBridge bridge;
    octopus::tool::CapabilitySecurityPolicy policy(bridge);
    octopus::tool::Executor executor(registry, policy);
    octopus::chat::Runtime chat(runtime, registry, executor, {});
    octopus::CliOptions options;
    std::istringstream in("run it\nyes\n");
    std::ostringstream out, err;
    const auto result = octopus::runCliChat(options, runtime, in, out, err, &chat, &bridge);
    CHECK(result.exit_code == 0);
    CHECK(executions == 0);
    REQUIRE(compiler.conversations.size() == 2);
    const auto &next_request = compiler.conversations[1];
    REQUIRE(next_request.messages.size() == 4);
    CHECK(next_request.messages[0].content == "run it");
    CHECK(next_request.messages[1].role == octopus::llm::Role::Assistant);
    CHECK(next_request.messages[2].role == octopus::llm::Role::Tool);
    CHECK(next_request.messages[2].tool_call_id == next_request.messages[1].tool_calls[0].id);
    CHECK(next_request.messages[3].content == "yes");
    REQUIRE(next_request.tools.size() == 1);
    CHECK(next_request.tools[0].identity() == "test.command");
    const auto &history = chat.history().messages;
    bool found_denial = false, found_next_user = false;
    for (const auto &message : history) {
        if (message.role == octopus::llm::Role::Tool) {
            const auto payload = nlohmann::json::parse(message.content);
            CHECK(payload.at("status") == "denied");
            CHECK(payload.at("error").at("code") == "permission_denied");
            found_denial = true;
        }
        if (message.role == octopus::llm::Role::User && message.content == "yes")
            found_next_user = true;
    }
    CHECK(found_denial);
    CHECK(found_next_user);
    CHECK(out.str() == "second response\n\n");
}

TEST_CASE("CLI first interactive input begins with the Unicode prompt without a top margin",
          "[chat]") {
    RuntimeHarness<RecordingBackend> harness(
        std::vector<octopus::llm::InferenceResult>{successfulCompletion("answer")});
    octopus::CliOptions options;
    std::istringstream in("first\n");
    std::ostringstream out, err;
    octopus::ChatPresentation presentation;
    presentation.capabilities.interactive_session = true;
    presentation.capabilities.utf8 = true;
    REQUIRE(octopus::runCliChat(options, harness.runtime, in, out, err, presentation).exit_code ==
            0);
    CHECK(out.str().rfind("❯ ", 0) == 0);
}

TEST_CASE("interactive turns retain one empty row around multiline replies", "[chat]") {
    RuntimeHarness<RecordingBackend> harness(std::vector<octopus::llm::InferenceResult>{
        successfulCompletion("first line\nsecond line"), successfulCompletion("next")});
    octopus::CliOptions options;
    std::istringstream in("first input\\\ncontinued\nnext input\n");
    std::ostringstream out, err;
    octopus::ChatPresentation presentation;
    presentation.capabilities.interactive_session = true;
    presentation.capabilities.utf8 = true;
    REQUIRE(octopus::runCliChat(options, harness.runtime, in, out, err, presentation).exit_code ==
            0);
    CHECK(out.str() == "❯ \n\nfirst line\nsecond line\n\n\n❯ \n\nnext\n\n\n❯ ");
    REQUIRE(harness.compiler.conversations.size() == 2);
    CHECK(harness.compiler.conversations[0].messages.back().content == "first input\ncontinued");
}

TEST_CASE("cancelled interactive generations separate the next input", "[chat]") {
    RuntimeHarness<CancellingStreamingBackend> harness;
    octopus::CliOptions options;
    std::istringstream in("first\nsecond\n");
    std::ostringstream out, err;
    octopus::ChatPresentation presentation;
    presentation.capabilities.interactive_session = true;
    presentation.capabilities.utf8 = true;
    REQUIRE(octopus::runCliChat(options, harness.runtime, in, out, err, presentation).exit_code ==
            0);
    CHECK(out.str() == "❯ \n\n❯ \n\n❯ ");
}

TEST_CASE("interactive PTY preserves separate block margins through multiline redraw",
          "[chat][pty]") {
    struct Fd {
        int value;

        ~Fd() {
            if (value >= 0)
                close(value);
        }

        void reset() {
            if (value >= 0)
                close(value);
            value = -1;
        }
    };

    struct Child {
        pid_t pid;
        bool reaped = false;

        ~Child() {
            if (!reaped) {
                kill(pid, SIGKILL);
                while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
                }
            }
        }
    };

    Fd master{posix_openpt(O_RDWR | O_NOCTTY)};
    REQUIRE(master.value >= 0);
    REQUIRE(grantpt(master.value) == 0);
    REQUIRE(unlockpt(master.value) == 0);
    const char *slave_name = ptsname(master.value);
    REQUIRE(slave_name != nullptr);
    Fd slave{open(slave_name, O_RDWR | O_NOCTTY)};
    REQUIRE(slave.value >= 0);
    winsize size{};
    size.ws_row = 24;
    size.ws_col = 80;
    REQUIRE(ioctl(slave.value, TIOCSWINSZ, &size) == 0);
    std::cout.flush();
    std::cerr.flush();
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        master.reset();
        if (dup2(slave.value, STDIN_FILENO) < 0 || dup2(slave.value, STDOUT_FILENO) < 0)
            _exit(2);
        slave.reset();
        setenv("TERM", "xterm-256color", 1);
        setenv("LANG", "C.UTF-8", 1);
        RuntimeHarness<RecordingBackend> harness(std::vector<octopus::llm::InferenceResult>{
            successfulCompletion("first\nsecond"), successfulCompletion("done")});
        octopus::ChatPresentation presentation;
        presentation.capabilities.interactive_session = true;
        presentation.capabilities.utf8 = true;
        const auto result = octopus::runCliChat(octopus::CliOptions{}, harness.runtime, std::cin,
                                                std::cout, std::cerr, presentation);
        std::cout.flush();
        _exit(result.exit_code);
    }
    Child child_guard{child};
    slave.reset();
    std::string output;
    const auto read_until = [&](std::string_view marker, std::size_t offset) {
        for (int i = 0; i < 100; ++i) {
            if (output.find(marker, offset) != std::string::npos)
                return true;
            pollfd fd{master.value, POLLIN, 0};
            if (poll(&fd, 1, 100) > 0 && (fd.revents & POLLIN)) {
                char bytes[1024];
                const auto count = read(master.value, bytes, sizeof(bytes));
                if (count > 0)
                    output.append(bytes, static_cast<std::size_t>(count));
            }
        }
        return false;
    };
    REQUIRE(read_until("❯ ", 0));
    REQUIRE(write(master.value, "\x03", 1) == 1);
    REQUIRE(read_until("Press again to exit", 0));
    REQUIRE(read_until("❯ ", output.find("Press again to exit")));
    const std::string paste = "\x1b[200~one\ncontinued\x1b[201~\n";
    REQUIRE(write(master.value, paste.data(), paste.size()) == static_cast<ssize_t>(paste.size()));
    REQUIRE(read_until("first\r\nsecond", 0));
    REQUIRE(read_until("❯ ", output.find("first\r\nsecond")));
    REQUIRE(write(master.value, "two\n", 4) == 4);
    REQUIRE(read_until("done", output.find("first\r\nsecond")));
    REQUIRE(read_until("❯ ", output.find("done")));
    const auto final_prompt = output.rfind("❯ ");
    REQUIRE(write(master.value, "\x03", 1) == 1);
    const bool hint_seen = read_until("Press again to exit", final_prompt);
    REQUIRE(hint_seen);
    REQUIRE(read_until("❯ ", output.find("Press again to exit", final_prompt)));
    REQUIRE(write(master.value, "\x03", 1) == 1);
    int status = 0;
    pid_t waited = 0;
    for (int i = 0; i < 100 && waited == 0; ++i) {
        waited = waitpid(child, &status, WNOHANG);
        if (waited == 0)
            usleep(10000);
    }
    child_guard.reaped = waited == child;
    REQUIRE(waited == child);
    INFO("PTY output: " << output);
    for (const auto *sequence : {"\x1b[?2004h", "\x1b[?2004l"}) {
        std::size_t at = 0;
        while ((at = output.find(sequence, at)) != std::string::npos)
            output.erase(at, std::char_traits<char>::length(sequence));
    }
    CHECK(output.rfind("❯ ", 0) == 0);
    CHECK(output.find("^C\r\nPress again to exit\r\n❯ ") != std::string::npos);
    const auto hint = output.find("Press again to exit");
    REQUIRE(hint != std::string::npos);
    const auto next_hint = output.find("Press again to exit", hint + 1);
    REQUIRE(next_hint != std::string::npos);
    CHECK(output.find("Press again to exit", next_hint + 1) == std::string::npos);
    REQUIRE(WIFEXITED(status));
    REQUIRE(WEXITSTATUS(status) == 0);
    CHECK(output.find("\r\n\r\n\r\nfirst\r\nsecond\r\n\r\n\r\n") != std::string::npos);
    CHECK(output.find("\r\n\r\n\r\ndone\r\n\r\n\r\n") != std::string::npos);
}
