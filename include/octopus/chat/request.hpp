#pragma once

#include "octopus/llm/types.hpp"

#include <optional>
#include <string>

namespace octopus::chat {

llm::GenerationOptions conversationGeneration(int max_tokens = 4096, bool quiet = true);
std::optional<std::string> hostOperatingSystem();

/**
 * Build a request with built-in instructions followed by the conversation's
 * messages. The advertised tool catalog is assigned by the turn policy.
 */
llm::CompletionRequest makeConversationRequest(llm::GenerationOptions generation,
                                               const llm::Conversation &history,
                                               const std::optional<std::string> &host_os);

} /* namespace octopus::chat */
