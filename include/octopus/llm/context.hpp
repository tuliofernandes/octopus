#pragma once

#include "octopus/llm/types.hpp"

namespace octopus::llm {

void appendUserInput(Conversation &, std::string text);
void appendAssistantResponse(Conversation &, std::string text, std::vector<tool::Call> calls = {});
std::string appendToolResult(Conversation &, const tool::Result &);
void appendConversation(Conversation &destination, const Conversation &source);
void insertDeveloperInstruction(Conversation &, std::string text);
void discardLastMessage(Conversation &);

} /* namespace octopus::llm */
