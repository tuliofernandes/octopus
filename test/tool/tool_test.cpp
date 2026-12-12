#include "octopus/tool/resources.hpp"
#include "octopus/tool/tool.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <unistd.h>
using namespace octopus::tool;

static std::string validateEmpty(const nlohmann::json &args) {
    return args.is_object() && args.empty() ? "" : "expected an empty object";
}

const nlohmann::json kSchema = {
    {"type", "object"}, {"properties", nlohmann::json::object()}, {"additionalProperties", false}};

TEST_CASE("registry validates dispatch and authorizes calls") {
    Registry registry;
    int calls = 0;
    Definition def{"misc", "hello", "greeting", kSchema, {}, nlohmann::json::object()};
    REQUIRE(registry.add(
        def,
        [&](const auto &, const auto *) {
            ++calls;
            return Outcome::success("hello");
        },
        validateEmpty));
    REQUIRE_FALSE(registry.add(
        def, [](const auto &, const auto *) { return Outcome::success("other"); }, validateEmpty));
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto good = executor.execute({"one", "misc.hello", nlohmann::json::object()});
    CHECK(good.status == Status::Success);
    CHECK(good.call_id == "one");
    CHECK(good.output == "hello");
    CHECK(executor.execute({"two", "misc.hello", {{"extra", true}}}).status ==
          Status::InvalidArguments);
    CHECK(executor.execute({"three", "unknown", {}}).status == Status::UnknownTool);
    CHECK(executor.execute({"four", "misc.hello", 42}).status == Status::InvalidArguments);
    CHECK(calls == 1);
}

TEST_CASE("pilot manifest is loaded from its resource root") {
    auto definition = loadManifest(TOOL_RESOURCE_ROOT, "misc", "hello_world");
    CHECK(definition.identity() == "misc.hello_world");
    CHECK(definition.parameters["type"] == "object");
    CHECK_THROWS(loadManifest(TOOL_RESOURCE_ROOT, "misc", "missing"));
}

TEST_CASE("version two manifests declare output contracts") {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "octopus-output-contract-test";
    fs::create_directories(root / "test" / "example");
    {
        std::ofstream file(root / "test/example/manifest.json");
        file
            << R"({"schema_version":2,"category":"test","name":"example","description":"example","parameters":{"type":"object"},"permissions":[],"output_schema":{"type":"string"}})";
    }
    CHECK(loadManifest(root, "test", "example").guidance.empty());
    for (const auto &value :
         {nlohmann::json(42), nlohmann::json(nullptr), nlohmann::json::array({"guidance"})}) {
        nlohmann::json manifest = {{"schema_version", 2},
                                   {"category", "test"},
                                   {"name", "example"},
                                   {"description", "example"},
                                   {"parameters", {{"type", "object"}}},
                                   {"permissions", nlohmann::json::array()},
                                   {"output_schema", {{"type", "string"}}},
                                   {"guidance", value}};
        {
            std::ofstream file(root / "test/example/manifest.json");
            file << manifest;
        }
        CHECK_THROWS(loadManifest(root, "test", "example"));
    }
    fs::remove_all(root);
}

TEST_CASE("security denial and cancellation prevent invocation") {
    struct Deny : SecurityPolicy {
        AuthorizationDecision authorize(const Definition &, const Call &,
                                        const octopus::core::CancellationToken *) const override {
            return {ApprovalDecision::Deny, "no"};
        }
    } deny;

    struct Cancel : octopus::core::CancellationToken {
        bool isCancellationRequested() const noexcept override { return true; }
    } cancel;

    Registry registry;
    int calls = 0;
    REQUIRE(registry.add(
        {"misc", "hello", "greeting", kSchema, {}, nlohmann::json::object()},
        [&](const auto &, const auto *) {
            ++calls;
            return Outcome::success("hello");
        },
        validateEmpty));
    Executor executor(registry, deny);
    auto denied = executor.execute({"one", "misc.hello", nlohmann::json::object()});
    CHECK(denied.status == Status::Denied);
    CHECK(denied.error->details == "no");
    CHECK(executor.execute({"two", "misc.hello", nlohmann::json::object()}, &cancel).status ==
          Status::Cancelled);
    CHECK(calls == 0);
}

TEST_CASE("policy and handler errors retain call correlation") {
    struct FailingPolicy : SecurityPolicy {
        AuthorizationDecision authorize(const Definition &, const Call &,
                                        const octopus::core::CancellationToken *) const override {
            throw std::runtime_error("policy failed");
        }
    } failing;

    Registry registry;
    int calls = 0;
    REQUIRE_FALSE(registry.add({"misc", "bad", "bad", kSchema, {}, nlohmann::json::object()}, {},
                               validateEmpty));
    REQUIRE(registry.add(
        {"misc", "bad", "bad", kSchema, {}, nlohmann::json::object()},
        [&](const auto &, const auto *) -> Outcome {
            ++calls;
            throw std::runtime_error("handler failed");
        },
        validateEmpty));
    Executor no_dispatch(registry, failing);
    auto failure = no_dispatch.execute({"id1", "misc.bad", nlohmann::json::object()});
    CHECK(failure.status == Status::Failure);
    CHECK(failure.call_id == "id1");
    CHECK(failure.error->details == "policy failed");
    CHECK(calls == 0);
    AllowAllSecurityPolicy allow;
    auto handler_failure =
        Executor(registry, allow).execute({"id2", "misc.bad", nlohmann::json::object()});
    CHECK(handler_failure.status == Status::Failure);
    CHECK(handler_failure.call_id == "id2");
    CHECK(handler_failure.error->details == "handler failed");
    CHECK(calls == 1);
}

TEST_CASE("manifest loader rejects invalid version, malformed JSON and schema") {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "octopus-tool-manifest-tests";
    fs::create_directories(root / "misc" / "hello");
    auto path = root / "misc" / "hello" / "manifest.json";
    auto write = [&](const std::string &text) {
        std::ofstream output(path);
        output << text;
    };
    write("{");
    CHECK_THROWS(loadManifest(root, "misc", "hello"));
    write(
        R"({"schema_version":2,"name":"hello","category":"misc","description":"x","parameters":{"type":"object","properties":{},"additionalProperties":false},"permissions":[]})");
    CHECK_THROWS(loadManifest(root, "misc", "hello"));
    write(
        R"({"schema_version":2,"name":"hello","category":"misc","description":"x","parameters":{"type":"string"},"permissions":[],"output_schema":{}})");
    CHECK_THROWS(loadManifest(root, "misc", "hello"));
    CHECK_THROWS(loadManifest(root, "../misc", "hello"));
    fs::remove_all(root);
}

TEST_CASE("valid executions consult security with exact call before dispatch") {
    struct Recording : SecurityPolicy {
        mutable std::string name;
        mutable std::string id;

        AuthorizationDecision authorize(const Definition &definition, const Call &call,
                                        const octopus::core::CancellationToken *) const override {
            name = definition.identity();
            id = call.id;
            return {ApprovalDecision::Allow, {}};
        }
    } policy;

    Registry registry;
    REQUIRE(registry.add(
        {"misc", "hello", "greeting", kSchema, {"fs.read"}, nlohmann::json::object()},
        [&](const auto &, const auto *) {
            REQUIRE(policy.id == "id");
            return Outcome::success("ok");
        },
        validateEmpty));
    const auto result =
        Executor(registry, policy).execute({"id", "misc.hello", nlohmann::json::object()});
    CHECK(result.status == Status::Success);
    CHECK(policy.name == "misc.hello");
    CHECK(policy.id == "id");
}

TEST_CASE("completion remains successful when cancellation arrives during handler") {
    struct MutableCancellation : octopus::core::CancellationToken {
        bool cancelled = false;

        bool isCancellationRequested() const noexcept override { return cancelled; }
    } cancel;

    Registry registry;
    REQUIRE(registry.add(
        {"misc", "done", "done", kSchema, {}, nlohmann::json::object()},
        [&](const auto &, const auto *) {
            cancel.cancelled = true;
            return Outcome::success("completed");
        },
        validateEmpty));
    AllowAllSecurityPolicy allow;
    const auto result =
        Executor(registry, allow).execute({"id", "misc.done", nlohmann::json::object()}, &cancel);
    CHECK(result.status == Status::Success);
    CHECK(result.output == "completed");
}

TEST_CASE("resource root works independently of current working directory") {
    const auto original = std::filesystem::current_path();

    struct Restore {
        std::filesystem::path path;

        ~Restore() { std::filesystem::current_path(path); }
    } restore{original};

    std::filesystem::current_path(std::filesystem::temp_directory_path());
    CHECK(loadManifest(TOOL_RESOURCE_ROOT, "misc", "hello_world").identity() == "misc.hello_world");
}

TEST_CASE("registry refuses unsupported schemas and malformed identities") {
    Registry registry;
    CHECK_FALSE(registry.add(
        {"../misc", "bad", "x", {}, {}, nlohmann::json::object()},
        [](const auto &, const auto *) { return Outcome::success("x"); }, validateEmpty));
    CHECK_FALSE(registry.add(
        {"misc", "bad", "x", {{"type", "string"}}, {}, nlohmann::json::object()},
        [](const auto &, const auto *) { return Outcome::success("x"); }, validateEmpty));
    CHECK(registry.find("misc.bad") == nullptr);
}

TEST_CASE("tool resources resolve from build and installed executables") {
    namespace fs = std::filesystem;
    auto temporary = (fs::temp_directory_path() / "octopus-resource-resolution-XXXXXX").string();
    const char *directory = mkdtemp(temporary.data());
    REQUIRE(directory);
    const fs::path root = fs::canonical(directory);

    struct Cleanup {
        fs::path path;

        ~Cleanup() {
            std::error_code error;
            fs::remove_all(path, error);
        }
    } cleanup{root};

    fs::create_directories(root / "build/share/octopus/tools");
    fs::create_directories(root / "install/bin");
    fs::create_directories(root / "install/share/octopus/tools");
    std::ofstream(root / "build/octo").put('\n');
    std::ofstream(root / "install/bin/octo").put('\n');
    fs::create_symlink(root / "install/bin/octo", root / "octo-link");
    REQUIRE(octopus::tool::resourceRoot((root / "build/octo").string()) ==
            root / "build/share/octopus/tools");
    REQUIRE(octopus::tool::resourceRoot((root / "install/bin/octo").string()) ==
            root / "install/share/octopus/tools");
    CHECK(octopus::tool::resourceRoot((root / "octo-link").string()) ==
          root / "install/share/octopus/tools");

    SECTION("missing directories fail closed") {
        fs::remove_all(root / "build/share");
        CHECK_THROWS(octopus::tool::resourceRoot((root / "build/octo").string()));
    }

    SECTION("two catalog candidates fail closed") {
        fs::create_directories(root / "install/bin/share/octopus/tools");
        CHECK_THROWS(octopus::tool::resourceRoot((root / "install/bin/octo").string()));
    }
}

TEST_CASE("tool-specific validators accept or reject arguments before dispatch") {
    Registry registry;
    int calls = 0;
    const nlohmann::json schema = {{"type", "object"},
                                   {"properties", {{"path", {{"type", "string"}}}}},
                                   {"required", {"path"}}};
    auto validate = [](const nlohmann::json &args) -> std::string {
        if (!args.is_object() || !args.contains("path") || !args["path"].is_string())
            return "path must be a string";
        return {};
    };
    REQUIRE(registry.add(
        {"fs", "read", "read", schema, {}, nlohmann::json::object()},
        [&](const auto &args, const auto *) {
            ++calls;
            return Outcome::success(args.at("path").template get<std::string>());
        },
        validate));
    AllowAllSecurityPolicy policy;
    Executor executor(registry, policy);
    auto valid = executor.execute({"one", "fs.read", {{"path", "file.txt"}}});
    CHECK(valid.status == Status::Success);
    CHECK(valid.output == "file.txt");
    auto invalid = executor.execute({"two", "fs.read", {{"path", 42}}});
    CHECK(invalid.status == Status::InvalidArguments);
    CHECK(invalid.error->code == "invalid_arguments");
    CHECK(invalid.call_id == "two");
    CHECK(calls == 1);
}

TEST_CASE("manifest supports object schemas with declared parameters") {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "octopus-parameter-manifest-test";
    fs::create_directories(root / "fs/read");
    {
        std::ofstream file(root / "fs/read/manifest.json");
        file
            << R"({"schema_version":2,"category":"fs","name":"read","description":"read file","parameters":{"type":"object","properties":{"path":{"type":"string"}},"required":["path"]},"permissions":[],"output_schema":{}})";
    }
    const auto definition = loadManifest(root, "fs", "read");
    CHECK(definition.parameters.at("properties").at("path").at("type") == "string");
    fs::remove_all(root);
}

TEST_CASE("optional semantic validator failures prevent execution") {
    Registry registry;
    int calls = 0;
    auto handler = [&](const auto &, const auto *) {
        ++calls;
        return Outcome::success("ok");
    };
    Definition def{"misc", "test", "test", kSchema, {}, nlohmann::json::object()};

    REQUIRE(registry.add(def, handler, [](const auto &) -> std::string {
        throw std::runtime_error("validator failed");
    }));
    AllowAllSecurityPolicy policy;
    const auto result =
        Executor(registry, policy).execute({"id", "misc.test", nlohmann::json::object()});
    CHECK(result.status == Status::Failure);
    CHECK(result.error->details == "validator failed");
    CHECK(result.call_id == "id");
    CHECK(calls == 0);
}

TEST_CASE("loader discovers a tool by its manifest without a built-in mapping") {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "octopus-tool-discovery-test";
    const auto dir = root / "other" / "greeting";
    fs::remove_all(root);
    fs::create_directories(dir);
    {
        std::ofstream manifest(dir / "manifest.json");
        manifest
            << R"({"schema_version":2,"category":"other","name":"greeting","description":"greeting","guidance":"Use this greeting only when requested.","parameters":{"type":"object","properties":{},"additionalProperties":false},"permissions":[],"output_schema":{}})";
    }
    fs::copy_file(fs::path(TOOL_RESOURCE_ROOT) / "misc/hello_world" /
                      (std::string("tool") + TOOL_MODULE_SUFFIX),
                  dir / (std::string("tool") + TOOL_MODULE_SUFFIX));
    Registry registry;
    loadTools(registry, root);
    fs::remove_all(root);
    REQUIRE(registry.find("other.greeting"));
    CHECK(registry.find("other.greeting")->definition.guidance ==
          "Use this greeting only when requested.");
    CHECK(registry.definitions().front().guidance == "Use this greeting only when requested.");
    AllowAllSecurityPolicy policy;
    auto result =
        Executor(registry, policy).execute({"id", "other.greeting", nlohmann::json::object()});
    CHECK(result.status == Status::Success);
    CHECK(result.output->get<std::string>().rfind("Hello, world! Random number ", 0) == 0);
}

TEST_CASE("loader reports a missing tool library") {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "octopus-missing-tool-test";
    const auto dir = root / "misc" / "hello_world";
    fs::remove_all(root);
    fs::create_directories(dir);
    fs::copy_file(fs::path(TOOL_RESOURCE_ROOT) / "misc/hello_world/manifest.json",
                  dir / "manifest.json");
    Registry registry;
    CHECK_THROWS_WITH(loadTools(registry, root),
                      Catch::Matchers::ContainsSubstring("cannot load tool"));
    CHECK(registry.definitions().empty());
    fs::remove_all(root);
}

TEST_CASE("handler owns structured output and operational status") {
    Registry registry;
    REQUIRE(registry.add(
        {"test", "outcome", "outcome", kSchema, {}, nlohmann::json::object()},
        [](const auto &, const auto *) {
            return Outcome::cancelled(nlohmann::json{{"partial", true}});
        },
        validateEmpty));
    AllowAllSecurityPolicy policy;
    const auto result = Executor(registry, policy)
                            .execute({"structured", "test.outcome", nlohmann::json::object()});
    CHECK(result.call_id == "structured");
    CHECK(result.status == Status::Cancelled);
    CHECK(result.output->at("partial") == true);
}

TEST_CASE("loader rejects ABI v3 before reading callbacks") {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "octopus-legacy-module-test";
    const auto dir = root / "misc/hello_world";
    fs::create_directories(dir);
    fs::copy_file(fs::path(TOOL_RESOURCE_ROOT) / "misc/hello_world/manifest.json",
                  dir / "manifest.json", fs::copy_options::overwrite_existing);
    fs::copy_file(LEGACY_MODULE_PATH, dir / (std::string("tool") + TOOL_MODULE_SUFFIX),
                  fs::copy_options::overwrite_existing);
    Registry registry;
    CHECK_THROWS_WITH(loadTools(registry, root), Catch::Matchers::ContainsSubstring("ABI v6"));
    fs::remove_all(root);
}

TEST_CASE("registry rejects malformed and duplicate permission declarations") {
    for (const auto &permissions :
         std::vector<std::vector<std::string>>{{""},
                                               {"process"},
                                               {"process..exec"},
                                               {"Process.exec"},
                                               {"process.exec", "process.exec"}}) {
        Registry registry;
        Definition def{"test",  "permissions", "permissions",
                       kSchema, permissions,   {{"type", "string"}}};
        CHECK_FALSE(
            registry.add(def, [](const auto &, const auto *) { return Outcome::success("ok"); }));
    }
}

TEST_CASE("capability policy authorizes each valid sensitive call and preserves the call") {
    struct Requester final : ApprovalRequester {
        mutable int calls = 0;
        mutable std::string identity;
        mutable nlohmann::json arguments;
        ApprovalDecision answer = ApprovalDecision::Deny;

        ApprovalDecision request(const ApprovalRequest &request,
                                 const octopus::core::CancellationToken *) const override {
            ++calls;
            identity = request.identity;
            arguments = request.arguments;
            return answer;
        }
    } requester;

    Registry registry;
    int executions = 0;
    const auto output = nlohmann::json{{"type", "string"}};
    REQUIRE(registry.add({"os", "test", "test", kSchema, {"process.exec"}, output},
                         [&](const auto &, const auto *) {
                             ++executions;
                             return Outcome::success("ok");
                         }));
    REQUIRE(registry.add({"misc", "safe", "safe", kSchema, {}, output},
                         [&](const auto &, const auto *) {
                             ++executions;
                             return Outcome::success("ok");
                         }));
    REQUIRE(registry.add(
        {"os", "unknown", "unknown", kSchema, {"process.exec", "network.connect"}, output},
        [&](const auto &, const auto *) {
            ++executions;
            return Outcome::success("ok");
        }));
    CapabilitySecurityPolicy policy(requester);
    Executor executor(registry, policy);
    auto denied = executor.execute({"first", "os.test", nlohmann::json::object()});
    CHECK(denied.call_id == "first");
    CHECK(denied.status == Status::Denied);
    REQUIRE(denied.error);
    CHECK(denied.error->code == "permission_denied");
    CHECK_FALSE(denied.output);
    CHECK(executions == 0);
    CHECK(requester.calls == 1);
    CHECK(requester.identity == "os.test");
    CHECK(requester.arguments == nlohmann::json::object());
    requester.answer = ApprovalDecision::Allow;
    CHECK(executor.execute({"second", "os.test", nlohmann::json::object()}).status ==
          Status::Success);
    CHECK(executor.execute({"third", "os.test", nlohmann::json::object()}).status ==
          Status::Success);
    CHECK(requester.calls == 3);
    CHECK(executions == 2);
    CHECK(executor.execute({"safe", "misc.safe", nlohmann::json::object()}).status ==
          Status::Success);
    CHECK(executor.execute({"unknown", "os.unknown", nlohmann::json::object()}).status ==
          Status::Denied);
    CHECK(executor.execute({"invalid", "os.test", {{"bad", 1}}}).status ==
          Status::InvalidArguments);
    CHECK(requester.calls == 3);
    CHECK(executions == 3);
    requester.answer = ApprovalDecision::Cancel;
    const auto cancelled = executor.execute({"cancel", "os.test", nlohmann::json::object()});
    CHECK(cancelled.status == Status::Cancelled);
    REQUIRE(cancelled.error);
    CHECK(cancelled.error->code == "cancelled");
    CHECK(executions == 3);
}

TEST_CASE("manifest rejects malformed permission declarations before module loading") {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "octopus-permission-manifest-test";
    fs::create_directories(root / "test" / "permissions");
    for (const auto &permissions : {nlohmann::json::array({"process..exec"}),
                                    nlohmann::json::array({"process.exec", "process.exec"})}) {
        nlohmann::json manifest = {{"schema_version", 2},
                                   {"category", "test"},
                                   {"name", "permissions"},
                                   {"description", "test"},
                                   {"parameters", kSchema},
                                   {"permissions", permissions},
                                   {"output_schema", {{"type", "string"}}}};
        std::ofstream file(root / "test" / "permissions" / "manifest.json");
        file << manifest.dump();
        file.close();
        CHECK_THROWS(loadManifest(root, "test", "permissions"));
    }
    fs::remove_all(root);
}

TEST_CASE("cancellation during approval prevents dispatch even after an allow response") {
    struct Token final : octopus::core::CancellationToken {
        bool cancelled = false;

        bool isCancellationRequested() const noexcept override { return cancelled; }
    } token;

    struct Requester final : ApprovalRequester {
        Token &token;

        explicit Requester(Token &value) : token(value) {}

        ApprovalDecision request(const ApprovalRequest &,
                                 const octopus::core::CancellationToken *) const override {
            token.cancelled = true;
            return ApprovalDecision::Allow;
        }
    } requester(token);

    Registry registry;
    int executions = 0;
    REQUIRE(registry.add(
        {"test", "sensitive", "sensitive", kSchema, {"process.exec"}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            ++executions;
            return Outcome::success("ok");
        }));
    CapabilitySecurityPolicy policy(requester);
    const auto result =
        Executor(registry, policy)
            .execute({"cancel", "test.sensitive", nlohmann::json::object()}, &token);
    CHECK(result.call_id == "cancel");
    CHECK(result.status == Status::Cancelled);
    REQUIRE(result.error);
    CHECK(result.error->code == "cancelled");
    CHECK(executions == 0);
}

TEST_CASE("default authorization decisions never invoke a handler") {
    struct DefaultPolicy final : SecurityPolicy {
        AuthorizationDecision authorize(const Definition &, const Call &,
                                        const octopus::core::CancellationToken *) const override {
            return {};
        }
    } default_policy;

    struct DefaultRequester final : ApprovalRequester {
        ApprovalDecision request(const ApprovalRequest &,
                                 const octopus::core::CancellationToken *) const override {
            return {};
        }
    } default_requester;

    Registry registry;
    int executions = 0;
    REQUIRE(registry.add(
        {"test", "sensitive", "sensitive", kSchema, {"process.exec"}, {{"type", "string"}}},
        [&](const auto &, const auto *) {
            ++executions;
            return Outcome::success("ok");
        }));
    const Call call{"default", "test.sensitive", nlohmann::json::object()};
    CapabilitySecurityPolicy capability_policy(default_requester);
    CHECK(Executor(registry, default_policy).execute(call).status == Status::Denied);
    CHECK(Executor(registry, capability_policy).execute(call).status == Status::Denied);
    CHECK(executions == 0);
}

TEST_CASE("network search is automatic and other capabilities remain protected", "[web.search]") {
    struct Requester : ApprovalRequester {
        mutable int calls = 0;

        ApprovalDecision request(const ApprovalRequest &,
                                 const octopus::core::CancellationToken *) const override {
            ++calls;
            return ApprovalDecision::Deny;
        }
    } requester;

    CapabilitySecurityPolicy policy(requester);
    Definition definition{"web",   "search",           "search",
                          kSchema, {"network.search"}, {{"type", "string"}}};
    Call call{"a", "web.search", nlohmann::json::object()};
    CHECK(policy.authorize(definition, call, nullptr).decision == ApprovalDecision::Allow);
    CHECK(requester.calls == 0);
    definition.permissions.push_back("network.unknown");
    CHECK(policy.authorize(definition, call, nullptr).decision == ApprovalDecision::Deny);
    CHECK(requester.calls == 0);
    definition.permissions = {"network.search", "process.exec"};
    CHECK(policy.authorize(definition, call, nullptr).decision == ApprovalDecision::Deny);
    CHECK(requester.calls == 1);
}

TEST_CASE("stateful module belongs to a registry and survives borrowed callbacks",
          "[tool.module]") {
    ProgressHandler retained;
    {
        Registry first;
        Registry second;
        loadTools(first, STATEFUL_FIXTURE_ROOT);
        loadTools(second, STATEFUL_FIXTURE_ROOT);
        const auto *a = first.find("test.stateful");
        const auto *b = second.find("test.stateful");
        REQUIRE(a);
        REQUIRE(b);
        retained = a->handler;
        CHECK(a->handler(nlohmann::json::object(), nullptr, nullptr).output == 1);
        CHECK(a->handler(nlohmann::json::object(), nullptr, nullptr).output == 2);
        CHECK(b->handler(nlohmann::json::object(), nullptr, nullptr).output == 1);
    }
    CHECK(retained(nlohmann::json::object(), nullptr, nullptr).output == 3);
    retained = {};
    Registry invalid;
    CHECK_THROWS(loadTools(invalid, STATEFUL_INCOMPLETE_FIXTURE_ROOT));
}

TEST_CASE("stateful module destroys state before unloading its library", "[tool.module]") {
    char path[] = "/tmp/octopus-module-log-XXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    close(fd);
    REQUIRE(setenv("OCTOPUS_STATEFUL_FIXTURE_LOG", path, 1) == 0);
    {
        Registry registry;
        loadTools(registry, STATEFUL_FIXTURE_ROOT);
    }
    std::ifstream input(path);
    std::string events((std::istreambuf_iterator<char>(input)), {});
    unsetenv("OCTOPUS_STATEFUL_FIXTURE_LOG");
    std::remove(path);
    CHECK(events.rfind("create\ndestroy\n", 0) == 0);
    if (events.find("unload") != std::string::npos)
        CHECK(events == "create\ndestroy\nunload\n");
}

TEST_CASE("executor preserves typed failures outside the public envelope") {
    Registry registry;
    REQUIRE(registry.add({"test", "custom", "custom", kSchema, {}, nlohmann::json::object()},
                         [](const auto &, const auto *) {
                             return Outcome::failure(DomainError::make(
                                 "new_error", "Public explanation", "technical details",
                                 FailureCategory::Unavailable));
                         }));
    AllowAllSecurityPolicy policy;
    const auto result =
        Executor(registry, policy).execute({"id", "test.custom", nlohmann::json::object()});
    REQUIRE(result.error);
    CHECK(result.error->category == FailureCategory::Unavailable);
    const auto payload = resultPayload(result);
    CHECK(payload["error"]["code"] == "test.custom.new_error");
    CHECK(payload["error"]["message"] == "Public explanation");
    CHECK_FALSE(payload["error"].contains("category"));
    CHECK_FALSE(payload.contains("evidence"));
}

TEST_CASE("loaded search module supplies canonical proposal keys without executing") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    CHECK(registry.proposalKey({"one", "web.search", {{"query", "q"}, {"country", "br"}}}) ==
          registry.proposalKey(
              {"two",
               "web.search",
               {{"query", "q"}, {"country", "BR"}, {"category", "general"}, {"max_results", 5}}}));
    CHECK_NOTHROW(registry.proposalKey({"bad", "web.search", 42}));
    auto key = registry.find("web.search")->proposal_key;
    REQUIRE(key);
    registry = Registry{};
    CHECK(key({{"query", "q"}}) ==
          key({{"query", "q"}, {"category", "general"}, {"max_results", 5}}));
}

TEST_CASE("invalid failure categories are contract violations") {
    Registry registry;
    REQUIRE(registry.add({"test", "bad", "bad", kSchema, {}, nlohmann::json::object()},
                         [](const auto &, const auto *) {
                             return Outcome::failure(
                                 DomainError::make("bad", "Bad", std::nullopt,
                                                   static_cast<FailureCategory>(99)),
                                 std::nullopt, "unvalidated summary");
                         }));
    AllowAllSecurityPolicy policy;
    const auto result =
        Executor(registry, policy).execute({"id", "test.bad", nlohmann::json::object()});
    REQUIRE(result.error);
    CHECK(result.error->code == "contract_violation");
    CHECK(result.error->category == FailureCategory::Unspecified);
    CHECK_FALSE(result.summary);
}
