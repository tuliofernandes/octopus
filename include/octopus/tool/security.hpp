#pragma once

#include "octopus/core/cancellation.hpp"

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace octopus::tool {

struct Definition;
struct Call;

enum class ApprovalDecision { Deny, Allow, Cancel };

struct ApprovalRequest {
    /**
     * All values are borrowed for the synchronous request only.
     */
    const std::string &identity;
    const std::vector<std::string> &permissions;
    const nlohmann::json &arguments;
    std::string_view call_id{};
    std::string_view working_directory{};
};

class ApprovalRequester {
  public:
    virtual ~ApprovalRequester() = default;
    virtual ApprovalDecision request(const ApprovalRequest &request,
                                     const core::CancellationToken *cancellation) const = 0;
};

struct AuthorizationDecision {
    ApprovalDecision decision = ApprovalDecision::Deny;
    std::string reason;
};

class SecurityPolicy {
  public:
    virtual ~SecurityPolicy() = default;
    virtual AuthorizationDecision authorize(const Definition &, const Call &,
                                            const core::CancellationToken *) const = 0;
};

class AllowAllSecurityPolicy final : public SecurityPolicy {
  public:
    AuthorizationDecision authorize(const Definition &, const Call &,
                                    const core::CancellationToken *) const override {
        return {ApprovalDecision::Allow, {}};
    }
};

/**
 * Validates declaration syntax and uniqueness, not the meaning of capabilities.
 */
bool validPermissions(const std::vector<std::string> &permissions);

class CapabilitySecurityPolicy final : public SecurityPolicy {
  public:
    explicit CapabilitySecurityPolicy(const ApprovalRequester &requester) : requester_(requester) {}

    AuthorizationDecision authorize(const Definition &, const Call &,
                                    const core::CancellationToken *) const override;

  private:
    const ApprovalRequester &requester_;
};

} /* namespace octopus::tool */
