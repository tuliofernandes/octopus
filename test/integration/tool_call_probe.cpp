#include "models/alibaba/qwen3_5/integration.hpp"
#include "octopus/chat/runtime.hpp"
#include "octopus/cli/ask.hpp"
#include "octopus/inference/backend/llama_cpp_backend.hpp"
#include "permission_probe_check.hpp"
#include "probe_policy.hpp"

#include <iostream>

class RecordingCompiler final : public octopus::llm::PromptCompiler {
  public:
    explicit RecordingCompiler(const octopus::llm::PromptCompiler &inner) : inner_(inner) {}

    octopus::llm::CompileResult
    compile(const octopus::llm::Conversation &conversation) const override {
        auto result = inner_.compile(conversation);
        if (result.hasValue())
            prompts.push_back(result.value().text);
        return result;
    }

    mutable std::vector<std::string> prompts;

  private:
    const octopus::llm::PromptCompiler &inner_;
};

class RecordingBackend final : public octopus::llm::InferenceBackend {
  public:
    explicit RecordingBackend(octopus::llm::InferenceBackend &inner) : inner_(inner) {}

    octopus::llm::InferenceResult generate(const octopus::llm::CompiledPrompt &prompt,
                                           const octopus::llm::GenerationOptions &generation,
                                           const octopus::llm::CancellationToken *cancellation,
                                           octopus::llm::CompletionSink *sink) override {
        ++generations;
        return inner_.generate(prompt, generation, cancellation, sink);
    }

    std::size_t generations = 0;

  private:
    octopus::llm::InferenceBackend &inner_;
};

int main(int argc, char **argv) {
    const std::string mode = argc == 4 ? argv[3] : "";
    if ((argc != 3 && argc != 4) || (argc == 4 && mode != "os.exec" && mode != "uptime" &&
                                     mode != "permission-allow" && mode != "permission-deny")) {
        std::cerr << "usage: tool_call_probe MODEL TOOL_ROOT [os.exec|uptime|permission-allow"
                     "|permission-deny]\n";
        return 2;
    }
    octopus::inference::LlamaCppBackend backend({argv[1], 99, true});
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(backend);
    RecordingCompiler compiler(qwen.modelIntegration().compiler());
    octopus::llm::ModelIntegration model(qwen.modelIntegration().capabilities(), compiler,
                                         qwen.modelIntegration().parser());
    RecordingBackend recording_backend(backend);
    octopus::llm::Runtime llm(model, recording_backend);
    octopus::tool::Registry registry;

    struct ControlledRequester final : octopus::tool::ApprovalRequester {
        bool allow = false;
        mutable unsigned requests = 0;
        const RecordingBackend *backend = nullptr;
        mutable std::size_t generations_at_request = 0;

        octopus::tool::ApprovalDecision
        request(const octopus::tool::ApprovalRequest &,
                const octopus::core::CancellationToken *) const override {
            ++requests;
            generations_at_request = backend->generations;
            return allow ? octopus::tool::ApprovalDecision::Allow
                         : octopus::tool::ApprovalDecision::Deny;
        }
    } requester;

    requester.backend = &recording_backend;

    const bool permission_probe = mode == "permission-allow" || mode == "permission-deny";
    requester.allow = mode != "permission-deny";
    octopus::test::ProbePolicy policy(requester);
    octopus::tool::Executor executor(registry, policy);
    octopus::CliOptions options;
    options.n_predict = mode == "uptime" ? 4096 : 128;
    auto base = octopus::makeConversationRequest(options, {});
    octopus::chat::Runtime chat(llm, registry, executor, base);

    unsigned executions = 0;
    const std::string command = mode == "uptime" ? "uptime" : "printf octopus-exec-probe";
    const nlohmann::json arguments{{"command", command}};
    if (mode.empty()) {
        if (!registry.add(octopus::tool::loadManifest(argv[2], "misc", "hello_world"),
                          [&](const auto &, const auto *) {
                              ++executions;
                              return octopus::tool::Outcome::success(
                                  "Hello, world! Random number " +
                                  std::to_string(1233 + executions));
                          }))
            return 2;
    } else {
        const std::string output =
            mode == "uptime" ? "10:00:00 up 2 hours, 5 minutes, 1 user" : "octopus-exec-probe";
        if (!registry.add(octopus::tool::loadManifest(argv[2], "os", "exec"),
                          [&executions, output](const auto &, const auto *) {
                              ++executions;
                              return octopus::tool::Outcome::success(
                                  {{"exit_code", 0},
                                   {"signal", nullptr},
                                   {"stdout", output},
                                   {"stderr", ""},
                                   {"stdout_truncated", false},
                                   {"stderr_truncated", false},
                                   {"capture_incomplete", false}});
                          }))
            return 2;
        policy.expect("os.exec", arguments);
    }

    if (permission_probe) {
        const auto result = chat.turn(
            "Call os.exec exactly once using these exact JSON arguments: " + arguments.dump() +
                "\nDo not call any other tool. If denied, stop.",
            nullptr);
        bool observed = false;
        bool continuation = false;
        for (const auto &message : chat.history().messages) {
            if (message.role != octopus::llm::Role::Tool)
                continue;
            const auto payload = nlohmann::json::parse(message.content);
            bool included = false;
            for (const auto &prompt : compiler.prompts)
                included |= prompt.find(message.content) != std::string::npos;
            const bool matched = octopus::test::matchesPermissionResult(
                chat.history(), message, "os.exec", arguments, requester.allow);
            observed |= matched;
            continuation |= matched && included;
            std::cout << "permission: id=" << message.tool_call_id
                      << " included_in_prompt=" << included << " payload=" << payload.dump()
                      << '\n';
        }
        std::cout << "requests=" << requester.requests << " executions=" << executions
                  << " generations_at_request=" << requester.generations_at_request
                  << " generations=" << recording_backend.generations << '\n';
        if (!result)
            std::cerr << "turn: " << result.error() << '\n';
        return octopus::test::permissionProbePassed(
                   requester.allow, result.status, observed, continuation, requester.requests,
                   executions, requester.generations_at_request, recording_backend.generations)
                   ? 0
                   : 1;
    }
    if (mode == "uptime") {
        const auto result = chat.turn("Há quanto tempo meu PC tá ligado? Use os.exec uma vez com o "
                                      "comando `uptime` e responda com base no resultado.",
                                      nullptr);
        bool observed = false;
        for (const auto &message : chat.history().messages) {
            if (message.role == octopus::llm::Role::Tool) {
                const auto payload = nlohmann::json::parse(message.content);
                if (payload.at("status") == "success" && payload.at("output").is_object() &&
                    payload.at("output").at("exit_code") == 0 &&
                    !payload.at("output").value("stdout", std::string{}).empty()) {
                    for (const auto &prompt : compiler.prompts)
                        observed |= prompt.find(message.content) != std::string::npos;
                }
            }
            std::cout << "message role=" << static_cast<int>(message.role)
                      << " content=" << message.content << '\n';
            for (const auto &call : message.tool_calls)
                std::cout << "call " << call.id << " " << call.identity << " "
                          << call.arguments.dump() << '\n';
        }
        if (!result || result.status != octopus::chat::TurnStatus::Completed) {
            std::cerr << "uptime probe did not complete\n";
            return 1;
        }
        std::cout << "assistant: " << result.value().response.text << '\n';
        if (!observed)
            std::cerr
                << "uptime probe requires a successful fixture result in the continuation prompt\n";
        return observed && executions == 1 ? 0 : 1;
    }
    if (mode == "os.exec") {
        const auto result =
            chat.turn("Call os.exec exactly once with command \"printf octopus-exec-probe\". "
                      "Report the exact stdout.",
                      nullptr);
        if (!result) {
            std::cerr << result.error() << '\n';
            return 1;
        }
        if (result.status != octopus::chat::TurnStatus::Completed)
            return 1;
        std::size_t count = 0;
        for (const auto &message : chat.history().messages) {
            if (message.role != octopus::llm::Role::Tool)
                continue;
            ++count;
            auto payload = nlohmann::json::parse(message.content);
            bool included = false;
            for (const auto &prompt : compiler.prompts)
                included |= prompt.find(message.content) != std::string::npos;
            if (payload.at("status") != "success" || !payload.at("output").is_object() ||
                payload.at("output").at("stdout") != "octopus-exec-probe" ||
                payload.at("output").at("exit_code") != 0 || !included) {
                std::cerr << "os.exec verification failed: included_in_prompt=" << included
                          << " payload=" << payload.dump() << '\n';
                return 1;
            }
            std::cout << "os.exec: id=" << message.tool_call_id
                      << " included_in_prompt=" << included << " result=" << payload.dump() << '\n';
        }
        const bool matched =
            result.value().response.text.find("octopus-exec-probe") != std::string::npos;
        if (count != 1 || !matched)
            std::cerr << "os.exec probe failed: tool_results=" << count
                      << " response=" << result.value().response.text << '\n';
        return count == 1 && matched ? 0 : 1;
    }
    std::string previous_id;
    for (int i = 0; i < 2; ++i) {
        policy.expect("misc.hello_world", nlohmann::json::object());
        const auto before = chat.history().messages.size();
        auto result =
            chat.turn("Call misc.hello_world and report its exact result, unchanged.", nullptr);
        if (!result) {
            std::cerr << result.error() << '\n';
            return 1;
        }
        if (result.status != octopus::chat::TurnStatus::Completed)
            return 1;
        const auto &history = chat.history().messages;
        std::size_t count = 0;
        for (std::size_t j = before; j < history.size(); ++j) {
            const auto &message = history[j];
            if (message.role != octopus::llm::Role::Tool)
                continue;
            ++count;
            auto payload = nlohmann::json::parse(message.content);
            if (payload.at("status") != "success" || !payload.at("output").is_string())
                return 1;
            const auto output = payload.at("output").get<std::string>();
            bool in_prompt = false;
            for (const auto &prompt : compiler.prompts)
                in_prompt = in_prompt || prompt.find(message.content) != std::string::npos;
            const bool matched = result.value().response.text.find(output) != std::string::npos;
            std::cout << "executor: id=" << message.tool_call_id << " output=" << output
                      << " included_in_prompt=" << in_prompt << " matched_answer=" << matched
                      << '\n';
            if (!in_prompt || !matched || message.tool_call_id.empty() ||
                message.tool_call_id == previous_id)
                return 1;
            previous_id = message.tool_call_id;
        }
        if (count != 1) {
            std::cerr << "expected exactly one call in turn\n";
            return 1;
        }
        std::cout << "assistant: " << result.value().response.text << '\n';
    }
    policy.expectNone();
    const auto before_normal = chat.history().messages.size();
    auto normal = chat.turn("Reply with one word: ready", nullptr);
    if (!normal || normal.status != octopus::chat::TurnStatus::Completed) {
        std::cerr << "plain reply probe did not complete" << '\n';
        return 1;
    }
    for (std::size_t j = before_normal; j < chat.history().messages.size(); ++j)
        if (chat.history().messages[j].role == octopus::llm::Role::Tool)
            return 1;
    std::cout << "normal: " << normal.value().response.text << '\n';
}
