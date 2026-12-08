#pragma once

#include "octopus/core/cancellation.hpp"

#include <functional>
#include <optional>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

namespace octopus::infra::os {

struct ProcessRequest {
    std::string program;
    std::vector<std::string> args;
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
