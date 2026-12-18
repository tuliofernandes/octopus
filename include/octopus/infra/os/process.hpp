#pragma once

#include "octopus/core/cancellation.hpp"

#include <functional>
#include <optional>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

namespace octopus::infra::os {

class ExecutionContext {
  public:
    explicit ExecutionContext(const std::string &cwd);
    ~ExecutionContext();
    ExecutionContext(const ExecutionContext &) = delete;
    ExecutionContext &operator=(const ExecutionContext &) = delete;

    static bool supported() noexcept;
    bool matches() const noexcept;

    int descriptor() const noexcept { return descriptor_; }

    const std::string &directory() const noexcept { return directory_; }

    const std::vector<std::string> &environment() const noexcept { return environment_; }

  private:
    std::string directory_;
    std::vector<std::string> environment_;
    int descriptor_ = -1;
};

struct ProcessRequest {
    std::string program;
    std::vector<std::string> args;
    const ExecutionContext *context = nullptr;
};

enum class ProcessStream { Stdout, Stderr };
using OutputObserver = std::function<void(ProcessStream, std::string)>;

struct ProcessOutput {
    std::optional<int> exit_code, signal;
    std::string stdout_text, stderr_text;
    bool stdout_truncated = false, stderr_truncated = false;
    bool capture_incomplete = false, cancelled = false;
};

struct ProcessError {
    std::string operation;
    std::error_code code;
    std::string detail;
};

using ProcessResult = std::variant<ProcessOutput, ProcessError>;
ProcessResult runProcess(const ProcessRequest &, const core::CancellationToken *,
                         const OutputObserver &observer = {});

} /* namespace octopus::infra::os */
