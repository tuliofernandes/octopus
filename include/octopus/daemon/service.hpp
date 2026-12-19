#pragma once

#include "octopus/daemon/resume_monitor.hpp"
#include "octopus/llm/runtime.hpp"

#include <filesystem>
#include <functional>
#include <string>

namespace octopus::daemon {

struct Readiness {
    bool ready;
    std::string device;
    std::string reason;
};

/* Called by the service's single executor, including during worker recovery. */
struct BackendLifecycle {
    std::function<Readiness(const llm::CancellationToken *)> start;
    std::function<bool()> healthy;
    std::function<void(const llm::CancellationToken *)> set_cancellation;
    std::function<void()> stop;
};

int serve(llm::Runtime &runtime, BackendLifecycle backend,
          const std::filesystem::path &tool_resources,
          ResumeClock resume_clock = readSuspendedTime);

} /* namespace octopus::daemon */
