#pragma once

#include "octopus/tool/tool.hpp"

namespace octopus::chat {

class TurnFinalization {
  public:
    void remember(const tool::Result &);
    std::string fallback(bool search_limit) const;

  private:
    void rememberEvidence(const tool::Result &);
    void rememberFailure(const tool::Result &);
    std::vector<std::string> evidence_;
    std::vector<std::string> diagnostics_;
};

} /* namespace octopus::chat */
