#pragma once

#include "octopus/llm/prompt.hpp"

namespace octopus::llm {

/**
 * Executes a compiled prompt synchronously. Prompt, options, cancellation token
 * and sink are borrowed only for generate(). A null sink requests buffered
 * output. Sink callbacks run on the calling thread and receive text previews.
 * The returned completion owns its text and is authoritative after stop or
 * loop handling. A cancelled completion may contain partial text.
 *
 * Callers serialize access to an instance and keep it alive until generate()
 * returns, including during callbacks.
 */
class InferenceBackend {
  public:
    virtual ~InferenceBackend() = default;
    virtual InferenceResult generate(const CompiledPrompt &prompt,
                                     const GenerationOptions &generation,
                                     const CancellationToken *cancellation,
                                     CompletionSink *sink) = 0;
};

} /* namespace octopus::llm */
