#include "solver_expansion.hpp"
#include "solver_internal.hpp"
#include "solver_reduction.hpp"

#include <algorithm>
#include <deque>

namespace dtessl::internal {
namespace {

// Resolve a possible race in this state by executing both orders. A guard
// failure in either order means the alternative must be backtracked.
bool diamond(const ExpandedRoundStep& a, const ExpandedRoundStep& b) {
  Engine ab = a.successor, ba = b.successor;
  try {
    (void)ab.step_occurrences_at(b.inputs, ab.current_round() + 1U);
    (void)ba.step_occurrences_at(a.inputs, ba.current_round() + 1U);
  } catch (const Error&) {
    return false;
  }
  return ab.current_states() == ba.current_states() && ab.values() == ba.values();
}

using Steps = std::vector<ExpandedRoundStep>;
using Choices = std::set<std::string>;
struct Prefix {
  Engine state;
  std::string first;
};

struct Probe {
  const Program::Impl& program;
  const ClaimDeclaration& claim;
  const ReductionPlan& plan;
  ClaimSolveResult& result;
  std::deque<Prefix> pending;
  std::set<std::vector<std::uint8_t>> visited;

  // Search the concrete prefixes which avoid the current backtrack set.
  // The first conflicting event on any such prefix adds the schedule's
  // first action to the backtrack set at the branch point.
  std::string race(const Choices& selected, const Steps& root, bool& exhausted) {
    pending.clear();
    visited.clear();
    Steps next;
    const Steps* enabled = &root;
    std::string first;
    for (;;) {
      // Fail closed if a later guard ever invalidates the predicted set.
      const auto retained =
          std::count_if(enabled->begin(), enabled->end(),
                        [&](const auto& step) { return selected.contains(step.summary); });
      if (static_cast<std::size_t>(retained) != selected.size()) {
        exhausted = true;
        return {};
      }
      for (const auto& b : *enabled) {
        if (selected.contains(b.summary)) continue;
        if (result.dpor_probes >= result.limits.max_dpor_probes) {
          exhausted = true;
          return {};
        }
        ++result.dpor_probes;
        const auto& branch = first.empty() ? b.summary : first;
        // An infinite prefix avoiding the chosen set can itself be a
        // liveness violation. Only postpone strictly progressing steps.
        if (plan.liveness && !plan.progress.contains(b.summary)) return branch;
        for (const auto& a : *enabled) {
          if (!selected.contains(a.summary)) continue;
          if (plan.dependencies.at(a.summary).conflicts_with(plan.dependencies.at(b.summary)) &&
              !diamond(a, b))
            return branch;
        }
        // All selected actions remain enabled by the diamond check.
        // Time and history are excluded, so exact state equality suffices.
        if (visited.insert(encode_embedding(embedding_of(b.successor))).second) {
          pending.push_back({b.successor, branch});
        }
      }
      if (pending.empty()) return {};
      auto prefix = std::move(pending.front());
      pending.pop_front();
      first = std::move(prefix.first);
      EnumerationStatus status;
      next = enumerate_rounds(program, claim, result.profile, 1U,
                              result.limits.max_round_candidates, prefix.state, status);
      if (status.fatal_error || status.candidate_limited || status.parameterized_inputs) {
        exhausted = true;
        return {};
      }
      enabled = &next;
    }
  }
};

}  // namespace

void reduce_dynamic(const Program::Impl& program, const ClaimDeclaration& claim,
                    const ReductionPlan& plan, Steps& steps, ClaimSolveResult& result) {
  const auto selectable = [&](const std::string& name) {
    return plan.progress.contains(name) && plan.invisible.contains(name);
  };
  const auto seed = std::find_if(steps.begin(), steps.end(),
                                 [&](const auto& a) { return selectable(a.summary); });
  if (seed == steps.end()) return;
  Choices selected{seed->summary};
  Probe probe{program, claim, plan, result, {}, {}};
  while (selected.size() < steps.size()) {
    bool exhausted = false;
    const auto race = probe.race(selected, steps, exhausted);
    if (exhausted) {
      ++result.dpor_fallbacks;
      return;  // A probe budget never truncates ordinary exploration.
    }
    if (race.empty()) {
      result.dpor_pruned_edges += std::erase_if(
          steps, [&](const auto& step) { return !selected.contains(step.summary); });
      return;
    }
    ++result.dpor_backtracks;
    if (!selectable(race)) return;
    selected.insert(race);
  }
}

}  // namespace dtessl::internal
