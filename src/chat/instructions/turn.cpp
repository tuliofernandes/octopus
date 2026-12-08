#include "octopus/chat/instructions.hpp"
#include "octopus/llm/context.hpp"

namespace octopus::chat {

void appendTurnInstructions(llm::Conversation &conversation, bool has_search,
                            const std::string &turn_time, std::size_t remaining_searches,
                            bool finalizing) {
    if (has_search) {
        llm::insertDeveloperInstruction(
            conversation,
            "Trusted turn context: current UTC=" +
                (turn_time.empty() ? std::string("time unavailable") : turn_time) +
                "; web.search remaining=" + std::to_string(remaining_searches) +
                ". Reuse relevant evidence, but old retrieval times do not confirm today's "
                "events. If web search is unavailable, end this turn explaining the limitation, "
                "make no further tool calls, and do not retry or substitute shell/curl network "
                "requests." +
                (finalizing ? " The local tool budget for this turn is exhausted. Do not "
                              "call tools. Answer the user's request from the available tool "
                              "results and history; cite supporting URLs, identify missing "
                              "evidence, and do not invent facts."
                            : ""));
    }
    if (finalizing && !has_search) {
        llm::insertDeveloperInstruction(
            conversation,
            "The local tool budget for this turn is exhausted. Do not call tools. "
            "Answer the user's request from the available tool results and history; "
            "cite supporting URLs, identify missing evidence, and do not invent facts.");
    }
}

} /* namespace octopus::chat */
