#include "octopus/tool/tool.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace octopus::tool;

TEST_CASE("schema rejects invalid array items before semantic validation and policy") {
    Registry registry;
    int semantic_calls = 0;
    REQUIRE(registry.add(
        {"os",
         "test",
         "test",
         {{"type", "object"},
          {"properties",
           {{"program", {{"type", "string"}, {"minLength", 1}}},
            {"args", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
          {"required", {"program", "args"}},
          {"additionalProperties", false}},
         {},
         nlohmann::json::object()},
        [](const auto &, const auto *) { return Outcome::success("unexpected"); },
        [&](const auto &) {
            ++semantic_calls;
            return std::string{};
        }));

    struct Policy : SecurityPolicy {
        mutable int calls = 0;

        AuthorizationDecision authorize(const Definition &, const Call &,
                                        const octopus::core::CancellationToken *) const override {
            ++calls;
            return {ApprovalDecision::Allow, {}};
        }
    } policy;

    Executor executor(registry, policy);
    for (const auto &args : {nlohmann::json{{"program", "x"}, {"args", {42}}},
                             nlohmann::json{{"program", ""}, {"args", nlohmann::json::array()}},
                             nlohmann::json{{"program", "x"}}})
        CHECK(executor.execute({"id", "os.test", args}).status == Status::InvalidArguments);
    CHECK(semantic_calls == 0);
    CHECK(policy.calls == 0);
}

TEST_CASE("registry refuses malformed schemas and unsupported dialects") {
    for (const auto &schema :
         {nlohmann::json{{"type", "object"}, {"required", "bad"}},
          nlohmann::json{{"type", "object"},
                         {"$schema", "https://json-schema.org/draft/2020-12/schema"}},
          nlohmann::json{{"type", "object"}, {"$ref", "https://example.org/external"}}}) {
        Registry registry;
        CHECK_FALSE(registry.add(
            {"test", "bad", "test", schema, {}, nlohmann::json::object()},
            [](const auto &, const auto *) { return Outcome::success("ok"); },
            [](const auto &) { return std::string{}; }));
        CHECK(registry.find("test.bad") == nullptr);
    }
}

TEST_CASE("compiled schemas enforce local references numeric bounds and extra properties") {
    Registry registry;
    nlohmann::json schema = {
        {"type", "object"},
        {"definitions", {{"count", {{"type", "integer"}, {"minimum", 2}, {"maximum", 4}}}}},
        {"properties", {{"n", {{"$ref", "#/definitions/count"}}}}},
        {"required", {"n"}},
        {"additionalProperties", false}};
    REQUIRE(registry.add(
        {"test", "bounds", "bounds", schema, {}, nlohmann::json::object()},
        [](const auto &, const auto *) { return Outcome::success("ok"); },
        [](const auto &) { return std::string{}; }));
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    CHECK(executor.execute({"id", "test.bounds", {{"n", 3}}}).status == Status::Success);
    CHECK(executor.execute({"id", "test.bounds", {{"n", 1}}}).status == Status::InvalidArguments);
    CHECK(executor.execute({"id", "test.bounds", {{"n", 5}}}).status == Status::InvalidArguments);
    CHECK(executor.execute({"id", "test.bounds", {{"n", 3}, {"extra", true}}}).status ==
          Status::InvalidArguments);
}

TEST_CASE("os exec schema alone rejects NUL but accepts newlines") {
    Registry registry;
    auto definition = loadManifest(TOOL_RESOURCE_ROOT, "os", "exec");
    int calls = 0;
    REQUIRE(registry.add(definition, [&](const auto &, const auto *) {
        ++calls;
        return Outcome::success(nlohmann::json::object());
    }));

    struct Deny : SecurityPolicy {
        AuthorizationDecision authorize(const Definition &, const Call &,
                                        const octopus::core::CancellationToken *) const override {
            return {ApprovalDecision::Deny, "denied"};
        }
    } deny;

    Executor executor(registry, deny);
    for (const std::string value :
         {std::string("\0ab", 3), std::string("a\0b", 3), std::string("ab\0", 3)})
        CHECK(executor.execute({"id", "os.exec", {{"command", value}}}).status ==
              Status::InvalidArguments);
    CHECK(executor.execute({"id", "os.exec", {{"command", "a\nb"}}}).status == Status::Denied);
    CHECK(calls == 0);
}

TEST_CASE("output and error contracts are enforced before observer completion") {
    Registry registry;
    const nlohmann::json input_schema = {{"type", "object"}};
    const nlohmann::json output_schema = {{"type", "string"}};
    int variant = 0;
    REQUIRE(registry.add(
        {"test", "output", "test", input_schema, {}, output_schema},
        [&](const auto &, const auto *) -> Outcome {
            switch (variant) {
            case 0:
                return Outcome::success("ok");
            case 1:
                return Outcome::success(12);
            case 2:
                return Outcome::failure({"bad_path", "Bad path", "example"}, "partial");
            case 3:
                return Outcome::cancelled(42);
            case 4:
                return Outcome::failure({"other.tool", "Bad", {}});
            case 5:
                return Outcome::failure({"bad_path", "Bad path", {}});
            case 6:
                return {HandlerStatus::Success, std::nullopt, std::nullopt, std::nullopt};
            case 7:
                return {HandlerStatus::Success, "ok", DomainError{"bad", "Bad", {}}, std::nullopt};
            case 8:
                return {HandlerStatus::Failure, std::nullopt, std::nullopt, std::nullopt};
            case 9:
                return {static_cast<HandlerStatus>(99), std::nullopt, std::nullopt, std::nullopt};
            default:
                return Outcome::failure({"bad_path", "Bad path", {}}, 42);
            }
        }));

    struct Observer : ActivityObserver {
        Status status = Status::Success;
        std::optional<std::string> error;

        void started(const ActivityStart &) override {}

        void finished(const ActivityStart &, const Result &result) override {
            status = result.status;
            error = result.error ? std::optional<std::string>(result.error->code) : std::nullopt;
        }
    } observer;

    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto invoke = [&] {
        return executor.execute({"call", "test.output", nlohmann::json::object()}, nullptr,
                                &observer);
    };
    auto success = invoke();
    CHECK(success.status == Status::Success);
    CHECK(success.output == "ok");
    CHECK_FALSE(success.error);
    variant = 1;
    auto invalid = invoke();
    CHECK(invalid.call_id == "call");
    CHECK(invalid.error->code == "contract_violation");
    CHECK_FALSE(invalid.output);
    CHECK(observer.error == "contract_violation");
    variant = 2;
    auto failure = invoke();
    CHECK(failure.error->code == "test.output.bad_path");
    CHECK(failure.output == "partial");
    variant = 3;
    auto cancelled = invoke();
    CHECK(cancelled.status == Status::Cancelled);
    CHECK(cancelled.error->code == "contract_violation");
    CHECK_FALSE(cancelled.output);
    CHECK(observer.status == Status::Cancelled);
    variant = 4;
    CHECK(invoke().error->code == "contract_violation");
    variant = 5;
    CHECK_FALSE(invoke().output);
    for (variant = 6; variant <= 10; ++variant) {
        const auto invalid_outcome = invoke();
        CHECK(invalid_outcome.status == Status::Failure);
        CHECK(invalid_outcome.error->code == "contract_violation");
        CHECK_FALSE(invalid_outcome.output);
    }
}

TEST_CASE("registry requires a valid supported output schema") {
    const nlohmann::json input = {{"type", "object"}};
    auto handler = [](const auto &, const auto *) { return Outcome::success("ok"); };
    for (const auto &output :
         {nlohmann::json(), nlohmann::json{{"type", "invalid"}},
          nlohmann::json{{"$schema", "https://json-schema.org/draft/2020-12/schema"}},
          nlohmann::json{{"$ref", "https://example.org/schema"}}}) {
        Registry registry;
        CHECK_FALSE(registry.add({"test", "invalid", "test", input, {}, output}, handler));
    }
}

TEST_CASE("common errors keep their standard code and message with details") {
    const auto plain = Error::common(CommonError::InvalidArguments);
    const auto detailed = Error::common(CommonError::InvalidArguments, "field missing");
    CHECK(plain.code == "invalid_arguments");
    CHECK(plain.message == "Invalid tool arguments");
    CHECK_FALSE(plain.details);
    CHECK(detailed.code == plain.code);
    CHECK(detailed.message == plain.message);
    CHECK(detailed.details == "field missing");
}
