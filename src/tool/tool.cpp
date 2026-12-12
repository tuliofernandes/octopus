#include "octopus/tool/tool.hpp"

#include "schema.hpp"

#include <exception>
#include <regex>
#include <stdexcept>
#include <utility>

namespace octopus::tool {

namespace {

const char *statusName(Status status) {
    switch (status) {
    case Status::Success:
        return "success";
    case Status::UnknownTool:
        return "unknown_tool";
    case Status::InvalidArguments:
        return "invalid_arguments";
    case Status::Denied:
        return "denied";
    case Status::Failure:
        return "failure";
    case Status::Cancelled:
        return "cancelled";
    }

    return "failure";
}

} /* namespace */

nlohmann::json resultPayload(const Result &result) {
    nlohmann::json payload = {{"status", statusName(result.status)}};
    if (result.output)
        payload["output"] = *result.output;
    if (result.error) {
        payload["error"] = {{"code", result.error->code}, {"message", result.error->message}};
        if (result.error->details)
            payload["error"]["details"] = *result.error->details;
    }
    return payload;
}

bool Registry::add(Definition definition, Handler handler, ArgumentValidator validator,
                   ActivityLabel label, ProposalKey proposal_key) {
    if (!handler)
        return false;
    return addProgressive(
        std::move(definition),
        [handler = std::move(handler)](const auto &args, const auto *cancel, auto *) {
            return handler(args, cancel);
        },
        std::move(validator), std::move(label), std::move(proposal_key));
}

bool Registry::addProgressive(Definition definition, ProgressHandler handler,
                              ArgumentValidator validator, ActivityLabel label,
                              ProposalKey proposal_key) {
    static const std::regex identifier("[a-z][a-z0-9_]*");
    if (!handler || !validPermissions(definition.permissions) ||
        !std::regex_match(definition.category, identifier) ||
        !std::regex_match(definition.name, identifier) || definition.description.empty() ||
        !definition.parameters.is_object() ||
        definition.parameters.value("type", nlohmann::json()) != "object")
        return false;
    try {
        auto generic = compileSchema(definition.parameters);
        auto output = compileSchema(definition.output_schema, false);
        validator = [generic, semantic = std::move(validator)](const auto &args) {
            auto diagnostic = generic(args);
            return diagnostic.empty() && semantic ? semantic(args) : diagnostic;
        };
        const auto identity = definition.identity();
        return entries_
            .emplace(identity,
                     Entry{std::move(definition), std::move(handler), std::move(validator),
                           std::move(output), std::move(label), std::move(proposal_key)})
            .second;
    } catch (const std::exception &) {
        return false;
    }
}

const Entry *Registry::find(const std::string &identity) const {
    const auto it = entries_.find(identity);
    return it == entries_.end() ? nullptr : &it->second;
}

std::vector<Definition> Registry::definitions() const {
    std::vector<Definition> definitions;
    for (const auto &entry : entries_)
        definitions.push_back(entry.second.definition);
    return definitions;
}

std::string Registry::proposalKey(const Call &call) const {
    const auto *entry = find(call.identity);
    if (entry && entry->proposal_key) {
        try {
            return entry->proposal_key(call.arguments);
        } catch (...) {
            /* Invalid proposals still count; semantic callbacks must not bypass containment. */
        }
    }
    return call.arguments.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

Error Error::common(CommonError error, std::optional<std::string> details) {
    switch (error) {
    case CommonError::UnknownTool:
        return {"unknown_tool", "Unknown tool", std::move(details)};
    case CommonError::InvalidArguments:
        return {"invalid_arguments", "Invalid tool arguments", std::move(details)};
    case CommonError::PermissionDenied:
        return {"permission_denied", "Tool permission denied", std::move(details)};
    case CommonError::Cancelled:
        return {"cancelled", "Tool execution cancelled", std::move(details)};
    case CommonError::ContractViolation:
        return {"contract_violation", "Tool contract violation", std::move(details)};
    case CommonError::InternalError:
        return {"internal_error", "Internal tool error", std::move(details)};
    }
    throw std::logic_error("unknown common error");
}

Result Executor::execute(const Call &call, const core::CancellationToken *cancellation,
                         ActivityObserver *observer) const {
    auto common = [&](Status status, CommonError error,
                      std::optional<std::string> details = std::nullopt) {
        return Result{call.id, status, std::nullopt, Error::common(error, std::move(details))};
    };
    const auto *entry = registry_.find(call.identity);
    if (!entry)
        return common(Status::UnknownTool, CommonError::UnknownTool);
    if (cancellation && cancellation->isCancellationRequested())
        return common(Status::Cancelled, CommonError::Cancelled);
    try {
        auto diagnostic = entry->validator(call.arguments);
        if (!diagnostic.empty())
            return common(Status::InvalidArguments, CommonError::InvalidArguments,
                          std::move(diagnostic));
        auto decision = policy_.authorize(entry->definition, call, cancellation);
        if (decision.decision == ApprovalDecision::Cancel ||
            (cancellation && cancellation->isCancellationRequested()))
            return common(Status::Cancelled, CommonError::Cancelled);
        if (decision.decision != ApprovalDecision::Allow)
            return common(Status::Denied, CommonError::PermissionDenied,
                          std::move(decision.reason));
        if (cancellation && cancellation->isCancellationRequested())
            return common(Status::Cancelled, CommonError::Cancelled);
        ActivityStart event{call.id, call.identity, {"Running", call.identity}};
        try {
            if (entry->label)
                event.descriptor = entry->label(call.arguments);
        } catch (...) {
        }
        if (observer) {
            try {
                observer->started(event);
            } catch (...) {
            }
        }
        auto finish = [&](Result result) {
            if (observer) {
                try {
                    observer->finished(event, result);
                } catch (...) {
                }
            }
            return result;
        };

        struct Sink final : ActivitySink {
            ActivityObserver *observer;
            const ActivityStart &event;

            Sink(ActivityObserver *value, const ActivityStart &start)
                : observer(value), event(start) {}

            void update(const ActivityDetail &detail) override {
                if (observer) {
                    try {
                        observer->updated(event, detail);
                    } catch (...) {
                    }
                }
            }
        } sink(observer, event);

        Result result = common(Status::Failure, CommonError::InternalError);
        const auto start = std::chrono::steady_clock::now();
        try {
            if (cancellation && cancellation->isCancellationRequested())
                return finish(common(Status::Cancelled, CommonError::Cancelled));
            auto outcome = entry->handler(call.arguments, cancellation, observer ? &sink : nullptr);
            result.duration = std::chrono::steady_clock::now() - start;
            const bool cancelled = outcome.status == HandlerStatus::Cancelled;
            const bool valid_status = outcome.status == HandlerStatus::Success ||
                                      outcome.status == HandlerStatus::Failure || cancelled;
            std::string violation;
            if (!valid_status)
                violation = "invalid handler status";
            else if (outcome.status == HandlerStatus::Success && (!outcome.output || outcome.error))
                violation = "success requires output and no error";
            else if (outcome.status == HandlerStatus::Failure && !outcome.error)
                violation = "failure requires a domain error";
            else if (cancelled && outcome.error)
                violation = "cancelled outcome cannot include a domain error";
            else if (outcome.error &&
                     (!std::regex_match(outcome.error->code, std::regex("[a-z][a-z0-9_]*")) ||
                      outcome.error->message.empty()))
                violation = "invalid domain error";
            else if (outcome.error && outcome.error->category != FailureCategory::Unspecified &&
                     outcome.error->category != FailureCategory::Unavailable)
                violation = "invalid failure category";
            else if (outcome.output)
                violation = entry->output_validator(*outcome.output);
            if (!violation.empty()) {
                result.status = cancelled ? Status::Cancelled : Status::Failure;
                result.error = Error::common(CommonError::ContractViolation, std::move(violation));
            } else {
                result.summary = std::move(outcome.summary);
                result.output = std::move(outcome.output);
                result.evidence = std::move(outcome.evidence);
                if (cancelled) {
                    result.status = Status::Cancelled;
                    result.error = Error::common(CommonError::Cancelled);
                } else if (outcome.status == HandlerStatus::Failure) {
                    result.status = Status::Failure;
                    result.error =
                        Error{call.identity + "." + outcome.error->code,
                              std::move(outcome.error->message), std::move(outcome.error->details),
                              outcome.error->category};
                } else {
                    result.status = Status::Success;
                    result.error = std::nullopt;
                }
            }
        } catch (const std::exception &error) {
            result.duration = std::chrono::steady_clock::now() - start;
            result.error = Error::common(CommonError::InternalError, error.what());
        } catch (...) {
            result.duration = std::chrono::steady_clock::now() - start;
            result.error = Error::common(CommonError::InternalError);
        }
        return finish(std::move(result));
    } catch (const std::exception &error) {
        return common(Status::Failure, CommonError::InternalError, error.what());
    } catch (...) {
        return common(Status::Failure, CommonError::InternalError);
    }
}

} /* namespace octopus::tool */
