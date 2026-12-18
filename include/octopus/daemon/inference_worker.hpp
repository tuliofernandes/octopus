#pragma once

#include "octopus/llm/backend.hpp"

#include <chrono>
#include <memory>
#include <string>

namespace octopus::daemon {

struct WorkerReadiness {
    bool ready = false;
    std::string device;
    std::string reason;
};

struct InferenceWorkerDeadlines {
    std::chrono::milliseconds startup{120000};
    std::chrono::milliseconds operation{120000};
    std::chrono::milliseconds cancellation{1000};
    std::chrono::milliseconds shutdown{5000};
};

/**
 * Owns an inference process. Calls and lifecycle operations are serialized by
 * the runtime executor. This adapter can remain referenced across restarts.
 */
class InferenceWorker final : public llm::InferenceBackend, public llm::ChatTemplateEngine {
  public:
    InferenceWorker(std::string executable, std::string absolute_model_path, int gpu_layers = 99,
                    InferenceWorkerDeadlines deadlines = {});
    ~InferenceWorker() override;

    WorkerReadiness start(const llm::CancellationToken *cancellation = nullptr);
    bool alive();
    void stop() noexcept;
    void setTurnCancellation(const llm::CancellationToken *cancellation) noexcept;

    llm::TemplateRenderResult render(const llm::ChatTemplateRequest &request) const override;
    llm::InferenceResult generate(const llm::CompiledPrompt &prompt,
                                  const llm::GenerationOptions &generation,
                                  const llm::CancellationToken *cancellation,
                                  llm::CompletionSink *sink) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

int runInferenceWorker();

} /* namespace octopus::daemon */
