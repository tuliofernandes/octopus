#include "models/alibaba/qwen3_5/integration.hpp"
#include "octopus/cli/ask.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sstream>
#include <string>
#include <sys/utsname.h>
#include <utility>

namespace {

class RecordingCompiler final : public octopus::llm::PromptCompiler {
  public:
    octopus::llm::CompileResult
    compile(const octopus::llm::Conversation &conversation) const override {
        last_conversation = conversation;
        ++calls;
        return octopus::llm::CompileResult::success({"compiled", {"<stop>"}});
    }

    mutable int calls = 0;
    mutable octopus::llm::Conversation last_conversation;
};

class PassThroughParser final : public octopus::llm::AssistantResponseParser {
  public:
    octopus::llm::ParseResult parse(const octopus::llm::RawCompletion &completion) const override {
        return octopus::llm::ParseResult::success({completion.text});
    }
};

class FakeBackend final : public octopus::llm::InferenceBackend {
  public:
    explicit FakeBackend(octopus::llm::InferenceResult result) : result_(std::move(result)) {}

    octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &prompt,
                                           const octopus::llm::GenerationOptions &generation,
                                           const octopus::llm::CancellationToken *cancellation,
                                           octopus::llm::CompletionSink *sink) override {
        last_prompt = prompt;
        last_generation = generation;
        last_cancellation = cancellation;
        last_sink = sink;
        ++calls;
        return result_;
    }

    int calls = 0;
    octopus::llm::CompiledPrompt last_prompt;
    octopus::llm::GenerationOptions last_generation;
    const octopus::llm::CancellationToken *last_cancellation = nullptr;
    octopus::llm::CompletionSink *last_sink = nullptr;

  private:
    octopus::llm::InferenceResult result_;
};

class RuntimeHarness final {
  public:
    explicit RuntimeHarness(octopus::llm::InferenceResult completion)
        : integration_({}, compiler, parser), backend(std::move(completion)),
          runtime(integration_, backend) {}

    RecordingCompiler compiler;
    PassThroughParser parser;

  private:
    octopus::llm::ModelIntegration integration_;

  public:
    FakeBackend backend;
    octopus::llm::Runtime runtime;
};

} /* namespace */

TEST_CASE("ask options build a model-neutral completion request", "[ask]") {
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Ask;
    options.prompt = "Who was John Kennedy?";
    options.n_predict = 128;
    options.quiet = true;

    const auto request = octopus::makeAskRequest(options);

    REQUIRE(request.conversation.messages.size() == 3);
    CHECK(request.conversation.messages[0].role == octopus::llm::Role::System);
    CHECK_FALSE(request.conversation.messages[0].content.empty());
    CHECK(request.conversation.messages[1].role == octopus::llm::Role::Developer);
    CHECK_FALSE(request.conversation.messages[1].content.empty());
    CHECK(request.conversation.messages[2].role == octopus::llm::Role::User);
    CHECK(request.conversation.messages[2].content == "Who was John Kennedy?");
    CHECK(request.generation.max_tokens == 128);
    CHECK(request.generation.sampler_profile == octopus::llm::SamplerProfile::Deterministic);
    CHECK(request.generation.repeat_last_n == 64);
    CHECK(request.generation.repeat_penalty == 1.05F);
    CHECK(request.generation.frequency_penalty == 0.0F);
    CHECK(request.generation.presence_penalty == 0.0F);
    CHECK(octopus::llm::repeatPenaltyEnabled(request.generation));
}

TEST_CASE("plain conversation requests append history without advertising its tools",
          "[ask][prompt]") {
    using namespace octopus;

    llm::Conversation history;
    history.messages = {{llm::Role::User, "first"},
                        {llm::Role::Assistant, "answer"},
                        {llm::Role::User, "follow up"}};
    history.tools.push_back(
        {"fixture", "lookup", "lookup", {{"type", "object"}}, {}, {{"type", "string"}}});
    CliOptions options;
    options.n_predict = 32;
    options.quiet = false;

    const auto request = makeConversationRequest(options, history);

    const auto &messages = request.conversation.messages;
    REQUIRE(messages.size() == 5);
    CHECK(messages[0].role == llm::Role::System);
    CHECK(messages[1].role == llm::Role::Developer);
    for (std::size_t i = 0; i < history.messages.size(); ++i) {
        CHECK(messages[i + 2].role == history.messages[i].role);
        CHECK(messages[i + 2].content == history.messages[i].content);
    }
    CHECK(request.conversation.tools.empty());
    CHECK(history.tools.size() == 1);
    CHECK(request.generation.max_tokens == 32);
    CHECK_FALSE(request.generation.quiet);
    CHECK(request.cancellation == nullptr);
}

TEST_CASE("generation options validate repeat penalty policy", "[ask]") {
    octopus::llm::GenerationOptions options;
    CHECK(octopus::llm::validateGenerationOptions(options).ok);

    options.repeat_penalty = 1.05F;
    auto validation = octopus::llm::validateGenerationOptions(options);
    CHECK_FALSE(validation.ok);
    CHECK(validation.error.find("repeat_last_n") != std::string::npos);

    options.repeat_last_n = 64;
    CHECK(octopus::llm::validateGenerationOptions(options).ok);

    options.repeat_penalty = 0.95F;
    validation = octopus::llm::validateGenerationOptions(options);
    CHECK_FALSE(validation.ok);
    CHECK(validation.error.find("repeat_penalty") != std::string::npos);

    options.repeat_penalty = 1.05F;
    options.frequency_penalty = -0.1F;
    validation = octopus::llm::validateGenerationOptions(options);
    CHECK_FALSE(validation.ok);
    CHECK(validation.error.find("frequency_penalty") != std::string::npos);

    options.frequency_penalty = 0.0F;
    options.presence_penalty = -0.1F;
    validation = octopus::llm::validateGenerationOptions(options);
    CHECK_FALSE(validation.ok);
    CHECK(validation.error.find("presence_penalty") != std::string::npos);
}

TEST_CASE("one-shot ask prints only successful completion text", "[ask]") {
    RuntimeHarness harness(octopus::llm::InferenceResult::success(
        {"Hello from the fake backend.", octopus::llm::FinishReason::EndOfGeneration, 6}));
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Ask;
    options.prompt = "Say hello";

    std::ostringstream out;
    std::ostringstream err;
    const auto result = octopus::runOneShotAsk(options, harness.runtime, out, err);

    CHECK(result.exit_code == 0);
    CHECK(harness.compiler.calls == 1);
    CHECK(harness.backend.calls == 1);
    const auto &conversation = harness.compiler.last_conversation;
    REQUIRE(conversation.messages.size() == 3);
    CHECK(conversation.messages[1].role == octopus::llm::Role::Developer);
    CHECK(conversation.messages[1].content.find(
              "When the conversation already answers the request") != std::string::npos);
    CHECK(conversation.tools.empty());
    CHECK(harness.compiler.last_conversation.messages.back().content == "Say hello");
    CHECK(harness.backend.last_prompt.text == "compiled");
    CHECK(harness.backend.last_generation.repeat_last_n == 64);
    CHECK(out.str() == "Hello from the fake backend.\n");
    CHECK(err.str().empty());
}

TEST_CASE("one-shot ask treats loop detection as a successful completion", "[ask]") {
    RuntimeHarness harness(octopus::llm::InferenceResult::success(
        {"Useful prefix.", octopus::llm::FinishReason::LoopDetected, 12}));
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Ask;
    options.prompt = "Say hello";

    std::ostringstream out;
    std::ostringstream err;
    const auto result = octopus::runOneShotAsk(options, harness.runtime, out, err);

    CHECK(result.exit_code == 0);
    CHECK(harness.backend.calls == 1);
    CHECK(out.str() == "Useful prefix.\n");
    CHECK(err.str().empty());
}

TEST_CASE("one-shot ask remains raw while sanitizing terminal controls", "[ask]") {
    RuntimeHarness harness(octopus::llm::InferenceResult::success(
        {"# Markdown\r\n\x1b]52;c;secret\a text", octopus::llm::FinishReason::EndOfGeneration, 3}));
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Ask;
    options.prompt = "Answer safely";

    std::ostringstream out;
    std::ostringstream err;
    const auto result = octopus::runOneShotAsk(options, harness.runtime, out, err);

    CHECK(result.exit_code == 0);
    CHECK(out.str() == "# Markdown\n]52;c;secret text\n");
    CHECK(out.str().find('\x1b') == std::string::npos);
}

TEST_CASE("one-shot ask rejects structured calls from the response parser", "[ask]") {
    namespace qwen = octopus::models::alibaba::qwen3_5;
    std::string text;
    SECTION("only a call") {}
    SECTION("text accompanying a call") { text = "I'll look it up.\n"; }
    text += "<tool_call>\n<function=misc.hello_world>\n</function>\n</tool_call>";

    FakeBackend backend(octopus::llm::InferenceResult::success(
        {text, octopus::llm::FinishReason::EndOfGeneration, 12}));
    RecordingCompiler compiler;
    qwen::Qwen35ResponseParser parser;
    octopus::llm::ModelIntegration integration({true, false, false}, compiler, parser);
    octopus::llm::Runtime runtime(integration, backend);
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Ask;
    options.prompt = "Say hello";

    std::ostringstream out, err;
    const auto result = octopus::runOneShotAsk(options, runtime, out, err);

    CHECK(result.exit_code == 1);
    CHECK(out.str().empty());
    CHECK(err.str() == "Model returned an unexpected tool call in ask mode.\n");
    CHECK(backend.calls == 1);
}

TEST_CASE("one-shot ask reports backend errors on stderr", "[ask]") {
    RuntimeHarness harness(octopus::llm::InferenceResult::failure("model failed"));
    octopus::CliOptions options;
    options.mode = octopus::CliMode::Ask;
    options.prompt = "Say hello";

    std::ostringstream out;
    std::ostringstream err;
    const auto result = octopus::runOneShotAsk(options, harness.runtime, out, err);

    CHECK(result.exit_code == 1);
    CHECK(out.str().empty());
    CHECK(err.str().find("model failed") != std::string::npos);
}

TEST_CASE("conversation requests identify the actual local operating system") {
    struct utsname host;
    REQUIRE(uname(&host) == 0);
    auto request = octopus::makeConversationRequest({}, {});
    REQUIRE(request.conversation.messages.front().role == octopus::llm::Role::System);
    CHECK(request.conversation.messages.front().content.find(host.sysname) != std::string::npos);
    CHECK(request.conversation.messages.front().content.find("locally") != std::string::npos);
}

TEST_CASE("ask keeps general instructions and roles without tool guidance", "[ask][instructions]") {
    struct utsname host;
    REQUIRE(uname(&host) == 0);
    const auto request = octopus::makeAskRequest({});
    REQUIRE(request.conversation.messages.size() == 3);
    const auto &messages = request.conversation.messages;
    CHECK(messages[0].role == octopus::llm::Role::System);
    CHECK(messages[0].content ==
          "You are Octopus, an AI agent for UNIX. The local operating system is " +
              std::string(host.sysname) + ". Tools execute locally on this computer.");
    CHECK(messages[1].role == octopus::llm::Role::Developer);
    CHECK(messages[1].content.find("prioritizing ease and clarity") != std::string::npos);
    CHECK(messages[1].content.find("web.search") == std::string::npos);
    CHECK(messages[1].content.find("os.exec") == std::string::npos);
    CHECK(request.conversation.tools.empty());
    CHECK(messages[2].role == octopus::llm::Role::User);
}
