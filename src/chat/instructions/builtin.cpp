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
    return std::string(
               "Answer the user's request directly. If you are unsure, say so. "
               "Keep the final answer brief: include only requested facts and essential columns, "
               "rather than reproducing the full command output. "
               "For process rankings, default to a compact table of PID, process name, CPU% and "
               "memory%; "
               "use other columns if the user requests them. "
               "For every request, assess whether any available tool is needed to fulfill it. "
               "Use tools when you need to retrieve information, verify facts about the "
               "environment, "
               "or carry out requested actions; the user does not need to mention tools "
               "explicitly. "
               "When you can answer adequately without tools, respond directly. "
               "Make this assessment internally without narrating it. "
               "For facts about this computer, inspect local files and interfaces with available "
               "tools. "
               "Use local system evidence, not external network services, for local machine state. "
               "A local IP means an address of a local network interface: inspect interfaces with "
               "a local utility such as ip addr. A public-IP lookup service answers a different "
               "question. "
               "Prefer a single focused command that obtains the information needed. "
               "Follow each tool's input contract exactly and use its examples to format calls. ") +
           osExecGuidance();
}

void appendBuiltinInstructions(llm::Conversation &conversation,
                               const std::optional<std::string> &host_os) {
    conversation.messages.push_back({llm::Role::System, builtinSystemInstruction(host_os)});
    auto developer = builtinDeveloperInstruction();
    appendWebSearchGuidance(developer);
    conversation.messages.push_back({llm::Role::Developer, std::move(developer)});
}

} /* namespace octopus::chat */
