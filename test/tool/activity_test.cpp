#include "octopus/infra/os/process.hpp"
#include "octopus/tool/activity.hpp"
#include "octopus/tool/tool.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <stdexcept>
#include <unistd.h>

using namespace octopus::tool;

TEST_CASE("executor measures handler duration without an observer") {
    Registry registry;
    const nlohmann::json schema = {{"type", "object"}};
    REQUIRE(registry.add(
        {"test", "timed", "timed", schema, {}, nlohmann::json::object()},
        [](const auto &, const auto *) { return Outcome::success("ok"); },
        [](const auto &) { return std::string{}; }));
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto result = executor.execute({"id", "test.timed", nlohmann::json::object()});
    REQUIRE(result.duration.has_value());
    CHECK(*result.duration >= std::chrono::steady_clock::duration::zero());
    CHECK_FALSE(executor.execute({"bad", "test.timed", 42}).duration.has_value());
    CHECK_FALSE(executor.execute({"unknown", "missing", {}}).duration.has_value());
}

TEST_CASE("activity events correlate outcomes and isolate presentation exceptions") {
    Registry registry;
    int calls = 0;
    REQUIRE(registry.add(
        {"test", "activity", "activity", {{"type", "object"}}, {}, nlohmann::json::object()},
        [&](const auto &, const auto *) -> Outcome {
            ++calls;
            if (calls == 2)
                throw std::runtime_error("failed");
            return Outcome::cancelled("partial", "Stopped");
        },
        [](const auto &) { return std::string{}; },
        [](const auto &) { return ActivityDescriptor{"Reading", "/tmp/example"}; }));

    struct Observer : ActivityObserver {
        int starts = 0, finishes = 0;
        std::optional<std::chrono::steady_clock::duration> duration;

        void started(const ActivityStart &event) override {
            ++starts;
            CHECK(event.call_id == "id");
            CHECK(event.identity == "test.activity");
            CHECK(event.descriptor.action == "Reading");
            CHECK(event.descriptor.target == "/tmp/example");
            throw std::runtime_error("UI start");
        }

        void finished(const ActivityStart &, const Result &result) override {
            ++finishes;
            duration = result.duration;
            throw std::runtime_error("UI finish");
        }
    } observer;

    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto result =
        executor.execute({"id", "test.activity", nlohmann::json::object()}, nullptr, &observer);
    CHECK(result.status == Status::Cancelled);
    CHECK(result.summary == "Stopped");
    CHECK(result.duration == observer.duration);
    auto failure =
        executor.execute({"id", "test.activity", nlohmann::json::object()}, nullptr, &observer);
    CHECK(failure.status == Status::Failure);
    CHECK(failure.duration.has_value());
    CHECK(observer.starts == 2);
    CHECK(observer.finishes == 2);
    CHECK(calls == 2);
}

TEST_CASE("activity falls back to identity when label generation throws") {
    Registry registry;
    REQUIRE(registry.add(
        {"test", "fallback", "fallback", {{"type", "object"}}, {}, nlohmann::json::object()},
        [](const auto &, const auto *) { return Outcome::success("ok"); },
        [](const auto &) { return std::string{}; },
        [](const auto &) -> ActivityDescriptor { throw std::runtime_error("label"); }));

    struct Observer : ActivityObserver {
        std::string label;

        void started(const ActivityStart &event) override { label = event.descriptor.target; }

        void finished(const ActivityStart &, const Result &) override {}
    } observer;

    AllowAllSecurityPolicy policy;
    CHECK(Executor(registry, policy)
              .execute({"id", "test.fallback", nlohmann::json::object()}, nullptr, &observer)
              .status == Status::Success);
    CHECK(observer.label == "test.fallback");
}

TEST_CASE("cancelling the preview finishes activity without invoking the handler") {
    struct Token final : octopus::core::CancellationToken {
        bool requested = false;

        bool isCancellationRequested() const noexcept override { return requested; }
    } token;

    struct Observer final : ActivityObserver {
        Token &token;
        int starts = 0;
        int finishes = 0;

        explicit Observer(Token &value) : token(value) {}

        void started(const ActivityStart &) override {
            ++starts;
            token.requested = true;
        }

        void finished(const ActivityStart &event, const Result &result) override {
            ++finishes;
            CHECK(event.call_id == "preview");
            CHECK(result.call_id == "preview");
            CHECK(result.status == Status::Cancelled);
        }
    } observer(token);

    Registry registry;
    int calls = 0;
    REQUIRE(registry.add(
        {"test", "preview", "preview", {{"type", "object"}}, {}, nlohmann::json::object()},
        [&](const auto &, const auto *) {
            ++calls;
            return Outcome::success("done");
        }));
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    const auto result =
        executor.execute({"preview", "test.preview", nlohmann::json::object()}, &token, &observer);
    CHECK(result.status == Status::Cancelled);
    REQUIRE(result.error);
    CHECK(result.error->code == "cancelled");
    CHECK_FALSE(result.duration);
    CHECK(observer.starts == 1);
    CHECK(observer.finishes == 1);
    CHECK(calls == 0);

    token.requested = false;
    CHECK(executor.execute({"next", "test.preview", nlohmann::json::object()}, &token).status ==
          Status::Success);
    CHECK(calls == 1);
}

TEST_CASE("process cancellation takes precedence over launch", "[infra]") {
    namespace os = octopus::infra::os;

    struct Token final : octopus::core::CancellationToken {
        mutable int remaining = 0;

        bool isCancellationRequested() const noexcept override {
            if (remaining == 0)
                return true;
            --remaining;
            return false;
        }
    } token;

    for (int checks_before_cancellation : {0, 1}) {
        token.remaining = checks_before_cancellation;
        const auto result = os::runProcess({}, &token);
        REQUIRE(std::holds_alternative<os::ProcessOutput>(result));
        const auto &output = std::get<os::ProcessOutput>(result);
        CHECK(output.cancelled);
        CHECK_FALSE(output.exit_code);
        CHECK_FALSE(output.signal);
        CHECK(output.stdout_text.empty());
        CHECK(output.stderr_text.empty());
    }
}

TEST_CASE("executor turns nonstandard policy exceptions into structured failure") {
    Registry registry;
    REQUIRE(registry.add(
        {"test", "throwing", "test", {{"type", "object"}}, {}, nlohmann::json::object()},
        [](const auto &, const auto *) { return Outcome::success("unused"); },
        [](const auto &) { return std::string{}; }));

    struct Policy : SecurityPolicy {
        AuthorizationDecision authorize(const Definition &, const Call &,
                                        const octopus::core::CancellationToken *) const override {
            throw 42;
        }
    } policy;

    auto result =
        Executor(registry, policy).execute({"call-1", "test.throwing", nlohmann::json::object()});
    CHECK(result.call_id == "call-1");
    CHECK(result.status == Status::Failure);
    CHECK(result.error->code == "internal_error");
}

TEST_CASE("nonstandard handler exceptions retain duration and finished activity") {
    Registry registry;
    REQUIRE(registry.add(
        {"test", "throwing", "test", {{"type", "object"}}, {}, nlohmann::json::object()},
        [](const auto &, const auto *) -> Outcome { throw 42; },
        [](const auto &) { return std::string{}; }));

    struct Observer : ActivityObserver {
        int starts = 0, finishes = 0;

        void started(const ActivityStart &) override { ++starts; }

        void finished(const ActivityStart &, const Result &result) override {
            ++finishes;
            CHECK(result.status == Status::Failure);
            CHECK(result.duration.has_value());
        }
    } observer;

    AllowAllSecurityPolicy policy;
    auto result =
        Executor(registry, policy)
            .execute({"call-1", "test.throwing", nlohmann::json::object()}, nullptr, &observer);
    CHECK(result.status == Status::Failure);
    CHECK(result.duration.has_value());
    CHECK(result.error->code == "internal_error");
    CHECK(observer.starts == 1);
    CHECK(observer.finishes == 1);
}

TEST_CASE("remote process context uses the pinned session directory and a clean environment",
          "[exec-context]") {
    namespace fs = std::filesystem;
    namespace os = octopus::infra::os;
    std::string temporary = (fs::temp_directory_path() / "octopus-exec-XXXXXX").string();
    REQUIRE(mkdtemp(temporary.data()) != nullptr);

    struct Cleanup {
        fs::path path;

        ~Cleanup() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } cleanup{temporary};

    const auto cwd = cleanup.path / "session with spaces";
    fs::create_directory(cwd);

    const os::ExecutionContext context(cwd.string());
    REQUIRE(context.matches());
    if (!os::ExecutionContext::supported()) {
        CHECK(std::holds_alternative<os::ProcessError>(
            os::runProcess({"/bin/true", {}, &context}, nullptr)));
        return;
    }

    const char *previous = std::getenv("OCTOPUS_EXEC_TEST");

    struct RestoreEnv {
        std::optional<std::string> previous;

        ~RestoreEnv() {
            if (previous)
                setenv("OCTOPUS_EXEC_TEST", previous->c_str(), 1);
            else
                unsetenv("OCTOPUS_EXEC_TEST");
        }
    } restore{previous ? std::optional<std::string>(previous) : std::nullopt};

    REQUIRE(setenv("OCTOPUS_EXEC_TEST", "private marker", 1) == 0);

    struct Descriptor {
        int fd;

        ~Descriptor() { close(fd); }
    } inherited{fcntl(STDOUT_FILENO, F_DUPFD, 64)};

    REQUIRE(inherited.fd >= 64);
    REQUIRE(fcntl(inherited.fd, F_GETFD) == 0);

    const auto result = os::runProcess(
        {PROCESS_FIXTURE, {"context", std::to_string(inherited.fd)}, &context}, nullptr);
    REQUIRE(std::holds_alternative<os::ProcessOutput>(result));
    const auto &output = std::get<os::ProcessOutput>(result);
    CHECK(output.exit_code == 0);
    CHECK(output.stdout_text == cwd.string());
    CHECK(output.stderr_text.empty());
    fs::rename(cwd, cleanup.path / "moved");
    fs::create_directory(cwd);
    CHECK_FALSE(context.matches());
    CHECK(std::holds_alternative<os::ProcessError>(
        os::runProcess({"/bin/true", {}, &context}, nullptr)));
}
