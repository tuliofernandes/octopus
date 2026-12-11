#pragma once

#include "octopus/tool/tool.hpp"

#include <regex>
#include <stdexcept>

namespace octopus::eval {

using Json = nlohmann::json;

inline tool::Definition definitionFor(const Json &suite, const Json &fixture) {
    if (fixture.contains("manifest_tool")) {
        const auto &identity = fixture.at("manifest_tool");
        return tool::loadManifest(OCTOPUS_EVAL_TOOL_ROOT, identity.at(0), identity.at(1));
    }
    const auto &spec = suite.at("tool");
    return {spec.at("category"), spec.at("name"), spec.at("description"), spec.at("parameters"), {},
            spec.at("returns")};
}

inline bool matchesPattern(const std::string &text, const std::string &pattern) {
    return std::regex_search(text, std::regex(pattern, std::regex::icase));
}

inline bool matchesArguments(const Json &attempt, const Json &actual) {
    if (!attempt.contains("argument_pattern"))
        return actual == attempt.at("arguments");

    const auto &expected = attempt.at("arguments");
    if (expected.size() != 1)
        throw std::runtime_error("argument_pattern requires one expected argument");
    const auto value = actual.find(expected.begin().key());
    return value != actual.end() && value->is_string() &&
           matchesPattern(value->get<std::string>(), attempt.at("argument_pattern"));
}

inline tool::Outcome simulate(const Json &result, const std::string &identity) {
    const auto &status = result.at("status");
    if (status == "success")
        return tool::Outcome::success(result.at("output"));
    if (status == "cancelled")
        return tool::Outcome::cancelled();
    if (status == "failure") {
        const auto &error = result.at("error");
        const auto code = error.at("code").get<std::string>();
        if (code.rfind(identity + ".", 0) == 0) {
            std::optional<Json> output;
            if (result.contains("output"))
                output = result.at("output");
            return tool::Outcome::failure(
                tool::DomainError::make(code.substr(identity.size() + 1), error.at("message")),
                std::move(output));
        }
    }
    throw std::runtime_error("invalid simulated result: " + result.dump());
}

inline tool::Outcome unexpectedCall() {
    return tool::Outcome::failure(
        tool::DomainError::make("unexpected_arguments", "Unexpected simulated call"));
}

} /* namespace octopus::eval */
