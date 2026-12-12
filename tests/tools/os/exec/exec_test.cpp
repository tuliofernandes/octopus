#include "octopus/infra/os/process.hpp"
#include "octopus/tool/tool.hpp"
#include "tool/support/conformance.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace octopus::tool;

namespace {

std::string quote(const std::string &value) {
    std::string result = "'";
    for (const char ch : value)
        result += ch == '\'' ? "'\"'\"'" : std::string(1, ch);
    return result + "'";
}

std::string fixture(const std::vector<std::string> &args) {
    std::string command = "exec " + quote(PROCESS_FIXTURE);
    for (const auto &arg : args)
        command += " " + quote(arg);
    return command;
}

enum class ProcessState { Stopped, Running, Unavailable };

ProcessState processState(pid_t pid, const std::filesystem::path &proc_root = "/proc") {
    if (kill(pid, 0) == -1) {
        if (errno == ESRCH)
            return ProcessState::Stopped;
        if (errno != EPERM)
            return ProcessState::Unavailable;
    }

    std::ifstream stat(proc_root / std::to_string(pid) / "stat");
    std::string text;
    if (!std::getline(stat, text)) {
        if (kill(pid, 0) == -1 && errno == ESRCH)
            return ProcessState::Stopped;
        return ProcessState::Unavailable;
    }

    const auto end = text.rfind(')');
    if (end == std::string::npos || end + 2 >= text.size())
        return ProcessState::Unavailable;
    return text[end + 2] == 'Z' || text[end + 2] == 'X' ? ProcessState::Stopped
                                                        : ProcessState::Running;
}

std::optional<std::size_t> countFds(const std::filesystem::path &proc_root = "/proc") {
    std::error_code error;
    std::filesystem::directory_iterator current(proc_root / "self/fd", error), end;
    std::size_t count = 0;
    while (!error && current != end) {
        ++count;
        current.increment(error);
    }
    if (error)
        return std::nullopt;
    return count;
}

} /* namespace */

TEST_CASE("os.exec meets its tool contract", "[tool-conformance][os.exec]") {
    octopus::test::checkConformance(
        TOOL_RESOURCE_ROOT, "os.exec",
        {{"successful command",
          {{"command", "printf octopus-conformance"}},
          Status::Success,
          [](const Result &result) {
              REQUIRE(result.output);
              CHECK(result.output->at("exit_code") == 0);
              CHECK(result.output->at("stdout") == "octopus-conformance");
              CHECK(result.output->at("stderr") == "");
          }},
         {"missing command", nlohmann::json::object(), Status::InvalidArguments},
         {"nonzero exit", {{"command", "exit 7"}}, Status::Failure, [](const Result &result) {
              REQUIRE(result.output);
              REQUIRE(result.error);
              CHECK(result.output->at("exit_code") == 7);
              CHECK(result.error->code == "os.exec.nonzero_exit");
          }}});
}

TEST_CASE("os.exec preserves shell quoting separate streams and nonzero exit") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    auto result =
        Executor(registry, policy)
            .execute({"process", "os.exec", {{"command", fixture({"argv", "a b; $HOME", ""})}}});
    REQUIRE(result.status == Status::Failure);
    CHECK(result.output->at("stdout") == "[a b; $HOME][]");
    CHECK(result.output->at("stderr") == "diagnostic");
    CHECK(result.output->at("exit_code") == 2);
    CHECK(result.output->at("signal").is_null());
}

TEST_CASE("os.exec observes EOF signals missing commands and rejects NUL") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto invoke = [&](const std::string &mode) {
        return executor.execute({"id", "os.exec", {{"command", fixture({mode})}}});
    };
    auto success = invoke("stdin");
    CHECK(success.status == Status::Success);
    CHECK(success.output->at("exit_code") == 0);
    auto signalled = invoke("signal");
    CHECK(signalled.status == Status::Failure);
    CHECK(signalled.output->at("exit_code").is_null());
    CHECK(signalled.output->at("signal") == SIGTERM);
    const auto missing =
        executor.execute({"id", "os.exec", {{"command", "/nonexistent/octopus-test"}}});
    CHECK(missing.status == Status::Failure);
    CHECK(missing.output->at("exit_code") == 127);
    CHECK_FALSE(missing.output->at("stderr").get<std::string>().empty());
    CHECK(executor.execute({"id", "os.exec", {{"command", std::string("x\0y", 3)}}}).status ==
          Status::InvalidArguments);
}

TEST_CASE("os.exec drains volume while retaining independent bounded prefixes") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto invoke = [&](std::vector<std::string> args) {
        return executor.execute({"id", "os.exec", {{"command", fixture(args)}}});
    };
    auto volume = invoke({"volume"});
    REQUIRE(volume.status == Status::Success);
    CHECK(volume.output->at("exit_code") == 0);
    for (const auto *stream : {"stdout", "stderr"}) {
        CHECK(volume.output->at(stream).get<std::string>().size() == 8192);
        CHECK(volume.output->at(std::string(stream) + "_truncated") == true);
    }
    auto exact = invoke({"bytes", "8192"});
    CHECK(exact.output->at("stdout_truncated") == false);
    auto extra = invoke({"bytes", "8193"});
    CHECK(extra.output->at("stdout_truncated") == true);
    auto lines = invoke({"lines", "201"});
    CHECK(lines.output->at("stdout").get<std::string>().size() == 400);
    CHECK(lines.output->at("stdout_truncated") == true);
    CHECK(invoke({"lines", "200"}).output->at("stdout_truncated") == false);
    auto invalid = invoke({"invalid"});
    CHECK_NOTHROW(invalid.output->dump());
    CHECK(invalid.output->at("stdout").get<std::string>().find("\xef\xbf\xbd") !=
          std::string::npos);
}

TEST_CASE("os.exec cancellation reaps the direct child even with closed streams") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    const auto ready =
        std::filesystem::temp_directory_path() / ("octopus-ready-" + std::to_string(getpid()));

    struct ReadyToken : octopus::core::CancellationToken {
        std::filesystem::path path;

        bool isCancellationRequested() const noexcept override {
            std::error_code error;
            return std::filesystem::exists(path, error);
        }
    } token;

    token.path = ready;
    for (const char *mode : {"wait", "closed"}) {
        std::filesystem::remove(ready);
        auto result = executor.execute(
            {"cancel", "os.exec", {{"command", fixture({mode, ready.string()})}}}, &token);
        REQUIRE(result.status == Status::Cancelled);
        CHECK(result.output->at("signal") == SIGKILL);
        CHECK_FALSE(result.output->at("stdout").get<std::string>().empty());
        std::ifstream input(ready);
        pid_t child = 0;
        input >> child;
        REQUIRE(child > 0);
        int status;
        CHECK(waitpid(child, &status, WNOHANG) == -1);
        CHECK(errno == ECHILD);
    }
    auto before = executor.execute({"before", "os.exec", {{"command", fixture({"wait"})}}}, &token);
    CHECK(before.status == Status::Cancelled);
    std::filesystem::remove(ready);
}

TEST_CASE("os.exec bounds final capture when a descendant holds stdout open") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    auto result = Executor(registry, policy)
                      .execute({"descendant", "os.exec", {{"command", fixture({"descendant"})}}});
    REQUIRE(result.status == Status::Success);
    const auto child =
        static_cast<pid_t>(std::stoi(result.output->at("stdout").get<std::string>()));

    struct Cleanup {
        pid_t child;

        ~Cleanup() {
            if (child > 0)
                kill(child, SIGKILL);
        }
    } cleanup{child};

    CHECK(result.output->at("capture_incomplete") == true);
    CHECK(result.output->at("exit_code") == 0);
}

TEST_CASE("os.exec policy denial and policy exceptions prevent process creation") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    const auto ready =
        std::filesystem::temp_directory_path() / ("octopus-denied-" + std::to_string(getpid()));

    struct Policy : SecurityPolicy {
        mutable nlohmann::json seen;
        bool fail = false;

        AuthorizationDecision authorize(const Definition &, const Call &call,
                                        const octopus::core::CancellationToken *) const override {
            seen = call.arguments;
            if (fail)
                throw std::runtime_error("policy failure");
            return {ApprovalDecision::Deny, "denied"};
        }
    } policy;

    Call call{"denied", "os.exec", {{"command", fixture({"wait", ready.string()})}}};
    CHECK(Executor(registry, policy).execute(call).status == Status::Denied);
    CHECK(policy.seen == call.arguments);
    CHECK_FALSE(std::filesystem::exists(ready));
    policy.fail = true;
    CHECK(Executor(registry, policy).execute(call).status == Status::Failure);
    CHECK_FALSE(std::filesystem::exists(ready));
}

TEST_CASE("os.exec bounds normalized UTF-8 and drains alternating streams") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto invoke = [&](const char *mode) {
        return executor.execute({"id", "os.exec", {{"command", fixture({mode})}}});
    };
    auto cut = invoke("utf-cut");
    CHECK(cut.output->at("stdout").get<std::string>() == std::string(8191, 'x'));
    CHECK(cut.output->at("stdout_truncated") == true);
    auto replacements = invoke("replacement-volume");
    CHECK_NOTHROW(replacements.output->dump());
    CHECK(replacements.output->at("stdout").get<std::string>().size() <= 8192);
    CHECK(replacements.output->at("stdout_truncated") == true);
    auto alternating = invoke("alternating");
    CHECK(alternating.output->at("exit_code") == 0);
    CHECK(alternating.output->at("stdout_truncated") == true);
    CHECK(alternating.output->at("stderr_truncated") == true);
}

TEST_CASE("os.exec inherits cwd environment and PATH without leaking descriptors or zombies") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    const char *previous = getenv("OCTOPUS_EXEC_TEST");
    const std::optional<std::string> saved =
        previous ? std::optional<std::string>(previous) : std::nullopt;

    struct Restore {
        std::optional<std::string> value;

        ~Restore() {
            if (value)
                setenv("OCTOPUS_EXEC_TEST", value->c_str(), 1);
            else
                unsetenv("OCTOPUS_EXEC_TEST");
        }
    } restore{saved};

    REQUIRE(setenv("OCTOPUS_EXEC_TEST", "inherited value", 1) == 0);
    auto context = executor.execute({"context", "os.exec", {{"command", fixture({"context"})}}});
    CHECK(context.output->at("stdout") == std::filesystem::current_path().string());
    CHECK(context.output->at("stderr") == "inherited value");
    CHECK(executor.execute({"path", "os.exec", {{"command", "printf literal"}}})
              .output->at("stdout") == "literal");
    CHECK(executor.execute({"127", "os.exec", {{"command", "exit 127"}}}).output->at("exit_code") ==
          127);
    CHECK(executor.execute({"permission", "os.exec", {{"command", "/dev/null"}}}).status ==
          Status::Failure);
    const auto before = countFds();
    for (int i = 0; i < 12; ++i) {
        auto result = executor.execute({"repeat", "os.exec", {{"command", fixture({"pid"})}}});
        REQUIRE(result.status == Status::Success);
        const auto child =
            static_cast<pid_t>(std::stoi(result.output->at("stdout").get<std::string>()));
        int status;
        CHECK(waitpid(child, &status, WNOHANG) == -1);
        CHECK(errno == ECHILD);
    }
    if (!before)
        SKIP("Descriptor counting requires readable procfs descriptors");
    CHECK(countFds() == before);
}

TEST_CASE("os.exec reports pipe acquisition failure without leaking resources") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    struct rlimit original;
    REQUIRE(getrlimit(RLIMIT_NOFILE, &original) == 0);

    struct RestoreLimit {
        struct rlimit original;

        ~RestoreLimit() { setrlimit(RLIMIT_NOFILE, &original); }
    } restore{original};

    auto limited = original;
    limited.rlim_cur = 3;
    REQUIRE(setrlimit(RLIMIT_NOFILE, &limited) == 0);
    auto failure =
        Executor(registry, policy).execute({"no-fds", "os.exec", {{"command", fixture({})}}});
    CHECK(failure.status == Status::Failure);
    CHECK(failure.error->code == "os.exec.process_error");
    CHECK(failure.error->details->find("pipe:") != std::string::npos);
}

TEST_CASE("os.exec normalizes auxiliary descriptors when standard streams are closed") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    for (int mask : {1, 2, 4, 7}) {
        const auto child = fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            for (int fd = 0; fd < 3; ++fd)
                if (mask & (1 << fd))
                    close(fd);
            try {
                const auto result =
                    Executor(registry, policy)
                        .execute(
                            {"closed", "os.exec", {{"command", fixture({"argv", "literal"})}}});
                _exit(result.status == Status::Failure &&
                              result.output->at("stdout") == "[literal]" &&
                              result.output->at("stderr") == "diagnostic"
                          ? 0
                          : 1);
            } catch (...) {
                _exit(2);
            }
        }
        int status = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited < 0 && errno == EINTR);
        REQUIRE(waited == child);
        REQUIRE(WIFEXITED(status));
        CHECK(WEXITSTATUS(status) == 0);
    }
}

TEST_CASE("os.exec cancellation terminates descendants in its process group") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    const auto ready =
        std::filesystem::temp_directory_path() / ("octopus-group-" + std::to_string(getpid()));
    std::filesystem::remove(ready);

    struct Ready : octopus::core::CancellationToken {
        std::filesystem::path path;

        bool isCancellationRequested() const noexcept override {
            std::error_code error;
            return std::filesystem::exists(path, error);
        }
    } token;

    token.path = ready;
    const auto result =
        Executor(registry, policy)
            .execute({"group",
                      "os.exec",
                      {{"command", fixture({"group", ready.string()}).substr(5) + "; :"}}},
                     &token);
    REQUIRE(result.status == Status::Cancelled);
    std::ifstream input(ready);
    pid_t direct = 0, descendant = 0;
    input >> direct >> descendant;
    std::filesystem::remove(ready);
    REQUIRE(direct > 0);
    REQUIRE(descendant > 0);

    struct Cleanup {
        pid_t pid;

        ~Cleanup() { kill(pid, SIGKILL); }
    } cleanup{descendant};

    int status;
    CHECK(waitpid(direct, &status, WNOHANG) == -1);
    CHECK(errno == ECHILD);
    CHECK(processState(direct) == ProcessState::Stopped);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    auto state = processState(descendant);
    while (state != ProcessState::Stopped && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
        state = processState(descendant);
    }
    if (state == ProcessState::Unavailable)
        SKIP("Cannot inspect a surviving descendant PID without readable procfs status");
    CHECK(state == ProcessState::Stopped);
}

TEST_CASE("Process observations distinguish unavailable procfs from a reaped child") {
    const std::filesystem::path unavailable = "/dev/null";
    CHECK_FALSE(countFds(unavailable));
    CHECK(processState(getpid(), unavailable) == ProcessState::Unavailable);
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
        _exit(0);
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    REQUIRE(waited == child);
    CHECK(processState(child, unavailable) == ProcessState::Stopped);
}

TEST_CASE("os.exec emits live output before cancellation") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;

    struct Token : octopus::core::CancellationToken {
        bool requested = false;

        bool isCancellationRequested() const noexcept override { return requested; }
    } token;

    struct Observer : ActivityObserver {
        Token &token;
        bool got_output = false;

        explicit Observer(Token &value) : token(value) {}

        void started(const ActivityStart &) override {}

        void updated(const ActivityStart &event, const ActivityDetail &detail) override {
            CHECK(event.call_id == "live");
            if (detail.stream == "stdout" && !detail.text.empty()) {
                got_output = true;
                token.requested = true;
            }
        }

        void finished(const ActivityStart &, const Result &) override {}
    } observer(token);

    auto result =
        Executor(registry, policy)
            .execute({"live", "os.exec", {{"command", fixture({"wait"})}}}, &token, &observer);
    CHECK(observer.got_output);
    CHECK(result.status == Status::Cancelled);
    CHECK_FALSE(result.output->at("stdout").get<std::string>().empty());
}

TEST_CASE("os.exec ignores exceptions from output observers") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;

    struct Observer : ActivityObserver {
        int updates = 0;

        void started(const ActivityStart &) override {}

        void updated(const ActivityStart &, const ActivityDetail &) override {
            ++updates;
            throw std::runtime_error("presentation failed");
        }

        void finished(const ActivityStart &, const Result &) override {}
    } observer;

    auto result = Executor(registry, policy)
                      .execute({"id", "os.exec", {{"command", fixture({"argv", "literal"})}}},
                               nullptr, &observer);
    CHECK(observer.updates > 0);
    CHECK(result.status == Status::Failure);
    CHECK(result.output->at("exit_code") == 2);
    CHECK(result.output->at("stdout") == "[literal]");
}

TEST_CASE("os.exec executes one explicit shell command string") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    const auto result = executor.execute(
        {"shell", "os.exec", {{"command", "printf '%s|%s' 'a b' 'c\"d' | tr a-z A-Z"}}});
    REQUIRE(result.status == Status::Success);
    CHECK(result.output->at("stdout") == "A B|C\"D");
    CHECK(result.output->at("exit_code") == 0);
    CHECK(executor.execute({"bad", "os.exec", {{"command", ""}}}).status ==
          Status::InvalidArguments);
    CHECK(executor.execute({"bad", "os.exec", {{"command", std::string("x\0y", 3)}}}).status ==
          Status::InvalidArguments);
    CHECK(executor
              .execute({"old", "os.exec", {{"program", "true"}, {"args", nlohmann::json::array()}}})
              .status == Status::InvalidArguments);
}

TEST_CASE("os.exec supports shell redirection and defines whitespace-only commands") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    const auto path = std::filesystem::temp_directory_path() /
                      ("octopus-shell-redirection-" + std::to_string(getpid()));

    struct Cleanup {
        std::filesystem::path path;

        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove(path, error);
        }
    } cleanup{path};

    const auto script =
        "printf '%s' 'shell output' > " + quote(path.string()) + " && cat " + quote(path.string());
    const auto result = executor.execute({"redirect", "os.exec", {{"command", script}}});
    REQUIRE(result.status == Status::Success);
    CHECK(result.output->at("stdout") == "shell output");
    const auto whitespace = executor.execute({"space", "os.exec", {{"command", "   "}}});
    CHECK(whitespace.status == Status::Success);
    CHECK(whitespace.output->at("exit_code") == 0);
}

TEST_CASE("capability approval gates the real shell and is requested for each call") {
    struct Requester final : ApprovalRequester {
        mutable int calls = 0;
        ApprovalDecision answer = ApprovalDecision::Deny;

        ApprovalDecision request(const ApprovalRequest &,
                                 const octopus::core::CancellationToken *) const override {
            ++calls;
            return answer;
        }
    } requester;

    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    REQUIRE(registry.find("os.exec"));
    CHECK(registry.find("os.exec")->definition.permissions ==
          std::vector<std::string>{"process.exec"});
    CapabilitySecurityPolicy policy(requester);
    Executor executor(registry, policy);
    const auto marker = std::filesystem::temp_directory_path() /
                        ("octopus-approval-marker-" + std::to_string(getpid()));
    std::filesystem::remove(marker);
    const Call call{
        "approval", "os.exec", {{"command", "printf approved > " + quote(marker.string())}}};
    const auto denied = executor.execute(call);
    CHECK(denied.status == Status::Denied);
    CHECK_FALSE(std::filesystem::exists(marker));
    requester.answer = ApprovalDecision::Allow;
    const auto allowed = executor.execute(call);
    REQUIRE(allowed.status == Status::Success);
    CHECK(std::filesystem::exists(marker));
    CHECK(requester.calls == 2);
    std::filesystem::remove(marker);
}

TEST_CASE("process infrastructure reports spawn failures without tool errors", "[os.exec][infra]") {
    const auto result =
        octopus::infra::os::runProcess({"/nonexistent/octopus-process", {}}, nullptr);
    REQUIRE(std::holds_alternative<octopus::infra::os::ProcessError>(result));
    const auto &error = std::get<octopus::infra::os::ProcessError>(result);
    CHECK(error.operation == "posix_spawnp");
    CHECK(error.code == std::errc::no_such_file_or_directory);
}

TEST_CASE("os exec guidance covers focused recovery and completion", "[os.exec][instructions]") {
    const auto guidance = octopus::tool::loadManifest(TOOL_RESOURCE_ROOT, "os", "exec").guidance;
    CHECK(guidance.find("Each additional os.exec call must address a specific unresolved") !=
          std::string::npos);
    CHECK(guidance.find("Do not rerun a successful command") != std::string::npos);
    CHECK(guidance.find("If it still fails, explain the limitation") != std::string::npos);
    CHECK(guidance.find("Never infer success or invent missing output") != std::string::npos);
}
