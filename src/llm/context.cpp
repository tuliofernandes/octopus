#include "octopus/llm/context.hpp"

#include <algorithm>
#include <stdexcept>

namespace octopus::llm {

void setAvailableTools(Conversation &conversation, std::vector<tool::Definition> catalog) {
    conversation.tools = std::move(catalog);
}

void appendUserInput(Conversation &conversation, std::string text) {
    conversation.messages.push_back({Role::User, std::move(text)});
}

void appendAssistantResponse(Conversation &conversation, std::string text,
                             std::vector<tool::Call> calls) {
    conversation.messages.push_back({Role::Assistant, std::move(text), std::move(calls), {}});
}

std::string appendToolResult(Conversation &conversation, const tool::Result &result,
                             std::size_t max_history_bytes) {
    auto encoded =
        tool::resultPayload(result).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (max_history_bytes && nlohmann::json(encoded).dump().size() > max_history_bytes) {
        auto metadata = result;
        metadata.output.reset();
        if (metadata.error)
            metadata.error->details.reset();
        auto payload = tool::resultPayload(metadata);
        if (metadata.error)
            payload["error"]["message"] = "Tool output exceeded the history limit.";
        encoded = payload.dump();
    }
    conversation.messages.push_back({Role::Tool, encoded, {}, result.call_id});
    return encoded;
}

void appendConversation(Conversation &destination, const Conversation &source) {
    if (&destination == &source) {
        const auto copy = source.messages;
        destination.messages.insert(destination.messages.end(), copy.begin(), copy.end());
    } else {
        destination.messages.insert(destination.messages.end(), source.messages.begin(),
                                    source.messages.end());
    }
}

void insertDeveloperInstruction(Conversation &conversation, std::string text) {
    auto &messages = conversation.messages;
    const auto position = std::find_if(messages.begin(), messages.end(), [](const auto &message) {
        return message.role != Role::System && message.role != Role::Developer;
    });
    messages.insert(position, {Role::Developer, std::move(text)});
}

void discardLastMessage(Conversation &conversation) {
    if (conversation.messages.empty())
        throw std::out_of_range("cannot discard message from empty conversation");
    conversation.messages.pop_back();
}

} /* namespace octopus::llm */
