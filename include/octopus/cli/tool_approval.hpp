#pragma once

#include "octopus/cli/terminal_renderer.hpp"
#include "octopus/tool/security.hpp"

#include <functional>
#include <iosfwd>
#include <string>
#include <utility>

namespace octopus {

/**
 * Approval values borrow the request and token for one synchronous call only.
 */
class ApprovalBridge final : public tool::ApprovalRequester {
  public:
    using Callback = std::function<tool::ApprovalDecision(const tool::ApprovalRequest &,
                                                          const core::CancellationToken *)>;

    class Guard {
      public:
        explicit Guard(ApprovalBridge &bridge) : bridge_(bridge) {}

        Guard(const Guard &) = delete;
        Guard &operator=(const Guard &) = delete;

        ~Guard() { bridge_.callback_ = {}; }

      private:
        ApprovalBridge &bridge_;
    };

    Guard attach(Callback callback) {
        callback_ = std::move(callback);
        return Guard(*this);
    }

    tool::ApprovalDecision request(const tool::ApprovalRequest &request,
                                   const core::CancellationToken *token) const override;

  private:
    Callback callback_;
};

/**
 * All dynamic fields are escaped and the complete arguments remain visible.
 */
std::string formatApprovalRequest(const tool::ApprovalRequest &request,
                                  const TerminalCapabilities &capabilities = {});

class TerminalApprovalRequester final : public tool::ApprovalRequester {
  public:
    TerminalApprovalRequester(std::istream &in, std::ostream &out, TranscriptRenderer &renderer,
                              bool interactive, bool show_spinner = false,
                              TerminalCapabilities capabilities = {})
        : in_(in), out_(out), renderer_(renderer), interactive_(interactive),
          show_spinner_(show_spinner), capabilities_(std::move(capabilities)) {}

    tool::ApprovalDecision request(const tool::ApprovalRequest &request,
                                   const core::CancellationToken *token) const override;

  private:
    std::istream &in_;
    std::ostream &out_;
    TranscriptRenderer &renderer_;
    bool interactive_;
    bool show_spinner_;
    TerminalCapabilities capabilities_;
};

} /* namespace octopus */
