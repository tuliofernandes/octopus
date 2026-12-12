#pragma once

#include "octopus/chat/runtime.hpp"

#include <cstddef>

namespace octopus::test {

inline bool matchesPermissionResult(const llm::Conversation &history, const llm::Message &message,
                                    const std::string &identity, const nlohmann::json &arguments,
                                    bool allow) {
    if (message.role != llm::Role::Tool || message.tool_call_id.empty())
        return false;
    const auto payload = nlohmann::json::parse(message.content, nullptr, false);
    if (!payload.is_object())
        return false;
    const bool status = allow ? payload.value("status", "") == "success" &&
                                    payload.contains("output") && payload["output"].is_object() &&
                                    payload["output"].value("exit_code", -1) == 0
                              : payload.value("status", "") == "denied" &&
                                    payload.contains("error") && payload["error"].is_object() &&
                                    payload["error"].value("code", "") == "permission_denied";
    if (!status)
        return false;
    for (const auto &entry : history.messages)
        if (entry.role == llm::Role::Assistant)
            for (const auto &call : entry.tool_calls)
                if (call.id == message.tool_call_id && call.identity == identity &&
                    call.arguments == arguments)
                    return true;
    return false;
}

inline bool permissionProbePassed(bool allow, chat::TurnStatus status, bool correlated,
                                  bool included, unsigned requests, unsigned executions,
                                  std::size_t generations_at_request, std::size_t generations) {
    const bool observed = correlated && (!allow || included);
    return status == (allow ? chat::TurnStatus::Completed : chat::TurnStatus::Denied) && observed &&
           requests == 1 && executions == (allow ? 1u : 0u) &&
           (allow || generations == generations_at_request);
}

} /* namespace octopus::test */
