#include "octopus/cli/ask.hpp"

#include "octopus/chat/request.hpp"
#include "octopus/cli/terminal_renderer.hpp"
#include "octopus/llm/context.hpp"

#include <optional>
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
    struct utsname host;
    const auto host_os =
        uname(&host) == 0 ? std::optional<std::string>(host.sysname) : std::nullopt;

    llm::GenerationOptions generation;
    generation.max_tokens = options.n_predict;
    generation.quiet = options.quiet;
    generation.repeat_last_n = kAskRepeatLastN;
    generation.repeat_penalty = kAskRepeatPenalty;
    return chat::makeConversationRequest(generation, conversation, host_os);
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
