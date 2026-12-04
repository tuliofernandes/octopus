#include "octopus/cli/tool_approval.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sstream>

using namespace octopus;

TEST_CASE("approval rejects redirected input without consuming it") {
    std::istringstream in("yes\nnext message\n");
    std::ostringstream out;
    TranscriptRenderer renderer(out, {});
    TerminalApprovalRequester requester(in, out, renderer, true);
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const nlohmann::json arguments = {{"command", "id"}};
    CHECK(requester.request({identity, permissions, arguments}, nullptr) ==
          tool::ApprovalDecision::Deny);
    std::string next;
    std::getline(in, next);
    CHECK(next == "yes");
    CHECK(out.str().empty());
}

TEST_CASE("approval bridge denies when detached and forwards only while attached") {
    ApprovalBridge bridge;
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const nlohmann::json arguments = {{"command", "id"}};
    const tool::ApprovalRequest request{identity, permissions, arguments};
    CHECK(bridge.request(request, nullptr) == tool::ApprovalDecision::Deny);
    {
        auto guard =
            bridge.attach([](const auto &, const auto *) { return tool::ApprovalDecision::Allow; });
        CHECK(bridge.request(request, nullptr) == tool::ApprovalDecision::Allow);
    }
    CHECK(bridge.request(request, nullptr) == tool::ApprovalDecision::Deny);
}

TEST_CASE("approval displays complete escaped arguments") {
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const std::string command = std::string(5000, 'x') + "\x1b[31m\nend\x7f";
    const nlohmann::json arguments = {{"command", command}};
    auto rendered = formatApprovalRequest({identity, permissions, arguments});
    CHECK(rendered.find(std::string(5000, 'x')) != std::string::npos);
    CHECK(rendered.find("\\u001b") != std::string::npos);
    CHECK(rendered.find("\\nend") != std::string::npos);
    CHECK(rendered.find('\x1b') == std::string::npos);
    CHECK(rendered.find("\\u007f") != std::string::npos);
    CHECK(rendered.find('\x7f') == std::string::npos);
}

TEST_CASE("approval refuses invalid UTF-8 rather than changing visible arguments") {
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const nlohmann::json arguments = {{"command", std::string("\xff", 1)}};
    CHECK_THROWS(formatApprovalRequest({identity, permissions, arguments}));
}

TEST_CASE("a cancelled request never invokes the approval callback") {
    struct Cancelled : core::CancellationToken {
        bool isCancellationRequested() const noexcept override { return true; }
    } token;

    ApprovalBridge bridge;
    bool invoked = false;
    auto guard = bridge.attach([&](const auto &, const auto *) {
        invoked = true;
        return tool::ApprovalDecision::Allow;
    });
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const nlohmann::json arguments = {{"command", "id"}};
    CHECK(bridge.request({identity, permissions, arguments}, &token) ==
          tool::ApprovalDecision::Cancel);
    CHECK_FALSE(invoked);
}
