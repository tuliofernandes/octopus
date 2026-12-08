#pragma once

#include "octopus/llm/types.hpp"
#include "search_turn_policy.hpp"

#include <functional>

namespace octopus::chat {

std::string turnTime(const std::function<std::string()> &clock);
llm::CompletionRequest makeTurnRequest(const llm::CompletionRequest &base,
                                       const llm::Conversation &history,
                                       const SearchTurnPolicy &policy, const std::string &turn_time,
                                       bool finalizing,
                                       const core::CancellationToken *cancellation);

} /* namespace octopus::chat */
