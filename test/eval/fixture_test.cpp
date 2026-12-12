#include "../integration/probe_policy.hpp"
#include "fixture_support.hpp"
#include "octopus/chat/runtime.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <set>
#include <stdexcept>

namespace {

using namespace octopus;
using Json = nlohmann::json;

class ScriptedModel final : public llm::PromptCompiler,
                            public llm::InferenceBackend,
                            public llm::AssistantResponseParser {
  public:
    explicit ScriptedModel(const Json &script) : script_(script) {}

    mutable std::vector<llm::Conversation> requests;

    llm::CompileResult compile(const llm::Conversation &request) const override {
        requests.push_back(request);
        return llm::CompileResult::success({"scripted", {}});
    }

    llm::InferenceResult generate(const llm::CompiledPrompt &, const llm::GenerationOptions &,
                                  const llm::CancellationToken *, llm::CompletionSink *) override {
        if (next_ == script_.size())
            return llm::InferenceResult::failure("model script exhausted");
        return llm::InferenceResult::success(
            {script_.at(next_++).dump(), llm::FinishReason::Stop, 0});
    }

    llm::ParseResult parse(const llm::RawCompletion &raw) const override {
        const auto step = Json::parse(raw.text);
        if (step.contains("call")) {
            const auto &call = step.at("call");
            return llm::ParseResult::success({"", {{"", call.at("tool"), call.at("arguments")}}});
        }
        return llm::ParseResult::success({step.at("text")});
    }

  private:
    const Json &script_;
    std::size_t next_ = 0;
};

Json transcript(const llm::Conversation &conversation) {
    Json messages = Json::array();
    for (const auto &message : conversation.messages) {
        switch (message.role) {
        case llm::Role::User:
            messages.push_back({{"user", message.content}});
            break;
        case llm::Role::Assistant:
            if (message.tool_calls.empty())
                messages.push_back({{"answer", message.content}});
            for (const auto &call : message.tool_calls)
                messages.push_back(
                    {{"id", call.id}, {"tool", call.identity}, {"arguments", call.arguments}});
            break;
        case llm::Role::Tool:
            messages.push_back(
                {{"id", message.tool_call_id}, {"result", Json::parse(message.content)}});
            break;
        case llm::Role::System:
        case llm::Role::Developer:
            break;
        }
    }
    return messages;
}

void runCase(const Json &fixture, const Json &suite) {
    const auto &turns = fixture.at("turns");
    REQUIRE(turns.is_array());
    REQUIRE_FALSE(turns.empty());
    Json script = Json::array();
    for (const auto &turn : turns)
        for (const auto &step : turn.at("script"))
            script.push_back(step);
    ScriptedModel model(script);
    llm::ModelIntegration integration({true, false, false}, model, model);
    llm::Runtime llm(integration, model);

    const auto definition = eval::definitionFor(suite, fixture);
    const auto identity = definition.identity();
    std::size_t turn_index = 0;
    std::vector<Json> executions;
    tool::Registry registry;
    REQUIRE(registry.add(definition, [&](const auto &arguments, const auto *) {
        const auto &attempts = turns.at(turn_index).at("attempts");
        executions.push_back(arguments);
        const auto index = executions.size() - 1;
        if (index >= attempts.size() || arguments != attempts.at(index).at("arguments"))
            return eval::unexpectedCall();
        return eval::simulate(attempts.at(index).at("result"), identity);
    }));
    tool::AllowAllSecurityPolicy policy;
    tool::Executor executor(registry, policy);
    const auto round_limit = fixture.value("round_limit", std::size_t{8});
    chat::Runtime runtime(llm, registry, executor, {}, round_limit,
                          [] { return "2026-01-01T00:00:00Z"; });

    Json expected_history = Json::array();
    std::set<std::string> ids;
    std::size_t request_index = 0;
    for (; turn_index < turns.size(); ++turn_index) {
        const auto &turn = turns.at(turn_index);
        CAPTURE(turn.at("user"));
        const auto &attempts = turn.at("attempts");
        executions.clear();
        Json trace = Json::array();
        const auto user = turn.at("user").get<std::string>();
        const auto result = runtime.turn(user, nullptr, nullptr, nullptr,
                                         [&](const auto &call, const auto &payload, auto) {
                                             trace.push_back({{"id", call.id},
                                                              {"tool", call.identity},
                                                              {"arguments", call.arguments},
                                                              {"result", payload}});
                                         });

        const auto &steps = turn.at("script");
        REQUIRE(steps.is_array());
        REQUIRE_FALSE(steps.empty());
        REQUIRE(model.requests.size() == request_index + steps.size());
        REQUIRE(trace.size() == attempts.size());
        REQUIRE(attempts.size() <= steps.size());
        REQUIRE(executions.size() == attempts.size());

        expected_history.push_back({{"user", user}});
        for (std::size_t i = 0; i < steps.size(); ++i) {
            CAPTURE(i);
            const auto &request = model.requests.at(request_index++);
            CHECK(transcript(request) == expected_history);
            if (!steps.at(i).value("tools_available", true)) {
                CHECK(request.tools.empty());
            } else {
                REQUIRE(request.tools.size() == 1);
                CHECK(request.tools.front().identity() == identity);
            }
            if (i >= attempts.size())
                continue;

            const auto &attempt = attempts.at(i);
            CHECK(executions.at(i) == attempt.at("arguments"));
            const auto id = trace.at(i).at("id").get<std::string>();
            CHECK_FALSE(id.empty());
            CHECK(ids.insert(id).second);
            CHECK(trace.at(i) == Json({{"id", id},
                                       {"tool", attempt.at("tool")},
                                       {"arguments", attempt.at("arguments")},
                                       {"result", attempt.at("result")}}));
            expected_history.push_back(
                {{"id", id}, {"tool", attempt.at("tool")}, {"arguments", attempt.at("arguments")}});
            expected_history.push_back({{"id", id}, {"result", attempt.at("result")}});
        }

        REQUIRE(result.hasValue());
        const auto &answer = result.value().response.text;
        const auto &status = turn.at("status");
        REQUIRE((status == "completed" || status == "cancelled"));
        if (status == "cancelled") {
            CHECK(result.status == chat::TurnStatus::Cancelled);
            CHECK(result.value().finish_reason == llm::FinishReason::Cancelled);
            CHECK(answer.empty());
        } else {
            CHECK(result.status == chat::TurnStatus::Completed);
            CHECK(result.value().finish_reason == llm::FinishReason::Stop);
            expected_history.push_back({{"answer", answer}});
        }
        CHECK(result.value().response.tool_calls.empty());
        for (const auto &value : turn.at("answer_contains"))
            CHECK(answer.find(value.get<std::string>()) != std::string::npos);
        for (const auto &value : turn.value("answer_excludes", Json::array()))
            CHECK(answer.find(value.get<std::string>()) == std::string::npos);
        for (const auto &pattern : turn.value("answer_patterns", Json::array()))
            CHECK(eval::matchesPattern(answer, pattern));
        CHECK(transcript(runtime.history()) == expected_history);
    }
}

} /* namespace */

TEST_CASE("Deterministic chat fixtures v1", "[chat][deterministic-fixtures]") {
    std::ifstream input(OCTOPUS_CHAT_FIXTURES);
    REQUIRE(input.is_open());
    const auto suite = Json::parse(input);
    REQUIRE(suite.at("version") == 1);
    const auto &cases = suite.at("cases");
    REQUIRE(cases.is_array());
    REQUIRE_FALSE(cases.empty());
    for (const auto &fixture : cases) {
        DYNAMIC_SECTION(fixture.at("id").get<std::string>()) { runCase(fixture, suite); }
    }
}

TEST_CASE("Tool call probe limits each scripted turn before handlers run") {
    using octopus::test::ProbePolicy;
    const Json expected{{"value", "expected"}};
    const Json other{{"value", "other"}};
    const auto step = [](const std::string &identity, const Json &arguments) {
        return Json{{"call", {{"tool", identity}, {"arguments", arguments}}}};
    };

    struct Requester final : tool::ApprovalRequester {
        bool allow = true;
        mutable int requests = 0;

        tool::ApprovalDecision request(const tool::ApprovalRequest &,
                                       const core::CancellationToken *) const override {
            ++requests;
            return allow ? tool::ApprovalDecision::Allow : tool::ApprovalDecision::Deny;
        }
    } requester;

    ProbePolicy policy(requester);
    tool::Registry registry;
    int intended = 0;
    int unrelated = 0;
    const Json schema{{"type", "object"}};
    REQUIRE(registry.add({"test", "intended", "Intended", schema, {"process.exec"}, schema},
                         [&](const auto &, const auto *) {
                             ++intended;
                             return tool::Outcome::success(Json::object());
                         }));
    REQUIRE(registry.add({"test", "unrelated", "Unrelated", schema, {"network.search"}, schema},
                         [&](const auto &, const auto *) {
                             ++unrelated;
                             return tool::Outcome::success(Json::object());
                         }));
    tool::Executor executor(registry, policy);
    Json script;
    int expected_executions = 0;
    SECTION("different identity") {
        policy.expect("test.intended", expected);
        script = Json::array({step("test.unrelated", expected)});
    }
    SECTION("different arguments") {
        policy.expect("test.intended", expected);
        script = Json::array({step("test.intended", other)});
    }
    SECTION("second exact call") {
        policy.expect("test.intended", expected);
        script = Json::array({step("test.intended", expected), step("test.intended", expected)});
        expected_executions = 1;
    }
    SECTION("exact call denied by requester") {
        requester.allow = false;
        policy.expect("test.intended", expected);
        script = Json::array({step("test.intended", expected)});
    }
    SECTION("plain reply turn") { script = Json::array({step("test.intended", expected)}); }
    ScriptedModel model(script);
    llm::ModelIntegration integration({true, false, false}, model, model);
    llm::Runtime llm(integration, model);
    chat::Runtime runtime(llm, registry, executor, {});
    CHECK(runtime.turn("scripted scenario", nullptr).status == chat::TurnStatus::Denied);
    CHECK(intended == expected_executions);
    CHECK(unrelated == 0);
    CHECK(requester.requests == (requester.allow ? expected_executions : 1));
}
