#pragma once

#include "octopus/tool/tool.hpp"

#include <map>

namespace octopus::chat {

struct ToolAdmission {
    std::optional<tool::Result> rejection;
    bool notify_activity = false;
};

/**
 * Search containment belongs to chat; tools classify their own failures.
 */
class SearchTurnPolicy {
  public:
    explicit SearchTurnPolicy(const tool::Registry &registry)
        : registry_(registry), enabled_(registry.find("web.search") != nullptr) {}

    bool enabled() const { return enabled_; }

    std::size_t remaining() const { return 2 - proposals_; }

    bool exhausted() const { return enabled_ && remaining() == 0; }

    ToolAdmission admit(const tool::Call &, const core::CancellationToken *);
    void observe(const tool::Call &, const tool::Result &);

    const std::optional<std::string> &terminalMessage() const { return terminal_message_; }

    std::vector<tool::Definition> availableTools(bool finalizing) const;

  private:
    const tool::Registry &registry_;
    bool enabled_;
    std::size_t proposals_ = 0;
    std::map<std::string, std::string> previous_;
    std::optional<std::string> terminal_message_;
};

} /* namespace octopus::chat */
