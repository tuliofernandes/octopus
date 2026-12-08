#pragma once

#include "octopus/llm/types.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace octopus::chat {

/**
 * General instructions form the base; catalog guidance and turn policy are
 * composed per request before conversation history.
 */
std::string builtinSystemInstruction(const std::optional<std::string> &host_os);
std::string builtinDeveloperInstruction();
void appendBuiltinInstructions(llm::Conversation &, const std::optional<std::string> &host_os);
void appendToolInstructions(llm::Conversation &, const std::vector<tool::Definition> &);
void appendTurnInstructions(llm::Conversation &, bool has_search, const std::string &turn_time,
                            std::size_t remaining_searches, bool finalizing);

} /* namespace octopus::chat */
