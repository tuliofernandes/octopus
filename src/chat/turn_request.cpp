#include "turn_request.hpp"

#include "octopus/chat/instructions.hpp"
#include "octopus/chat/request.hpp"
#include "octopus/llm/context.hpp"

#include <ctime>
#include <iomanip>
#include <sstream>

namespace octopus::chat {

llm::CompletionRequest makeConversationRequest(llm::GenerationOptions generation,
                                               const llm::Conversation &history,
                                               const std::optional<std::string> &host_os) {
    llm::CompletionRequest request;
    request.generation = generation;
    appendBuiltinInstructions(request.conversation, host_os);
    llm::appendConversation(request.conversation, history);
    return request;
}

std::string turnTime(const std::function<std::string()> &clock) {
    try {
        if (clock)
            return clock();
        const auto now = std::time(nullptr);
        std::tm utc{};
        if (now != static_cast<std::time_t>(-1) && gmtime_r(&now, &utc)) {
            std::ostringstream time;
            time << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
            return time.str();
        }
    } catch (...) {
    }
    return {};
}

llm::CompletionRequest makeTurnRequest(const llm::CompletionRequest &base,
                                       const llm::Conversation &history,
                                       const SearchTurnPolicy &policy, const std::string &turn_time,
                                       bool finalizing,
                                       const core::CancellationToken *cancellation) {
    auto request = base;
    llm::setAvailableTools(request.conversation, policy.availableTools(finalizing));
    appendToolInstructions(request.conversation, request.conversation.tools);
    appendTurnInstructions(request.conversation, policy.enabled(), turn_time, policy.remaining(),
                           finalizing);
    llm::appendConversation(request.conversation, history);
    request.cancellation = cancellation;
    return request;
}

} /* namespace octopus::chat */
