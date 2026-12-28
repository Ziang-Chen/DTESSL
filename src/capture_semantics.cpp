#include "trace_semantics.hpp"

#include <algorithm>

// Occurrence-owned capture semantics. State, transition and procedure filters
// are seed relations; procedure membership is never an ownership boundary for
// closure.

namespace dtessl::internal {

namespace {

bool capture_path_matches(const StepResult& selected,
                          std::string_view seed) {
  return seed.find('.') == std::string_view::npos
             ? selected.transition_family == seed
             : selected.transition == seed;
}

bool capture_state_matches(
    const StepResult& step,
    const std::set<std::pair<std::string, std::string>>& seeds) {
  return std::any_of(
      seeds.begin(), seeds.end(), [&](const auto& seed) {
        const auto before = step.before_active_states.find(seed.first);
        const auto after = step.active_states.find(seed.first);
        return (before != step.before_active_states.end() &&
                before->second == seed.second) ||
               (after != step.active_states.end() &&
                after->second == seed.second);
      });
}

bool capture_temporal_target_matches(const CaptureTemporalRule& rule,
                                     const StepResult& step) {
  if (rule.target_kind == CaptureTemporalTargetKind::Transition) {
    return capture_path_matches(step, rule.target);
  }
  const auto active = step.active_states.find(rule.context);
  return active != step.active_states.end() && active->second == rule.target;
}

}  // namespace

bool capture_relation_matches(const TraceSnapshot& trace,
                              const StepResult& step,
                              std::string_view procedure) {
  const bool has_seeds = !trace.captured_states.empty() ||
      !trace.captured_paths.empty() || !trace.captured_procedures.empty();
  if (!has_seeds) return true;
  const bool state = capture_state_matches(step, trace.captured_states);
  const bool path = std::any_of(
      trace.captured_paths.begin(), trace.captured_paths.end(),
      [&](const std::string& seed) {
        return capture_path_matches(step, seed);
      });
  const bool procedure_match = trace.captured_procedures.contains(
      step.procedure.empty() ? std::string(procedure) : step.procedure);
  return state || path || procedure_match;
}

CaptureSelection select_capture_occurrences(
    const TraceSnapshot& seeds,
    const std::vector<ParallelStepResult>& rounds,
    bool include_causal_predecessors,
    bool stream_closed) {
  CaptureSelection result;
  std::vector<const StepResult*> ordered;
  for (const ParallelStepResult& round : rounds) {
    for (const StepResult& step : round.transitions) ordered.push_back(&step);
  }

  std::vector<const StepResult*> anchors;
  for (const StepResult* step : ordered) {
    if (capture_relation_matches(seeds, *step, step->procedure)) {
      anchors.push_back(step);
      result.occurrences.insert(step->id);
    }
  }

  if (seeds.temporal_rule) {
    for (const StepResult* anchor : anchors) {
      CaptureInterval interval;
      interval.anchor_occurrence = anchor->id;
      interval.anchor_round = anchor->round;
      const StepResult* witness = nullptr;
      for (const StepResult* candidate : ordered) {
        if (candidate->round < anchor->round) continue;
        if (capture_temporal_target_matches(*seeds.temporal_rule, *candidate)) {
          witness = candidate;
          break;
        }
      }
      const std::uint64_t end_round = witness != nullptr
          ? witness->round
          : (rounds.empty() ? anchor->round : rounds.back().round);
      for (const StepResult* candidate : ordered) {
        if (candidate->round >= anchor->round &&
            candidate->round <= end_round) {
          result.occurrences.insert(candidate->id);
        }
      }
      if (witness != nullptr) {
        interval.witness_occurrence = witness->id;
        interval.witness_round = witness->round;
        interval.status = CaptureIntervalStatus::Witnessed;
      } else {
        interval.status = stream_closed ? CaptureIntervalStatus::Unresolved
                                        : CaptureIntervalStatus::Pending;
      }
      result.intervals.push_back(std::move(interval));
    }
  }

  if (include_causal_predecessors) {
    bool changed = true;
    while (changed) {
      changed = false;
      for (const StepResult* step : ordered) {
        if (!result.occurrences.contains(step->id)) continue;
        for (const std::string& predecessor : step->causal_predecessors) {
          changed = result.occurrences.insert(predecessor).second || changed;
        }
      }
    }
  }

  for (const StepResult* step : ordered) {
    if (!result.occurrences.contains(step->id)) continue;
    result.rounds.insert(step->round);
    if (!step->procedure.empty()) result.procedures.insert(step->procedure);
  }
  return result;
}

// The complete prefix is captured before filtering. A projected view never
// receives either replay artifact, even when it selects every occurrence.
void project_procedure_capture(TraceSnapshot& snapshot,
                               const CaptureSelection& selection) {
  const bool projected = snapshot.mode == TraceCaptureMode::Projected;
  const bool single = snapshot.procedure_contexts.size() == 1U;
  const auto local_selected = [&](std::string_view field) {
    if (!projected || snapshot.captured_contexts.empty()) return true;
    if (field.find('.') == std::string_view::npos) return true;
    return std::any_of(snapshot.captured_contexts.begin(), snapshot.captured_contexts.end(),
                       [&](const auto& context) { return field.starts_with(context + "."); });
  };
  const auto drop_field = [&](const auto& entry) {
    const std::string_view field = entry.first;
    const auto dot = field.find('.');
    // A singleton exports both P.context.field and context.field.
    if (dot != std::string_view::npos &&
        snapshot.procedure_contexts.contains(field.substr(0, dot))) {
      return !selection.procedures.contains(field.substr(0, dot)) ||
             !local_selected(field.substr(dot + 1));
    }
    return !single || !local_selected(field);
  };
  const auto drop_local = [&](const auto& entry) {
    return !local_selected(entry.first);
  };
  for (ParallelStepResult& round : snapshot.rounds) {
    std::erase_if(round.state, drop_field);
    if (projected) {
      for (StepResult& step : round.transitions) {
        std::erase_if(step.before_state, drop_local);
        std::erase_if(step.state, drop_local);
      }
    }
  }
  if (!snapshot.rounds.empty()) snapshot.final_state = snapshot.rounds.back().state;

  std::erase_if(snapshot.procedure_contexts, [&](const auto& entry) {
    return !selection.procedures.contains(entry.first);
  });
  if (projected) {
    for (auto& [procedure, state] : snapshot.procedure_states) {
      std::erase_if(state, drop_local);
    }
    snapshot.causal_gaps.push_back(
        "projected capture omits decisions outside selected procedures, paths, or contexts");
  }
}

void capture_engine_round(TraceSnapshot& trace, const ParallelStepResult& result,
                          const std::map<std::string, std::string, std::less<>>& active_states,
                          std::string_view procedure) {
  auto belongs = [&](std::string_view field) {
    if (trace.captured_contexts.empty()) return true;
    return std::any_of(trace.captured_contexts.begin(), trace.captured_contexts.end(),
                       [&](const std::string& context) {
                         return context.empty() || field.starts_with(context + ".") ||
                                (active_states.size() == 1U &&
                                 active_states.begin()->first == context &&
                                 field.find('.') == std::string_view::npos);
                       });
  };
  ParallelStepResult captured = result;
  if (trace.mode == TraceCaptureMode::Projected && !trace.temporal_rule) {
    std::erase_if(captured.transitions, [&](const StepResult& step) {
      return !capture_relation_matches(trace, step, procedure);
    });
    if (captured.transitions.empty()) return;
  }
  const auto outside_capture = [&](const auto& entry) { return !belongs(entry.first); };
  std::erase_if(captured.state, outside_capture);
  for (auto& step : captured.transitions) {
    std::erase_if(step.before_state, outside_capture);
    std::erase_if(step.state, outside_capture);
  }
  trace.rounds.push_back(std::move(captured));
  trace.final_state = trace.rounds.back().state;
}

}  // namespace dtessl::internal
