#pragma once

#include "octopus/llm/backend.hpp"

#include <string_view>
#include <vector>

namespace octopus::llm {

struct ModelCapabilities {
    bool tools = false;
    bool structured_output = false;
    bool reasoning = false;
};

/**
 * Static model metadata used at composition time. The model integration
 * supplies the compiler and parser for this profile.
 */
struct ModelProfile {
    std::string_view default_model_path;
    ModelCapabilities capabilities;
};

using ParseResult = Result<AssistantResponse>;

class AssistantResponseParser {
  public:
    virtual ~AssistantResponseParser() = default;
    virtual ParseResult parse(const RawCompletion &completion) const = 0;

    virtual ParseResult parse(const RawCompletion &completion,
                              const std::vector<tool::Definition> &) const {
        return parse(completion);
    }
};

/**
 * Borrows compiler and parser; both must outlive this integration and any
 * runtime that uses it. The owning model integration keeps them stable.
 */
class ModelIntegration final {
  public:
    ModelIntegration(ModelCapabilities capabilities, const PromptCompiler &compiler,
                     const AssistantResponseParser &parser)
        : capabilities_(capabilities), compiler_(compiler), parser_(parser) {}

    ModelIntegration(const ModelIntegration &) = delete;
    ModelIntegration &operator=(const ModelIntegration &) = delete;
    ModelIntegration(ModelIntegration &&) = delete;
    ModelIntegration &operator=(ModelIntegration &&) = delete;

    const ModelCapabilities &capabilities() const noexcept { return capabilities_; }

    const PromptCompiler &compiler() const noexcept { return compiler_; }

    const AssistantResponseParser &parser() const noexcept { return parser_; }

  private:
    ModelCapabilities capabilities_;
    const PromptCompiler &compiler_;
    const AssistantResponseParser &parser_;
};

} /* namespace octopus::llm */
