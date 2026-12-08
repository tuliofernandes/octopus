#pragma once

#include "octopus/llm/types.hpp"

#include <cstddef>
#include <optional>
#include <string>

namespace octopus::chat {

/* Builtins and web guidance form the shared system/developer base; turn
 * instructions are ephemeral and inserted before conversation history. */
std::string builtinSystemInstruction(const std::optional<std::string> &host_os);
std::string builtinDeveloperInstruction();
std::string webSearchGuidance();
std::string osExecGuidance();
void appendBuiltinInstructions(llm::Conversation &, const std::optional<std::string> &host_os);
void appendWebSearchGuidance(std::string &developer_instruction);
void appendTurnInstructions(llm::Conversation &, bool has_search, const std::string &turn_time,
                            std::size_t remaining_searches, bool finalizing);

} /* namespace octopus::chat */
