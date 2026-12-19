#include "models/alibaba/qwen3_5/integration.hpp"
#include "octopus/daemon/service.hpp"
#include "octopus/tool/resources.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

namespace llm = octopus::llm;
using namespace std::chrono_literals;

octopus::daemon::ResumeStamp readFixtureClock() noexcept {
    const char *path = std::getenv("OCTOPUS_FIXTURE_RESUME_CLOCK");
    if (path == nullptr)
        return octopus::daemon::readSuspendedTime();
    std::FILE *file = std::fopen(path, "r");
    if (file == nullptr)
        return std::nullopt;
    long long milliseconds = 0;
    const int fields = std::fscanf(file, "%lld", &milliseconds);
    std::fclose(file);
    if (fields != 1)
        return std::nullopt;
    return std::chrono::milliseconds(milliseconds);
}

class Fixture final : public llm::InferenceBackend, public llm::ChatTemplateEngine {
  public:
    llm::TemplateRenderResult render(const llm::ChatTemplateRequest &request) const override {
        std::string text;
        bool has_history = false;
        bool has_tool_result = false;
        bool had_tool_result = false;
        bool has_oversize = false;
        for (const auto &message : request.messages) {
            has_history |= message.role == "assistant" && message.content == "first answer";
            has_oversize |= message.role == "assistant" && message.content.size() > 128 * 1024;
            if (message.role == "user") {
                text = message.content;
                has_tool_result = false;
            }
            has_tool_result |= message.role == "tool";
            had_tool_result |= message.role == "tool";
        }
        if (has_tool_result)
            text = text == "command oversize" ? "oversize" : "tool completed";
        else if (text == "tool remembered")
            text = had_tool_result ? "tool remembered" : "tool missing";
        else if (text == "history")
            text = has_history ? "history present" : "history absent";
        else if (text == "oversize remembered")
            text = has_oversize ? "oversize present" : "oversize absent";
        return llm::TemplateRenderResult::success(std::move(text));
    }

    llm::InferenceResult generate(const llm::CompiledPrompt &prompt, const llm::GenerationOptions &,
                                  const llm::CancellationToken *cancel,
                                  llm::CompletionSink *sink) override {
        using llm::FinishReason;
        if (sink)
            sink->onText({"unpublished preview"});
        if (prompt.text == "slow") {
            for (auto n = 0; n < 1500; ++n) {
                if (cancel && cancel->isCancellationRequested())
                    return llm::InferenceResult::success(
                        {"partial result", FinishReason::Cancelled});
                std::this_thread::sleep_for(2ms);
            }
        }
        if (prompt.text == "command" || prompt.text == "command oversize")
            return llm::InferenceResult::success(
                {"<tool_call>\n<function=os.exec>\n<parameter=command>\nprintf marker > marker\n"
                 "</parameter>\n</function>\n</tool_call>",
                 FinishReason::Stop});
        if (prompt.text == "lose worker") {
            healthy = false;
            return llm::InferenceResult::failure("private backend diagnostic");
        }
        if (prompt.text == "oversize")
            return llm::InferenceResult::success({std::string(150000, 'x'), FinishReason::Stop});
        if (prompt.text == "long")
            return llm::InferenceResult::success({std::string(110000, 'x'), FinishReason::Stop});
        return llm::InferenceResult::success({prompt.text, FinishReason::Stop});
    }

    bool healthy = true;
};

} /* namespace */

int main(int argc, char **argv) {
    if (argc != 2)
        return 1;
    Fixture backend;
    octopus::models::alibaba::qwen3_5::Qwen35Integration integration(backend);
    llm::Runtime runtime(integration.modelIntegration(), backend);
    return octopus::daemon::serve(runtime,
                                  {[&](const llm::CancellationToken *) {
                                       backend.healthy = true;
                                       return octopus::daemon::Readiness{true, "cpu", {}};
                                   },
                                   [&] { return backend.healthy; },
                                   [](const llm::CancellationToken *) {}, [] {}},
                                  argv[1], readFixtureClock);
}
