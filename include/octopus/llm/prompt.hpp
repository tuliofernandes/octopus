#pragma once

#include "octopus/llm/types.hpp"

#include <string>
#include <vector>

namespace octopus::llm {

struct CompiledPrompt {
    std::string text;
    std::vector<std::string> stop_strings;
};

using CompileResult = Result<CompiledPrompt>;

struct TemplateMessage {
    std::string role;
    std::string content;
    std::vector<tool::Call> tool_calls{};
    std::string tool_call_id{};
};

enum class TemplateReasoningPolicy {
    ModelDefault,
    Disabled,
};

struct ChatTemplateRequest {
    std::vector<TemplateMessage> messages;
    bool add_generation_prompt = true;
    TemplateReasoningPolicy reasoning = TemplateReasoningPolicy::ModelDefault;
    std::vector<tool::Definition> tools{};
};

using TemplateRenderResult = Result<std::string>;

class PromptCompiler {
  public:
    virtual ~PromptCompiler() = default;
    virtual CompileResult compile(const Conversation &conversation) const = 0;
};

class ChatTemplateEngine {
  public:
    virtual ~ChatTemplateEngine() = default;
    /* The engine may borrow request storage only for this blocking call. Results */
    /* own rendered text and never expose backend-native handles or string views. */
    virtual TemplateRenderResult render(const ChatTemplateRequest &request) const = 0;
};

/**
 * Validate generation options and compile the structured conversation using
 * the active model's compiler. The returned prompt owns its text and stops.
 */
CompileResult compilePrompt(const CompletionRequest &request, const PromptCompiler &compiler);

} /* namespace octopus::llm */
