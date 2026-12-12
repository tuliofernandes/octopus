#pragma once

#include "octopus/tool/tool.hpp"

namespace octopus::test {

class ProbePolicy final : public tool::SecurityPolicy {
  public:
    explicit ProbePolicy(const tool::ApprovalRequester &requester) : capabilities_(requester) {}

    void expect(std::string identity, nlohmann::json arguments) {
        expected_ = tool::Call{"", std::move(identity), std::move(arguments)};
    }

    void expectNone() { expected_.reset(); }

    tool::AuthorizationDecision authorize(const tool::Definition &definition,
                                          const tool::Call &call,
                                          const core::CancellationToken *cancel) const override {
        if (!expected_ || expected_->identity != call.identity ||
            expected_->arguments != call.arguments)
            return {tool::ApprovalDecision::Deny, "Call outside the probe scenario"};
        expected_.reset();
        return capabilities_.authorize(definition, call, cancel);
    }

  private:
    tool::CapabilitySecurityPolicy capabilities_;
    mutable std::optional<tool::Call> expected_;
};

} /* namespace octopus::test */
