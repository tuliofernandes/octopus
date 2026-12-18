#include "octopus/tool/security.hpp"

#include "octopus/tool/tool.hpp"

#include <algorithm>
#include <regex>
#include <set>

namespace octopus::tool {

bool validPermissions(const std::vector<std::string> &permissions) {
    static const std::regex pattern("[a-z][a-z0-9_]*(\\.[a-z][a-z0-9_]*)+");
    std::set<std::string> unique;
    for (const auto &permission : permissions) {
        if (!std::regex_match(permission, pattern) || !unique.insert(permission).second)
            return false;
    }
    return true;
}

AuthorizationDecision
CapabilitySecurityPolicy::authorize(const Definition &definition, const Call &call,
                                    const core::CancellationToken *cancellation) const {
    if (cancellation && cancellation->isCancellationRequested())
        return {ApprovalDecision::Cancel, {}};
    if (!validPermissions(definition.permissions))
        return {ApprovalDecision::Deny, "Invalid permission declaration"};
    for (const auto &permission : definition.permissions) {
        if (permission != "process.exec" && permission != "network.search")
            return {ApprovalDecision::Deny, "Unknown permission: " + permission};
    }
    if (std::find(definition.permissions.begin(), definition.permissions.end(), "process.exec") ==
        definition.permissions.end())
        return {ApprovalDecision::Allow, {}};
    const auto decision = requester_.request(
        {call.identity, definition.permissions, call.arguments, call.id}, cancellation);
    if (cancellation && cancellation->isCancellationRequested())
        return {ApprovalDecision::Cancel, {}};
    if (decision == ApprovalDecision::Allow)
        return {decision, {}};
    if (decision == ApprovalDecision::Cancel)
        return {decision, {}};
    return {ApprovalDecision::Deny, "Approval declined or unavailable"};
}

} /* namespace octopus::tool */
