#include "octopus/llm/prompt.hpp"

namespace octopus::llm {

CompileResult compilePrompt(const CompletionRequest &request, const PromptCompiler &compiler) {
    const auto validation = validateGenerationOptions(request.generation);
    if (!validation.ok) {
        return CompileResult::failure(validation.error);
    }

    auto compiled = compiler.compile(request.conversation);
    if (!compiled.hasValue()) {
        return CompileResult::failure(compiled.error().empty() ? "prompt compilation failed"
                                                               : compiled.error());
    }
    return compiled;
}

} /* namespace octopus::llm */
