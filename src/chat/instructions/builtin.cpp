#include "octopus/chat/instructions.hpp"

namespace octopus::chat {

std::string builtinSystemInstruction(const std::optional<std::string> &host_os) {
    std::string prompt = "You are Octopus, an AI agent for UNIX.";
    if (host_os)
        prompt += " The local operating system is " + *host_os + ".";
    prompt += " Tools execute locally on this computer.";
    return prompt;
}

std::string builtinDeveloperInstruction() {
    return "Answer the user's request directly. If you are unsure, say so. "
           "Write a satisfactory, but concise answer, avoiding high information density, "
           "prioritizing ease and clarity for the user's reading experience. "
           "Keep the final answer brief: include only requested facts and essential columns, "
           "rather than reproducing the full command output. "
           "For every request, assess whether any available tool is needed to fulfill it. "
           "Use tools when you need to retrieve information, verify facts about the environment, "
           "or carry out requested actions; the user does not need to mention tools explicitly. "
           "When the conversation already answers the request, respond directly. "
           "Acknowledge a choice the user stated or recall it from the conversation without "
           "calling tools. "
           "Make this assessment internally without narrating it. "
           "For facts about this computer, inspect local files and interfaces with available "
           "tools. "
           "Use local system evidence, not external network services, for local machine state. "
           "A local IP means an address of a local network interface: inspect interfaces with "
           "a local utility such as ip addr. A public-IP lookup service answers a different "
           "question. "
           "Follow each tool's input contract exactly and use its examples to format calls. "
           "Once you have enough information, answer the user.";
}

void appendBuiltinInstructions(llm::Conversation &conversation,
                               const std::optional<std::string> &host_os) {
    conversation.messages.push_back({llm::Role::System, builtinSystemInstruction(host_os)});
    conversation.messages.push_back({llm::Role::Developer, builtinDeveloperInstruction()});
}

} /* namespace octopus::chat */
