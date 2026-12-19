#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace octopus::daemon {

using ResumeStamp = std::optional<std::chrono::nanoseconds>;

using ResumeClock = ResumeStamp (*)() noexcept;

ResumeStamp readSuspendedTime() noexcept;
enum class ResumeState { Unchanged, Resumed, Unobservable };

ResumeState compareResumeSamples(ResumeStamp baseline, ResumeStamp current) noexcept;

class ResumeDetector {
  public:
    bool observe(std::optional<std::chrono::nanoseconds> suspended);

  private:
    std::optional<std::chrono::nanoseconds> baseline_;
};

class ResumeMonitor {
  public:
    /* The callback runs on the monitor thread and must return without blocking. */
    explicit ResumeMonitor(std::function<void()> on_resume);
    ~ResumeMonitor();

  private:
    void run(const std::function<void()> &on_resume);

    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread thread_;
};

} /* namespace octopus::daemon */
