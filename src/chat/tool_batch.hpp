#pragma once

#include "search_turn_policy.hpp"

#include <cstddef>
#include <functional>

namespace octopus::chat {

enum class BatchStatus { Dispatched, RoundLimit, Cancelled, Denied };

class ToolDispatch {
  public:
    using Accepted = std::function<void(const std::vector<tool::Call> &)>;
    using ResultSink = std::function<void(const tool::Call &, const tool::Result &)>;

    ToolDispatch(const tool::Registry &registry, const tool::Executor &executor,
                 std::size_t round_limit, std::size_t &next_id)
        : registry_(registry), executor_(executor), search_policy_(registry),
          round_limit_(round_limit), next_id_(next_id) {}

    const SearchTurnPolicy &searchPolicy() const { return search_policy_; }

    bool roundLimitReached() const { return rounds_ >= round_limit_; }

    /**
     * Report accepted calls with session IDs before execution, then report each
     * result synchronously before processing the next call, including calls
     * skipped after denial or cancellation.
     */
    BatchStatus dispatch(std::vector<tool::Call> &, const core::CancellationToken *,
                         tool::ActivityObserver *, const Accepted &, const ResultSink &);

  private:
    const tool::Registry &registry_;
    const tool::Executor &executor_;
    SearchTurnPolicy search_policy_;
    std::size_t round_limit_;
    std::size_t &next_id_;
    std::size_t rounds_ = 0;
};

} /* namespace octopus::chat */
