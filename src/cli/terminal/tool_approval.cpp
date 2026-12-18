#include "octopus/cli/tool_approval.hpp"

#include "cli/terminal/text.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

namespace octopus {

namespace {

std::string escapedJson(const nlohmann::json &value) {
    const std::string encoded = value.dump(-1, ' ', true);
    std::string escaped;
    for (char ch : encoded) {
        if (static_cast<unsigned char>(ch) == 0x7f)
            escaped += "\\u007f";
        else
            escaped += ch;
    }
    return escaped;
}

std::string displayCommand(const std::string &command) {
    const std::string encoded = nlohmann::json(command).dump(-1, ' ', true);
    std::string display;
    for (std::size_t i = 1; i + 1 < encoded.size(); ++i) {
        if (encoded[i] == '\\' && i + 2 < encoded.size()) {
            const char next = encoded[++i];
            if (next != '"')
                display += '\\';
            display += next;
        } else if (encoded[i] == '\x7f') {
            display += "\\u007f";
        } else {
            display += encoded[i];
        }
    }
    return display;
}

std::string approvalLine(const std::vector<TerminalRun> &runs,
                         const TerminalCapabilities &capabilities) {
    const auto background = cli_detail::responseBackgroundPrefix(capabilities);
    const auto muted = cli_detail::mutedForegroundPrefix(capabilities);
    const auto prefix = background + muted;
    const auto width = capabilities.columns && *capabilities.columns >= 4
                           ? *capabilities.columns - 1
                           : std::string::npos;
    std::string result = prefix;
    std::size_t column = 0;
    const auto finishLine = [&] {
        if (!background.empty())
            result += "\x1b[K";
        if (capabilities.sgr_attributes)
            result += "\x1b[0m";
    };
    for (const auto &run : runs) {
        std::size_t offset = 0;
        while (offset < run.text.size()) {
            if (column == width) {
                finishLine();
                result += "\n" + prefix;
                column = 0;
            }
            const auto count = std::min(run.text.size() - offset, width - column);
            const auto text = run.text.substr(offset, count);
            if (run.style.code && capabilities.color && capabilities.sgr_attributes) {
                TerminalDocument document{{{{{text, run.style}}}}};
                result += encodeTerminalDocument(document, {true, true}) + prefix;
            } else {
                result += text;
            }
            offset += count;
            column += count;
        }
    }
    finishLine();
    return result;
}

class ScopedNonblockingInput {
  public:
    ScopedNonblockingInput() : flags_(fcntl(STDIN_FILENO, F_GETFL)) {
        active_ = flags_ >= 0 && fcntl(STDIN_FILENO, F_SETFL, flags_ | O_NONBLOCK) == 0;
    }

    ScopedNonblockingInput(const ScopedNonblockingInput &) = delete;
    ScopedNonblockingInput &operator=(const ScopedNonblockingInput &) = delete;

    ~ScopedNonblockingInput() {
        if (active_)
            fcntl(STDIN_FILENO, F_SETFL, flags_);
    }

    bool active() const noexcept { return active_; }

  private:
    int flags_;
    bool active_ = false;
};

bool isCancelled(const core::CancellationToken *token) {
    return token && token->isCancellationRequested();
}

std::string approvalAction(const tool::ApprovalRequest &request,
                           const TerminalCapabilities &capabilities) {
    std::string context;
    if (!request.working_directory.empty()) {
        std::vector<TerminalRun> directory{
            {"Directory " + escapedJson(std::string(request.working_directory)), {}}};
        context = approvalLine(directory, capabilities) + "\n";
    }
    if (request.identity == "os.exec" && request.arguments.is_object() &&
        request.arguments.contains("command") && request.arguments.at("command").is_string()) {
        TerminalTextStyle style;
        style.code = true;
        const auto header = approvalLine({{"Allow ", {}},
                                          {"os.exec", style},
                                          {" tool call to run the following system command?", {}}},
                                         capabilities);
        const auto command = approvalLine(
            {{"$ " + displayCommand(request.arguments.at("command")), {}}}, capabilities);
        return header + "\n" + context + command + "\n";
    }
    return approvalLine(
               {{"Allow tool " + escapedJson(request.identity) + " to run with these arguments?",
                 {}}},
               capabilities) +
           "\n" + context + approvalLine({{escapedJson(request.arguments), {}}}, capabilities) +
           "\n";
}

std::string approvalAnswerPrompt(const TerminalCapabilities &capabilities) {
    return approvalLine({{"[y/N]: ", {}}}, capabilities);
}

} /* namespace */

tool::ApprovalDecision ApprovalBridge::request(const tool::ApprovalRequest &request,
                                               const core::CancellationToken *token) const {
    if (isCancelled(token))
        return tool::ApprovalDecision::Cancel;
    return callback_ ? callback_(request, token) : tool::ApprovalDecision::Deny;
}

std::string formatApprovalRequest(const tool::ApprovalRequest &request,
                                  const TerminalCapabilities &capabilities) {
    return approvalAction(request, capabilities) + approvalAnswerPrompt(capabilities);
}

tool::ApprovalDecision
TerminalApprovalRequester::request(const tool::ApprovalRequest &request,
                                   const core::CancellationToken *token) const {
    if (isCancelled(token))
        return tool::ApprovalDecision::Cancel;
    if (!interactive_ || &in_ != &std::cin || &out_ != &std::cout || !isatty(STDIN_FILENO) ||
        !isatty(STDOUT_FILENO))
        return tool::ApprovalDecision::Deny;

    std::string action, answer_prompt;
    try {
        action = approvalAction(request, capabilities_);
        answer_prompt = approvalAnswerPrompt(capabilities_);
    } catch (...) {
        return tool::ApprovalDecision::Deny;
    }
    renderer_.beginApproval();
    out_ << action << std::flush;
    if (!out_)
        return tool::ApprovalDecision::Deny;

    /**
     * Discard queued input once the action is visible. Display the answer
     * prompt only after opening this request's response window.
     */
    const int flushed = tcflush(STDIN_FILENO, TCIFLUSH);
    if (isCancelled(token))
        return tool::ApprovalDecision::Cancel;
    if (flushed != 0)
        return tool::ApprovalDecision::Deny;

    out_ << answer_prompt << cli_detail::responseBackgroundPrefix(capabilities_)
         << cli_detail::mutedForegroundPrefix(capabilities_) << std::flush;
    if (!out_)
        return tool::ApprovalDecision::Deny;

    tool::ApprovalDecision decision = tool::ApprovalDecision::Deny;
    {
        /**
         * stdin and stdout can share file status flags, so change them only while reading.
         */
        ScopedNonblockingInput input_mode;
        std::string answer;
        bool too_long = false;
        while (input_mode.active()) {
            if (isCancelled(token)) {
                decision = tool::ApprovalDecision::Cancel;
                break;
            }
            pollfd descriptor{STDIN_FILENO, POLLIN, 0};
            const int ready = poll(&descriptor, 1, 100);
            if (ready < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (!ready)
                continue;
            if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))
                break;
            char byte;
            const ssize_t size = read(STDIN_FILENO, &byte, 1);
            if (size <= 0) {
                if (size < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
                    continue;
                break;
            }
            if (byte == '\n') {
                if (isCancelled(token))
                    decision = tool::ApprovalDecision::Cancel;
                else if (!too_long &&
                         (answer == "y" || answer == "Y" || answer == "yes" || answer == "YES"))
                    decision = tool::ApprovalDecision::Allow;
                break;
            }
            if (answer.size() < 16)
                answer.push_back(byte);
            else
                too_long = true;
        }
    }
    if (capabilities_.sgr_attributes)
        out_ << "\x1b[0m";
    if (decision != tool::ApprovalDecision::Allow)
        out_ << '\n' << std::flush;
    if (!out_)
        return tool::ApprovalDecision::Deny;
    if (show_spinner_ && decision != tool::ApprovalDecision::Cancel)
        renderer_.startSpinner();
    return decision;
}

} /* namespace octopus */
