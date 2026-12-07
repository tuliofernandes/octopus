#include "models/alibaba/qwen3_5/integration.hpp"
#include "octopus/chat/runtime.hpp"
#include "octopus/cli/ask.hpp"
#include "octopus/inference/backend/llama_cpp_backend.hpp"
#include "tool/web/search/engines/duckduckgo/duckduckgo.hpp"
#include "tool/web/search/search.hpp"

#include <chrono>
#include <iostream>
#include <llama.h>
#include <memory>
#include <string>

namespace {

class FixtureHttp final : public octopus::tool::web_search::HttpTransport {
  public:
    explicit FixtureHttp(bool failure) : failure_(failure) {}

    octopus::tool::web_search::HttpResponse get(const octopus::tool::web_search::HttpRequest &,
                                                const octopus::core::CancellationToken *) override {
        ++requests;
        if (failure_)
            return {429, {}, {}, false};
        return {200,
                "<html><table><tr><td><a class='result-link' "
                "href='https://example.org/aster'>Aster news</a></td></tr>"
                "<tr><td class='result-snippet'>Synthetic fixture: Aster announced "
                "project Cedar-91 today.</td></tr></table></html>",
                {},
                false};
    }

    int requests = 0;

  private:
    bool failure_;
};

class Recorder final : public octopus::llm::PromptCompiler {
  public:
    Recorder(const octopus::llm::PromptCompiler &inner, const llama_vocab *vocab)
        : inner_(inner), vocab_(vocab) {}

    octopus::llm::CompileResult
    compile(const octopus::llm::Conversation &conversation) const override {
        auto result = inner_.compile(conversation);
        if (result) {
            const auto &text = result.value().text;
            const auto count = llama_tokenize(
                vocab_, text.data(), static_cast<int32_t>(text.size()), nullptr, 0, true, true);
            prompts.push_back({{"text", text}, {"tokens", count < 0 ? -count : count}});
        }
        return result;
    }

    mutable std::vector<nlohmann::json> prompts;

  private:
    const octopus::llm::PromptCompiler &inner_;
    const llama_vocab *vocab_;
};

} /* namespace */

int main(int argc, char **argv) {
    if (argc != 4) {
        std::cerr << "usage: web_search_probe MODEL TOOL_ROOT news-pt|failure|stable\n";
        return 2;
    }
    const std::string name = argv[3];
    if (name != "news-pt" && name != "failure" && name != "stable")
        return 2;
    auto params = llama_model_default_params();
    params.vocab_only = true;
    params.n_gpu_layers = 0;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> vocabulary(
        llama_model_load_from_file(argv[1], params), llama_model_free);
    if (!vocabulary)
        return 2;
    octopus::inference::LlamaCppBackend backend({argv[1], 99, true});
    octopus::models::alibaba::qwen3_5::Qwen35Integration qwen(backend);
    Recorder compiler(qwen.modelIntegration().compiler(), llama_model_get_vocab(vocabulary.get()));
    octopus::llm::ModelIntegration model(qwen.modelIntegration().capabilities(), compiler,
                                         qwen.modelIntegration().parser());
    octopus::llm::Runtime llm(model, backend);
    FixtureHttp http(name == "failure");
    octopus::tool::web_search::DuckDuckGoLite engine(http, [] { return "2026-12-05T12:00:00Z"; });
    octopus::tool::Registry registry;
    int searches = 0, local_calls = 0;
    for (const auto &identity : std::vector<std::pair<std::string, std::string>>{
             {"misc", "hello_world"}, {"os", "exec"}, {"web", "search"}}) {
        auto definition = octopus::tool::loadManifest(argv[2], identity.first, identity.second);
        const bool web = definition.identity() == "web.search";
        if (!registry.add(definition, [&, web](const auto &args, const auto *cancel) {
                if (!web) {
                    ++local_calls;
                    return octopus::tool::Outcome::failure(octopus::tool::DomainError::make(
                        "fixture_disabled", "Synthetic fixture: local execution disabled"));
                }
                ++searches;
                return octopus::tool::web_search::run(args, engine, cancel);
            }))
            return 2;
    }
    octopus::tool::AllowAllSecurityPolicy policy;
    octopus::tool::Executor executor(registry, policy);
    octopus::CliOptions options;
    options.n_predict = 768;
    auto base = octopus::makeConversationRequest(options, {});
    octopus::chat::Runtime chat(llm, registry, executor, base, 8,
                                [] { return "2026-12-05T12:00:00Z"; });
    const std::string prompt = name == "news-pt"
                                   ? "Quais as últimas notícias da Aster Research Collective?"
                               : name == "failure" ? "Who leads the Aster Research Collective?"
                                                   : "Explain binary search briefly.";
    nlohmann::json traces = nlohmann::json::array();
    int generated = 0;
    const auto start = std::chrono::steady_clock::now();
    auto result = chat.turn(
        prompt, nullptr, nullptr, nullptr,
        [&](const auto &call, const auto &payload, auto) {
            traces.push_back({{"id", call.id},
                              {"identity", call.identity},
                              {"arguments", call.arguments},
                              {"payload", payload}});
        },
        [&](auto, const auto &completion) {
            if (completion)
                generated += completion.value().generated_tokens;
        });
    std::cout << nlohmann::json{{"case", name},
                                {"prompt", prompt},
                                {"search_executions", searches},
                                {"fake_http_requests", http.requests},
                                {"local_proposals", local_calls},
                                {"calls", traces},
                                {"generated_tokens", generated},
                                {"elapsed_ms",
                                 std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count()},
                                {"status", static_cast<int>(result.status)},
                                {"finish_reason",
                                 result ? static_cast<int>(result.value().finish_reason) : -1},
                                {"answer", result ? result.value().response.text : result.error()},
                                {"prompts", compiler.prompts}}
                     .dump()
              << std::endl;
}
