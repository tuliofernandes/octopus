#include "octopus/tool/activity.hpp"
#include "octopus/tool/tool.hpp"

#include <catch2/catch_test_macros.hpp>
#include <stdexcept>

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
