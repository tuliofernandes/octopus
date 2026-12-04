#include "conformance.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>

namespace octopus::test {

namespace {

struct Deny final : tool::SecurityPolicy {
    tool::AuthorizationDecision authorize(const tool::Definition &, const tool::Call &,
                                          const core::CancellationToken *) const override {
        return {tool::ApprovalDecision::Deny, "conformance denial"};
    }
};

struct Cancelled final : core::CancellationToken {
    bool isCancellationRequested() const noexcept override { return true; }
};

std::string nextId() {
    static std::atomic<unsigned long long> sequence{0};
    return "conformance-" + std::to_string(sequence.fetch_add(1));
}

void checkResult(const tool::Result &result, const tool::Call &call, tool::Status expected) {
    REQUIRE(result.call_id == call.id);
    REQUIRE(result.status == expected);
    if (expected == tool::Status::Success) {
        CHECK(result.output.has_value());
        CHECK_FALSE(result.error);
    } else {
        REQUIRE(result.error);
        CHECK_FALSE(result.error->code.empty());
        CHECK_FALSE(result.error->message.empty());
    }
}

} /* namespace */

void checkConformance(const std::filesystem::path &root, const std::string &identity,
                      const std::vector<Scenario> &scenarios) {
    INFO("tool: " << identity);
    REQUIRE_FALSE(scenarios.empty());
    tool::Registry registry;
    tool::loadTools(registry, root);
    REQUIRE(registry.find(identity));
    tool::AllowAllSecurityPolicy allow;
    tool::Executor executor(registry, allow);
    const Scenario *valid = nullptr;
    bool invalid = false;
    for (const auto &scenario : scenarios) {
        INFO("scenario: " << scenario.name);
        REQUIRE_FALSE(scenario.name.empty());
        tool::Call call{nextId(), identity, scenario.arguments};
        const auto result = executor.execute(call);
        checkResult(result, call, scenario.expected_status);
        if (scenario.verify)
            scenario.verify(result);
        if (!valid && (scenario.expected_status == tool::Status::Success ||
                       scenario.expected_status == tool::Status::Failure ||
                       scenario.expected_status == tool::Status::Cancelled))
            valid = &scenario;
        invalid |= scenario.expected_status == tool::Status::InvalidArguments;
    }
    REQUIRE(invalid);
    REQUIRE(valid);
    const Deny deny;
    const Cancelled cancelled;
    tool::Call call{nextId(), identity, valid->arguments};
    const auto denied = tool::Executor(registry, deny).execute(call);
    checkResult(denied, call, tool::Status::Denied);
    CHECK(denied.error->code == "permission_denied");
    CHECK_FALSE(denied.output);
    CHECK_FALSE(denied.duration);
    call.id = nextId();
    const auto stopped = executor.execute(call, &cancelled);
    checkResult(stopped, call, tool::Status::Cancelled);
    CHECK(stopped.error->code == "cancelled");
    CHECK_FALSE(stopped.output);
    CHECK_FALSE(stopped.duration);
}

} /* namespace octopus::test */
