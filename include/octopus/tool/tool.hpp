#pragma once
#include "octopus/core/cancellation.hpp"
#include "octopus/tool/activity.hpp"
#include "octopus/tool/security.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace octopus::infra::os {
class ExecutionContext;
}

namespace octopus::tool {

struct Definition {
    std::string category, name, description;
    nlohmann::json parameters;
    std::vector<std::string> permissions;
    nlohmann::json output_schema;
    /* Trusted tool-owned model guidance, separate from untrusted execution output. */
    std::string guidance{};

    std::string identity() const { return category + "." + name; }
};

Definition loadManifest(const std::filesystem::path &root, const std::string &category,
                        const std::string &name);

struct Call {
    std::string id, identity;
    nlohmann::json arguments;
};
enum class Status { Success, UnknownTool, InvalidArguments, Denied, Failure, Cancelled };

enum class HandlerStatus { Success, Failure, Cancelled };
enum class CommonError {
    UnknownTool,
    InvalidArguments,
    PermissionDenied,
    Cancelled,
    ContractViolation,
    InternalError
};

/**
 * Classification only: the consumer owns retry and turn-continuation policy.
 */
enum class FailureCategory { Unspecified, Unavailable };

/**
 * Untrusted evidence for bounded chat finalization, separate from the tool envelope.
 */
struct Evidence {
    std::string text;
    std::string source_url{};
    std::string title{};
};

struct Error {
    std::string code, message;
    std::optional<std::string> details;
    FailureCategory category = FailureCategory::Unspecified;
    static Error common(CommonError error, std::optional<std::string> details = std::nullopt);
};

struct DomainError {
    /* The executor prefixes this code suffix with the registered tool identity. */
    std::string code, message;
    std::optional<std::string> details;

    FailureCategory category = FailureCategory::Unspecified;

    static DomainError make(std::string code, std::string message,
                            std::optional<std::string> details = std::nullopt,
                            FailureCategory category = FailureCategory::Unspecified) {
        return {std::move(code), std::move(message), std::move(details), category};
    }
};

struct Outcome {
    HandlerStatus status;
    std::optional<nlohmann::json> output;
    std::optional<DomainError> error;
    std::optional<std::string> summary;

    std::vector<Evidence> evidence{};

    static Outcome success(nlohmann::json output,
                           std::optional<std::string> summary = std::nullopt) {
        return {HandlerStatus::Success, std::move(output), std::nullopt, std::move(summary)};
    }

    static Outcome failure(DomainError error, std::optional<nlohmann::json> output = std::nullopt,
                           std::optional<std::string> summary = std::nullopt) {
        return {HandlerStatus::Failure, std::move(output), std::move(error), std::move(summary)};
    }

    static Outcome cancelled(std::optional<nlohmann::json> output = std::nullopt,
                             std::optional<std::string> summary = std::nullopt) {
        return {HandlerStatus::Cancelled, std::move(output), std::nullopt, std::move(summary)};
    }
};

using ActivityLabel = std::function<ActivityDescriptor(const nlohmann::json &)>;

struct Result {
    std::string call_id;
    Status status;
    /* An absent output differs from an explicitly returned JSON null. */
    std::optional<nlohmann::json> output;
    std::optional<Error> error;
    std::optional<std::chrono::steady_clock::duration> duration = std::nullopt;
    std::optional<std::string> summary = std::nullopt;
    std::vector<Evidence> evidence{};
};

/* Serialize status, output and error; correlation and presentation metadata stay outside. */
nlohmann::json resultPayload(const Result &result);

using Handler = std::function<Outcome(const nlohmann::json &, const core::CancellationToken *)>;
using ProgressHandler =
    std::function<Outcome(const nlohmann::json &, const core::CancellationToken *, ActivitySink *)>;
/* Returns an empty string for valid arguments or a diagnostic otherwise. */
using ArgumentValidator = std::function<std::string(const nlohmann::json &)>;

/**
 * Pure, total canonicalization of a proposal, including invalid arguments.
 */
using ProposalKey = std::function<std::string(const nlohmann::json &)>;

struct Entry {
    Definition definition;
    ProgressHandler handler;
    ArgumentValidator validator;
    ArgumentValidator output_validator;
    ActivityLabel label;
    ProposalKey proposal_key{};
};

class Registry {
  public:
    bool add(Definition definition, Handler handler, ArgumentValidator validator = {},
             ActivityLabel label = {}, ProposalKey proposal_key = {});
    bool addProgressive(Definition definition, ProgressHandler handler,
                        ArgumentValidator validator = {}, ActivityLabel label = {},
                        ProposalKey proposal_key = {});
    const Entry *find(const std::string &identity) const;
    std::vector<Definition> definitions() const;
    std::string proposalKey(const Call &) const;

  private:
    std::map<std::string, Entry> entries_;
};

/* Discover manifests and load their accompanying in-process libraries. */
void loadTools(Registry &registry, const std::filesystem::path &root);

class TrustedToolRoot;
void loadTools(Registry &registry, const TrustedToolRoot &root,
               std::shared_ptr<const infra::os::ExecutionContext> context);

class Executor {
  public:
    Executor(const Registry &registry, const SecurityPolicy &policy)
        : registry_(registry), policy_(policy) {}

    Result execute(const Call &call, const core::CancellationToken *cancellation = nullptr,
                   ActivityObserver *observer = nullptr) const;

  private:
    const Registry &registry_;
    const SecurityPolicy &policy_;
};

} /* namespace octopus::tool */
