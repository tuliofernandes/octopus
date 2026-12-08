#pragma once

#include "octopus/chat/runtime.hpp"
#include "search_turn_policy.hpp"
#include "turn_finalization.hpp"

namespace octopus::chat {

struct BatchResult {
    bool cancelled = false;
    bool denied = false;
};

BatchResult executeToolBatch(const std::vector<tool::Call> &, llm::Conversation &history,
                             const tool::Registry &, const tool::Executor &, SearchTurnPolicy &,
                             TurnFinalization &, const core::CancellationToken *,
                             tool::ActivityObserver *, const ToolTrace &);

} /* namespace octopus::chat */
