#include "octopus/daemon/resume_monitor.hpp"

#include <ctime>
#include <utility>

namespace octopus::daemon {
namespace {

using namespace std::chrono_literals;
using Nanoseconds = std::chrono::nanoseconds;

constexpr auto sample_period = 1s;
constexpr auto suspend_threshold = 100ms;
constexpr auto max_sample_span = 20ms;

Nanoseconds duration(timespec value) {
    return std::chrono::seconds(value.tv_sec) + Nanoseconds(value.tv_nsec);
}

} /* namespace */

ResumeStamp readSuspendedTime() noexcept {
#ifdef CLOCK_BOOTTIME
    timespec before{}, boot{}, after{};
    if (clock_gettime(CLOCK_MONOTONIC, &before) < 0 || clock_gettime(CLOCK_BOOTTIME, &boot) < 0 ||
        clock_gettime(CLOCK_MONOTONIC, &after) < 0)
        return std::nullopt;

    const auto span = duration(after) - duration(before);
    if (span > max_sample_span)
        return std::nullopt;
    return duration(boot) - (duration(before) + span / 2);
#else
    return std::nullopt;
#endif
}

ResumeState compareResumeSamples(ResumeStamp baseline, ResumeStamp current) noexcept {
    if (!baseline || !current)
        return ResumeState::Unobservable;
    return *current - *baseline >= suspend_threshold ? ResumeState::Resumed
                                                     : ResumeState::Unchanged;
}

bool ResumeDetector::observe(std::optional<std::chrono::nanoseconds> suspended) {
    if (!suspended)
        return false;
    if (!baseline_) {
        baseline_ = suspended;
        return false;
    }
    if (compareResumeSamples(baseline_, suspended) != ResumeState::Resumed)
        return false;
    baseline_ = suspended;
    return true;
}

ResumeMonitor::ResumeMonitor(std::function<void()> on_resume)
    : thread_([this, on_resume = std::move(on_resume)] { run(on_resume); }) {}

ResumeMonitor::~ResumeMonitor() {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    thread_.join();
}

void ResumeMonitor::run(const std::function<void()> &on_resume) {
    ResumeDetector detector;
    detector.observe(readSuspendedTime());
    std::unique_lock<std::mutex> lock(mutex_);
    while (!wake_.wait_for(lock, sample_period, [&] { return stopping_; })) {
        lock.unlock();
        if (detector.observe(readSuspendedTime()))
            on_resume();
        lock.lock();
    }
}

} /* namespace octopus::daemon */
