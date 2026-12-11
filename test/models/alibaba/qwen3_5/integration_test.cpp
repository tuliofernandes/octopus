#include "models/alibaba/qwen3_5/integration.hpp"
#include "models/contracts/model_integration_contract.hpp"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

class FakeTemplateEngine final : public octopus::llm::ChatTemplateEngine {
  public:
    explicit FakeTemplateEngine(octopus::llm::TemplateRenderResult result)
        : result_(std::move(result)) {}

    octopus::llm::TemplateRenderResult
    render(const octopus::llm::ChatTemplateRequest &request) const override {
        last_request = request;
        ++calls;
        return result_;
    }

    mutable int calls = 0;
    mutable octopus::llm::ChatTemplateRequest last_request;

  private:
    octopus::llm::TemplateRenderResult result_;
};

octopus::llm::Conversation policyConversation() {
    octopus::llm::Conversation conversation;
    conversation.messages.push_back({octopus::llm::Role::System, "System policy stays internal."});
    conversation.messages.push_back(
        {octopus::llm::Role::Developer, "Developer guidance stays internal."});
    conversation.messages.push_back({octopus::llm::Role::User, "Say hello in one short sentence."});
    return conversation;
}

} /* namespace */

TEST_CASE("Qwen3.5 integration remains immovable while borrowing its engine", "[qwen35]") {
    STATIC_REQUIRE_FALSE(
        std::is_copy_constructible_v<octopus::models::alibaba::qwen3_5::Qwen35Integration>);
    STATIC_REQUIRE_FALSE(
        std::is_move_constructible_v<octopus::models::alibaba::qwen3_5::Qwen35Integration>);
}

TEST_CASE("Qwen3.5 integration declares tool capability", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);

    const auto &capabilities = qwen.modelIntegration().capabilities();
    CHECK(capabilities.tools);
    CHECK_FALSE(capabilities.structured_output);
    CHECK_FALSE(capabilities.reasoning);
}

TEST_CASE("Qwen3.5 folds leading policy and disables thinking", "[qwen35]") {
    FakeTemplateEngine engine(
        octopus::llm::TemplateRenderResult::success("metadata-rendered prompt"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);

    const auto compiled = qwen.modelIntegration().compiler().compile(policyConversation());

    REQUIRE(compiled.hasValue());
    CHECK(compiled.value().text == "metadata-rendered prompt");
    CHECK(compiled.value().stop_strings == std::vector<std::string>{"<|im_end|>"});
    CHECK(engine.calls == 1);
    CHECK(engine.last_request.add_generation_prompt);
    CHECK(engine.last_request.reasoning == octopus::llm::TemplateReasoningPolicy::Disabled);
    REQUIRE(engine.last_request.messages.size() == 2);
    CHECK(engine.last_request.messages[0].role == "system");
    CHECK(engine.last_request.messages[0].content == "Octopus operating instructions:\n"
                                                     "[system]\n"
                                                     "System policy stays internal.\n"
                                                     "[developer]\n"
                                                     "Developer guidance stays internal.");
    CHECK(engine.last_request.messages[1].role == "user");
    CHECK(engine.last_request.messages[1].content == "Say hello in one short sentence.");
}

TEST_CASE("Qwen3.5 preserves user and assistant history", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    octopus::llm::Conversation conversation;
    conversation.messages.push_back({octopus::llm::Role::User, "First question"});
    conversation.messages.push_back({octopus::llm::Role::Assistant, "First answer"});
    conversation.messages.push_back({octopus::llm::Role::User, "Second question"});

    const auto compiled = qwen.modelIntegration().compiler().compile(conversation);

    REQUIRE(compiled.hasValue());
    REQUIRE(engine.last_request.messages.size() == 3);
    CHECK(engine.last_request.messages[0].role == "user");
    CHECK(engine.last_request.messages[0].content == "First question");
    CHECK(engine.last_request.messages[1].role == "assistant");
    CHECK(engine.last_request.messages[1].content == "First answer");
    CHECK(engine.last_request.messages[2].role == "user");
    CHECK(engine.last_request.messages[2].content == "Second question");
}

TEST_CASE("Qwen3.5 propagates template failures without fallback", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::failure("template failed"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);

    const auto compiled = qwen.modelIntegration().compiler().compile(policyConversation());

    CHECK_FALSE(compiled.hasValue());
    CHECK(compiled.error().find("template failed") != std::string::npos);
    CHECK(engine.calls == 1);
}

TEST_CASE("Qwen3.5 rejects conversations without a user query", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    octopus::llm::Conversation empty;
    octopus::llm::Conversation policy_only;
    policy_only.messages.push_back({octopus::llm::Role::System, "Policy without a query"});

    const auto empty_result = qwen.modelIntegration().compiler().compile(empty);
    const auto policy_result = qwen.modelIntegration().compiler().compile(policy_only);

    CHECK_FALSE(empty_result.hasValue());
    CHECK(empty_result.error().find("user") != std::string::npos);
    CHECK_FALSE(policy_result.hasValue());
    CHECK(policy_result.error().find("user") != std::string::npos);
    CHECK(engine.calls == 0);
}

TEST_CASE("Qwen3.5 rejects late policy messages before rendering", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    octopus::llm::Conversation conversation;
    conversation.messages.push_back({octopus::llm::Role::User, "Question"});
    conversation.messages.push_back({octopus::llm::Role::Developer, "Late policy"});

    const auto compiled = qwen.modelIntegration().compiler().compile(conversation);

    CHECK_FALSE(compiled.hasValue());
    CHECK(compiled.error().find("leading") != std::string::npos);
    CHECK(engine.calls == 0);
}

TEST_CASE("Qwen3.5 parser passes through and owns assistant text", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    octopus::llm::RawCompletion raw;
    raw.text = "assistant text";

    const auto parsed = qwen.modelIntegration().parser().parse(raw);
    raw.text = "mutated";

    REQUIRE(parsed.hasValue());
    CHECK(parsed.value().text == "assistant text");
}

TEST_CASE("Qwen3.5 satisfies the reusable model integration contract", "[qwen35][contract]") {
    FakeTemplateEngine engine(
        octopus::llm::TemplateRenderResult::success("contract question prompt"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);

    octopus::test::checkModelIntegrationContract(qwen.modelIntegration());
}

TEST_CASE("Qwen3.5 parses complete pilot tool calls and rejects truncation", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    octopus::llm::RawCompletion raw;
    raw.text = "<tool_call>\n<function=misc.hello_world>\n</function>\n</tool_call>";
    auto result = qwen.modelIntegration().parser().parse(raw);
    REQUIRE(result.hasValue());
    REQUIRE(result.value().tool_calls.size() == 1);
    CHECK(result.value().tool_calls[0].identity == "misc.hello_world");
    raw.finish_reason = octopus::llm::FinishReason::MaxTokens;
    CHECK_FALSE(qwen.modelIntegration().parser().parse(raw).hasValue());
}

TEST_CASE("Qwen3.5 does not call tools from quoted examples", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    octopus::llm::RawCompletion raw;
    raw.text = "Example:\n```\n<tool_call>\n<function=misc.hello_world>\n</function>\n</"
               "tool_call>\n```";
    const auto result = qwen.modelIntegration().parser().parse(raw);
    REQUIRE(result.hasValue());
    CHECK(result.value().tool_calls.empty());
    CHECK(result.value().text == raw.text);
}

TEST_CASE("Qwen3.5 preserves supplied arguments for validation", "[qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    octopus::llm::RawCompletion raw;
    raw.text = "<tool_call>\n<function=misc.hello_world>\n<parameter=extra>\nvalue\n</"
               "parameter>\n</function>\n</tool_call>";
    auto result = qwen.modelIntegration().parser().parse(raw);
    REQUIRE(result.hasValue());
    REQUIRE(result.value().tool_calls.size() == 1);
    CHECK(result.value().tool_calls[0].identity == "misc.hello_world");
    CHECK(result.value().tool_calls[0].arguments.contains("extra"));
}

TEST_CASE("Qwen3.5 compiler passes catalog and correlated history to template",
          "[qwen35][prompt]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    octopus::llm::CompletionRequest request{policyConversation(), {}};
    auto &conversation = request.conversation;
    const auto &compiler = qwen.modelIntegration().compiler();
    const nlohmann::json schema = {{"type", "object"},
                                   {"properties", nlohmann::json::object()},
                                   {"additionalProperties", false}};
    conversation.tools.push_back(
        {"misc", "hello_world", "greeting", schema, {}, {{"type", "string"}}});
    conversation.messages.push_back({octopus::llm::Role::Assistant,
                                     "",
                                     {{"one", "misc.hello_world", nlohmann::json::object()}},
                                     {}});
    conversation.messages.push_back({octopus::llm::Role::Tool, "result", {}, "one"});
    REQUIRE(octopus::llm::compilePrompt(request, compiler).hasValue());
    REQUIRE(engine.last_request.tools.size() == 1);
    CHECK(engine.last_request.tools[0].identity() == "misc.hello_world");
    REQUIRE(engine.last_request.messages.size() == 4);
    REQUIRE(engine.last_request.messages[2].tool_calls.size() == 1);
    CHECK(engine.last_request.messages[2].tool_calls[0].id == "one");
    CHECK(engine.last_request.messages[3].role == "tool");
    CHECK(engine.last_request.messages[3].tool_call_id == "one");

    conversation.tools.clear();
    REQUIRE(octopus::llm::compilePrompt(request, compiler).hasValue());
    CHECK(engine.last_request.tools.empty());
    REQUIRE(engine.last_request.messages.size() == 4);
    REQUIRE(engine.last_request.messages[2].tool_calls.size() == 1);
    CHECK(engine.last_request.messages[2].tool_calls[0].identity == "misc.hello_world");
    CHECK(engine.last_request.messages[2].tool_calls[0].id == "one");
    CHECK(engine.last_request.messages[3].content == "result");
    CHECK(engine.last_request.messages[3].tool_call_id == "one");
}

TEST_CASE("Qwen decodes typed parameters using the advertised catalog and preserves strings") {
    octopus::models::alibaba::qwen3_5::Qwen35ResponseParser parser;
    octopus::llm::RawCompletion raw;
    raw.text = "<tool_call>\n<function=misc.example>\n<parameter=program>\n[123]\n</"
               "parameter>\n<parameter=args>\n[\"a b; "
               "$HOME\",\"\"]\n</parameter>\n</function>\n</tool_call>";
    std::vector<octopus::tool::Definition> tools{
        {"misc",
         "example",
         "example",
         {{"type", "object"},
          {"properties",
           {{"program", {{"type", "string"}}},
            {"args", {{"type", "array"}, {"items", {{"type", "string"}}}}}}}},
         {},
         {{"type", "string"}}}};
    auto result = parser.parse(raw, tools);
    REQUIRE(result.hasValue());
    const auto &args = result.value().tool_calls.at(0).arguments;
    CHECK(args.at("program") == "[123]");
    CHECK(args.at("args") == nlohmann::json::array({"a b; $HOME", ""}));
}

TEST_CASE("Qwen decodes typed web search fields and ignores search prose", "[web.search][qwen35]") {
    FakeTemplateEngine engine(octopus::llm::TemplateRenderResult::success("compiled"));
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(engine);
    const auto definition = octopus::tool::loadManifest(TOOL_RESOURCE_ROOT, "web", "search");
    const auto &parser = qwen.modelIntegration().parser();
    const auto parsed = parser.parse({R"(<tool_call>
<function=web.search>
<parameter=query>
science news
</parameter>
<parameter=max_results>
3
</parameter>
<parameter=time_range>
day
</parameter>
</function>
</tool_call>)"},
                                     {definition});
    REQUIRE(parsed);
    REQUIRE(parsed.value().tool_calls.size() == 1);
    CHECK(parsed.value().tool_calls[0].arguments.at("max_results") == 3);
    CHECK(parsed.value().tool_calls[0].arguments.at("query") == "science news");
    const auto prose = parser.parse({"I will search the web for this."}, {definition});
    REQUIRE(prose);
    CHECK(prose.value().tool_calls.empty());
    const auto fenced = parser.parse({"```xml\n<tool_call><function=web.search><parameter=query>"
                                      "example</parameter></function>\n</tool_call>\n```"},
                                     {definition});
    REQUIRE(fenced);
    CHECK(fenced.value().tool_calls.empty());
}

TEST_CASE("Qwen3.5 default model identifies the configured 9B GGUF", "[qwen35]") {
    using octopus::models::alibaba::qwen3_5::Qwen35Integration;

    CHECK(Qwen35Integration::profile().default_model_path == "./models/Qwen3.5-9B-Q8_0.gguf");
}
