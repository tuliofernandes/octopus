#include "octopus/cli/ask.hpp"

#include "octopus/chat/request.hpp"
#include "octopus/cli/terminal_renderer.hpp"
#include "octopus/llm/context.hpp"

#include <ostream>
#include <string>
#include <utility>

namespace octopus {
llm::CompletionRequest makeConversationRequest(const CliOptions &options,
                                               const llm::Conversation &conversation) {
    return chat::makeConversationRequest(
        chat::conversationGeneration(options.n_predict, options.quiet), conversation,
        chat::hostOperatingSystem());
}

llm::CompletionRequest makeAskRequest(const CliOptions &options) {
    llm::Conversation conversation;
    llm::appendUserInput(conversation, options.prompt);
    return makeConversationRequest(options, conversation);
}

AskRunResult runOneShotAsk(const CliOptions &options, llm::Runtime &runtime, std::ostream &out,
                           std::ostream &err) {
    auto completion = runtime.complete(makeAskRequest(options));

    if (!completion.hasValue()) {
        err << (completion.error().empty() ? "LLM backend error" : completion.error()) << '\n';
        return {1, std::move(completion)};
    }

    const auto &response = completion.value().response;
    if (!response.tool_calls.empty()) {
        err << "Model returned an unexpected tool call in ask mode.\n";
        return {1, std::move(completion)};
    }

    const std::string text = sanitizeTerminalText(response.text);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.put('\n');
    return {0, std::move(completion)};
}

} /* namespace octopus */
