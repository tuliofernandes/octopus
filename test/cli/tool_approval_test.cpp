#include "octopus/cli/tool_approval.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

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

TEST_CASE("approval presents the complete shell command in a readable prompt") {
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const nlohmann::json arguments = {{"command", "printf '%s' 'hello world'"}};
    CHECK(formatApprovalRequest({identity, permissions, arguments}) ==
          "Allow os.exec tool call to run the following system command?\n"
          "$ printf '%s' 'hello world'\n[y/N]: ");
    TerminalCapabilities caps{true, true, true, true, true, true, 80};
    caps.terminal_foreground = TerminalRgb{240, 200, 160};
    caps.terminal_background = TerminalRgb{0, 0, 0};
    caps.response_background = TerminalRgb{40, 40, 40};
    caps.truecolor = true;
    const auto styled = formatApprovalRequest({identity, permissions, arguments}, caps);
    CHECK(styled == "\x1b[48;2;40;40;40m\x1b[38;2;140;120;100mAllow "
                    "\x1b[36mos.exec\x1b[0m\x1b[48;2;40;40;40m\x1b[38;2;140;120;100m"
                    " tool call to run the following system command?\x1b[K\x1b[0m\n"
                    "\x1b[48;2;40;40;40m\x1b[38;2;140;120;100m"
                    "$ printf '%s' 'hello world'\x1b[K\x1b[0m\n"
                    "\x1b[48;2;40;40;40m\x1b[38;2;140;120;100m[y/N]: \x1b[K\x1b[0m");
}

TEST_CASE("approval presents other tools without describing them as shell commands") {
    const std::string identity = "example.read";
    const std::vector<std::string> permissions{"example.read"};
    const nlohmann::json arguments = {{"path", "a\nb"}};
    CHECK(formatApprovalRequest({identity, permissions, arguments}) ==
          "Allow tool \"example.read\" to run with these arguments?\n"
          "{\"path\":\"a\\nb\"}\n[y/N]: ");
    TerminalCapabilities caps{true, true, true, true, true, true, std::nullopt};
    caps.terminal_foreground = TerminalRgb{240, 200, 160};
    caps.response_background = TerminalRgb{40, 40, 40};
    caps.truecolor = true;
    const auto styled = formatApprovalRequest({identity, permissions, arguments}, caps);
    CHECK(styled.find("\x1b[48;2;40;40;40m\x1b[38;2;140;120;100mAllow tool") == 0);
    CHECK(styled.find("\x1b[48;2;40;40;40m\x1b[38;2;140;120;100m{\"path\"") != std::string::npos);
    CHECK(styled.find("\x1b[48;2;40;40;40m\x1b[38;2;140;120;100m[y/N]: ") != std::string::npos);
}

TEST_CASE("approval wraps long commands without losing background or content") {
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const nlohmann::json arguments = {{"command", "abcdefghijk"}};
    TerminalCapabilities caps{true, true, true, true, true, true, 8};
    caps.response_background = TerminalRgb{40, 40, 40};
    caps.truecolor = true;
    const auto rendered = formatApprovalRequest({identity, permissions, arguments}, caps);
    CHECK(rendered.find("$ abcde\x1b[K\x1b[0m\n\x1b[48;2;40;40;40m") != std::string::npos);
    CHECK(rendered.find("fghijk\x1b[K\x1b[0m") != std::string::npos);
}

TEST_CASE("approval displays complete escaped arguments") {
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const std::string command = std::string(5000, 'x') + "\\n\x1b[31m\nend\x7f\xc2\x9b\xe2\x80\xae";
    const nlohmann::json arguments = {{"command", command}};
    auto rendered = formatApprovalRequest({identity, permissions, arguments});
    CHECK(rendered.find(std::string(5000, 'x')) != std::string::npos);
    CHECK(rendered.find("\\u001b") != std::string::npos);
    CHECK(rendered.find("\\nend") != std::string::npos);
    CHECK(rendered.find('\x1b') == std::string::npos);
    CHECK(rendered.find("\\u007f") != std::string::npos);
    CHECK(rendered.find('\x7f') == std::string::npos);
    CHECK(rendered.find("\\\\n") != std::string::npos);
    CHECK(rendered.find("\\u009b") != std::string::npos);
    CHECK(rendered.find("\\u202e") != std::string::npos);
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

TEST_CASE("approval displays a long command when terminal descriptors share flags",
          "[approval][pty]") {
    bool no_color = false;
    bool dumb_terminal = false;
    bool deny = false;
    bool second_request = false;
    SECTION("color terminal") {}
    SECTION("NO_COLOR") { no_color = true; }
    SECTION("dumb terminal") { dumb_terminal = true; }
    SECTION("denied request leaves a blank line before next prompt") { deny = true; }
    SECTION("consecutive requests open a fresh response window") { second_request = true; }

    struct Terminal {
        int master = -1;
        int slave = -1;
        pid_t child = -1;

        ~Terminal() {
            if (child > 0) {
                kill(child, SIGKILL);
                while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
                }
            }
            if (slave >= 0)
                close(slave);
            if (master >= 0)
                close(master);
        }
    } terminal;

    terminal.master = posix_openpt(O_RDWR | O_NOCTTY);
    REQUIRE(terminal.master >= 0);
    REQUIRE(grantpt(terminal.master) == 0);
    REQUIRE(unlockpt(terminal.master) == 0);
    const char *name = ptsname(terminal.master);
    REQUIRE(name != nullptr);
    terminal.slave = open(name, O_RDWR | O_NOCTTY);
    REQUIRE(terminal.slave >= 0);
    const std::string command(100000, 'x');
    const std::string identity = "os.exec";
    const std::vector<std::string> permissions{"process.exec"};
    const nlohmann::json arguments = {{"command", command}};
    const auto capabilities = makeTerminalCapabilities(
        true, true, dumb_terminal ? "dumb" : "xterm",
        no_color ? std::optional<std::string_view>{"1"} : std::nullopt, false, std::nullopt);
    const auto expected = "user message\n\n" +
                          formatApprovalRequest({identity, permissions, arguments}, capabilities);
    std::cout.flush();
    std::cerr.flush();
    terminal.child = fork();
    REQUIRE(terminal.child >= 0);
    if (terminal.child == 0) {
        close(terminal.master);
        if (dup2(terminal.slave, STDIN_FILENO) < 0 || dup2(terminal.slave, STDOUT_FILENO) < 0)
            _exit(2);
        close(terminal.slave);
        if (setenv("TERM", dumb_terminal ? "dumb" : "xterm", 1) != 0 ||
            (no_color ? setenv("NO_COLOR", "1", 1) : unsetenv("NO_COLOR")) != 0 ||
            unsetenv("COLORTERM") != 0 || unsetenv("COLORFGBG") != 0)
            _exit(2);
        const int before = fcntl(STDIN_FILENO, F_GETFL);
        const auto capabilities = detectTerminalCapabilities(std::cin, std::cout);
        TranscriptRenderer renderer(std::cout, capabilities);
        TerminalApprovalRequester requester(std::cin, std::cout, renderer, true, false,
                                            capabilities);
        std::cout << "user message\n" << std::flush;
        const auto decision = requester.request({identity, permissions, arguments}, nullptr);
        if (deny)
            std::cout << "> " << std::flush;
        if (second_request) {
            const std::string next_identity = "example.read";
            const std::vector<std::string> next_permissions{"example.read"};
            const nlohmann::json next_arguments{{"label", "second fixture"}};
            if (requester.request({next_identity, next_permissions, next_arguments}, nullptr) !=
                tool::ApprovalDecision::Allow)
                _exit(3);
        }
        const int after_in = fcntl(STDIN_FILENO, F_GETFL);
        const int after_out = fcntl(STDOUT_FILENO, F_GETFL);
        _exit(decision == (deny ? tool::ApprovalDecision::Deny : tool::ApprovalDecision::Allow) &&
                      before >= 0 && before == after_in && before == after_out && std::cout.good()
                  ? 0
                  : 3);
    }
    close(terminal.slave);
    terminal.slave = -1;
    /**
     * Let a long write encounter PTY backpressure before draining it.
     */
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    std::string received;
    const auto prompt_end = expected.substr(expected.find("[y/N]: "));
    while (received.find(prompt_end) == std::string::npos &&
           std::chrono::steady_clock::now() < deadline) {
        pollfd descriptor{terminal.master, POLLIN, 0};
        const int ready = poll(&descriptor, 1, 100);
        if (ready < 0 && errno == EINTR)
            continue;
        REQUIRE(ready >= 0);
        if (!ready)
            continue;
        char buffer[4096];
        const ssize_t size = read(terminal.master, buffer, sizeof(buffer));
        if (size <= 0)
            break;
        received.append(buffer, static_cast<std::size_t>(size));
    }
    /**
     * The terminal translates line feeds to CRLF.
     */
    std::string normalized;
    for (char ch : received)
        if (ch != '\r')
            normalized += ch;
    REQUIRE(normalized.size() >= expected.size());
    REQUIRE(normalized.compare(0, expected.size(), expected) == 0);
    const std::string_view reply = second_request ? "y\nordinary text\n" : (deny ? "n\n" : "y\n");
    REQUIRE(write(terminal.master, reply.data(), reply.size()) ==
            static_cast<ssize_t>(reply.size()));
    if (deny) {
        std::string after;
        while (after.find("> ") == std::string::npos &&
               std::chrono::steady_clock::now() < deadline) {
            pollfd descriptor{terminal.master, POLLIN, 0};
            const int ready = poll(&descriptor, 1, 100);
            if (ready <= 0)
                continue;
            char buffer[256];
            const auto size = read(terminal.master, buffer, sizeof(buffer));
            if (size <= 0)
                break;
            after.append(buffer, static_cast<std::size_t>(size));
        }
        const auto echoed = after.find("n\r\n");
        REQUIRE(echoed != std::string::npos);
        CHECK(after.find("\r\n> ", echoed + 3) != std::string::npos);
    }
    if (second_request) {
        std::string next;
        while (next.find(prompt_end) == std::string::npos &&
               std::chrono::steady_clock::now() < deadline) {
            pollfd descriptor{terminal.master, POLLIN, 0};
            const int ready = poll(&descriptor, 1, 100);
            if (ready <= 0)
                continue;
            char buffer[256];
            const auto size = read(terminal.master, buffer, sizeof(buffer));
            if (size <= 0)
                break;
            next.append(buffer, static_cast<std::size_t>(size));
        }
        REQUIRE(next.find("second fixture") != std::string::npos);
        REQUIRE(next.find(prompt_end) != std::string::npos);
        REQUIRE(write(terminal.master, "y\n", 2) == 2);
    }
    int status = 0;
    pid_t waited = 0;
    while (std::chrono::steady_clock::now() < deadline &&
           (waited = waitpid(terminal.child, &status, WNOHANG)) == 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(waited == terminal.child);
    terminal.child = -1;
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
}
