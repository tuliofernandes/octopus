#pragma once

#include "octopus/llm/types.hpp"

namespace octopus::llm {

/**
 * Replace the catalog advertised to the model, without executing tools or
 * granting permissions. Model integrations render these definitions.
 */
void setAvailableTools(Conversation &, std::vector<tool::Definition> catalog);
void appendUserInput(Conversation &, std::string text);
void appendAssistantResponse(Conversation &, std::string text, std::vector<tool::Call> calls = {});
std::string appendToolResult(Conversation &, const tool::Result &);
void appendConversation(Conversation &destination, const Conversation &source);
void insertDeveloperInstruction(Conversation &, std::string text);
void discardLastMessage(Conversation &);

} /* namespace octopus::llm */
