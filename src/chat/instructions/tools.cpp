#include "octopus/chat/instructions.hpp"
#include "octopus/llm/context.hpp"

namespace octopus::chat {

void appendToolInstructions(llm::Conversation &conversation,
                            const std::vector<tool::Definition> &catalog) {
    for (const auto &definition : catalog) {
        if (!definition.guidance.empty())
            llm::insertDeveloperInstruction(conversation, "Tool guidance for " +
                                                              definition.identity() + ":\n" +
                                                              definition.guidance);
    }
}

} /* namespace octopus::chat */
