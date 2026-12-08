#include "octopus/cli/ask.hpp"

#include "octopus/chat/instructions.hpp"
#include "octopus/cli/terminal_renderer.hpp"
#include "octopus/llm/context.hpp"

#include <ostream>
#include <string>
#include <sys/utsname.h>
#include <utility>

namespace octopus {
namespace {

constexpr int kAskRepeatLastN = 64;
constexpr float kAskRepeatPenalty = 1.05F;

/* Only transport/backend failures should make the CLI fail. Other finish */
/* reasons, including loop detection, can still produce user-visible text. */
bool completionFailed(const llm::CompletionResult &completion) { return !completion.hasValue(); }

} /* namespace */

llm::CompletionRequest makeConversationRequest(const CliOptions &options,
                                               const llm::Conversation &conversation) {
    llm::CompletionRequest request;
    /* Keep the conversation structured as long as possible. Rendering to one */
    /* model-specific prompt string happens later in the backend. */
    struct utsname host;
    const auto host_os =
        uname(&host) == 0 ? std::optional<std::string>(host.sysname) : std::nullopt;
    chat::appendBuiltinInstructions(request.conversation, host_os);
    llm::appendConversation(request.conversation, conversation);
    /* CLI requests are deterministic and conservative for now: useful for */
    /* testing, reproducibility, and reducing small-model repetition. */
    request.generation.max_tokens = options.n_predict;
    request.generation.sampler_profile = llm::SamplerProfile::Deterministic;
    request.generation.quiet = options.quiet;
    request.generation.repeat_last_n = kAskRepeatLastN;
    request.generation.repeat_penalty = kAskRepeatPenalty;
    request.generation.frequency_penalty = 0.0F;
    request.generation.presence_penalty = 0.0F;
    return request;
}

llm::CompletionRequest makeAskRequest(const CliOptions &options) {
    llm::Conversation conversation;
    llm::appendUserInput(conversation, options.prompt);
    return makeConversationRequest(options, conversation);
}

AskRunResult runOneShotAsk(const CliOptions &options, llm::Runtime &runtime, std::ostream &out,
                           std::ostream &err) {
    auto completion = runtime.complete(makeAskRequest(options));

    if (completionFailed(completion)) {
        err << (completion.error().empty() ? "LLM backend error" : completion.error()) << '\n';
        return {1, std::move(completion)};
    }

    const std::string text = sanitizeTerminalText(completion.value().response.text);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.put('\n');
    return {0, std::move(completion)};
}

} /* namespace octopus */
