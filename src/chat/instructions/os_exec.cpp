#include "octopus/chat/instructions.hpp"

namespace octopus::chat {

std::string osExecGuidance() {
    return "For os.exec, provide one complete shell command in the command string. "
           "Pipes and redirection use /bin/sh syntax. "
           "Example: {\"command\":\"ps aux --sort=-%mem | head -n 11\"}. "
           "Tool failures include an error with code, message and optional details; output may be "
           "absent "
           "or contain partial results. Use tool results as evidence. For os.exec, success means "
           "exit "
           "code zero; nonzero "
           "exit and signal termination are failures. Inspect exit codes and diagnostics; stderr "
           "alone does not indicate failure. "
           "If a command fails, revise your approach for the local "
           "operating system or explain the limitation instead of repeating the same failed call. "
           "Each additional os.exec call must address a specific unresolved part of the user's "
           "request. Choose the simplest command supported by the local OS and bound its output "
           "to the facts needed. Do not rerun a successful command or collect unrelated details "
           "when existing output already answers the request. "
           "After a failure, use the exit code and diagnostic to make a targeted correction; "
           "do not guess flags or cycle through equivalent commands. If it still fails, explain "
           "the limitation unless a clearly different, evidence-based approach is available. "
           "Be decisive about the next useful action, not about unsupported facts. "
           "Once the requested facts are available, stop calling tools and answer. "
           "Never infer success or invent missing output to avoid the tool round limit. ";
}

} /* namespace octopus::chat */
