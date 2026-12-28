#include "solver_internal.hpp"
#include "solver_reduction.hpp"
#include "internal_ast.hpp"
#include "dtessl/version.hpp"

#include <algorithm>

namespace dtessl {
using namespace internal;

std::string_view counterexample_kind_name(CounterexampleKind kind) noexcept {
  switch (kind) {
    case CounterexampleKind::None: return "none";
    case CounterexampleKind::Finite: return "finite";
    case CounterexampleKind::Deadlock: return "deadlock";
    case CounterexampleKind::Lasso: return "lasso";
  }
  return "unknown";
}

TraceResult validate_counterexample(const Program& program,
                                    std::string_view expected_claim,
                                    const SolverLimits& expected_limits,
                                    const ClaimSolveResult& solved,
                                    SolverEncoding encoding) {
  if (program.empty() || solved.status != ClaimSolveStatus::Counterexample ||
      solved.counterexample.empty()) {
    throw Error("counterexample validation requires a Program and witness");
  }
  const auto& impl = *program.implementation();
  const auto batch_limit = resolve_effective_batch_size(expected_limits);
  if (solved.source_digest != impl.source_digest || solved.solver_version != version ||
      solved.claim != expected_claim || solved.limits != expected_limits ||
      solved.profile != expected_limits.profile ||
      solved.effective_max_batch_size != batch_limit ||
      !expected_limits.max_embeddings || !expected_limits.max_depth ||
      !expected_limits.max_round_candidates) {
    throw Error("counterexample does not match the source, version or query");
  }
  const auto claim = std::find_if(
      impl.claims.begin(), impl.claims.end(),
      [&](const ClaimDeclaration& item) { return item.name == expected_claim; });
  if (claim == impl.claims.end() || claim_uses_time(impl, *claim)) {
    throw Error("unknown or time-dependent counterexample Claim");
  }
  validate_fairness(impl, *claim, expected_limits);
  (void)plan_reductions(impl, *claim, expected_limits);
  const auto& frames = solved.counterexample;
  const bool lasso = solved.witness_kind == CounterexampleKind::Lasso;
  if (lasso != solved.loop_start.has_value() ||
      (lasso && *solved.loop_start >= frames.size() - 1U) ||
      (!lasso && frames.size() - 1U > expected_limits.max_depth) ||
      (claim->target_kind == ClaimDeclaration::TargetKind::State &&
       (frames.size() != 1U || solved.witness_kind != CounterexampleKind::Finite))) {
    throw Error("invalid counterexample scope or loop boundary");
  }

  FunctionScope scope(impl.functions, &impl.relations, &impl.types);
  const auto monitor = compile_claim_monitor(*claim);
  const auto specs = compile_obligations(impl);
  if (!monitor || !specs) throw Error("unsupported counterexample property");
  Engine engine = make_claim_initial_engine(program, impl, *claim, encoding);
  const Embedding initial = embedding_of(engine);
  const auto& root = frames.front();
  if (root.depth != 0 || !root.inputs.empty() || !root.transitions.empty() ||
      !root.transition.empty() || !root.delta.empty() || root.embedding != initial ||
      root.embedding_digest != embedding_digest(initial)) {
    throw Error("counterexample does not start at the initial Embedding");
  }

  // Reconstruct the property product along the supplied path only. Neither
  // the discovery graph nor search statistics or free-form detail are trusted.
  ClaimMonitorState empty;
  empty.since_values.resize(monitor->since_slots.size());
  auto state = advance_monitor(*monitor, empty, engine);
  std::vector<ActiveObligation> obligations(specs->size());
  const auto property_active = [&](bool cycle) {
    const auto pending = [cycle](MonitorGoal goal, const ClaimMonitorState& item) {
      return item.phase == MonitorPhase::Waiting &&
             (cycle ? needs_acceptance_cycle(goal) : requires_witness(goal));
    };
    if (solved.violated_property == claim->name) return pending(monitor->goal, state);
    for (std::size_t i = 0; i < specs->size(); ++i) {
      if (solved.violated_property == specs->at(i).use.name &&
          obligations[i].active &&
          pending(specs->at(i).monitor.goal, obligations[i].state)) return true;
    }
    return false;
  };
  bool incomplete_domain = false;
  const auto alphabet = generate_single_candidate_inputs(
      impl, *claim, engine, solved.profile, incomplete_domain);
  TraceResult replayed;
  replayed.rounds.reserve(frames.size() - 1U);
  std::string loop_key;
  bool finite_violation = false;
  std::vector<bool> required(fair_count(expected_limits));
  std::fill_n(required.begin(), expected_limits.weak_fair.size(), true);
  std::vector<bool> taken(required.size());
  for (std::size_t i = 0; i < frames.size(); ++i) {
    const auto& frame = frames[i];
    if (i > 0) {
      if (frame.depth != i || frame.inputs.empty() || frame.inputs.size() > batch_limit) {
        throw Error("invalid counterexample depth or batch size");
      }
      for (const auto& input : frame.inputs) {
        if (std::find(alphabet.begin(), alphabet.end(), input) == alphabet.end()) {
          throw Error("counterexample input outside the selected alphabet");
        }
      }
      const auto before = embedding_of(engine);
      auto round = engine.step_occurrences_at(frame.inputs, i);
      const auto after = embedding_of(engine);
      if (after != frame.embedding || embedding_digest(after) != frame.embedding_digest ||
          diff_embedding(before, after) != frame.delta ||
          round.transitions.size() != frame.inputs.size()) {
        throw Error("counterexample replay diverged at depth " + std::to_string(i));
      }
      std::vector<std::string> paths;
      for (const auto& step : round.transitions) {
        if (step.input != frame.inputs[paths.size()]) {
          throw Error("counterexample input changed on replay");
        }
        paths.push_back(step.transition);
      }
      if (paths != frame.transitions || round_transition_summary(paths) != frame.transition) {
        throw Error("counterexample route mismatch at depth " + std::to_string(i));
      }
      state = advance_monitor_round(*monitor, state, engine, paths);
      obligations = advance_obligations(*specs, obligations, engine, paths);
      replayed.rounds.push_back(std::move(round));
    }
    const auto failed = obligation_with_disposition(
        *specs, obligations, PropertyDisposition::RecordViolation);
    if (state.phase == MonitorPhase::Violated || failed) {
      const auto& property = state.phase == MonitorPhase::Violated
                                 ? claim->name : specs->at(*failed).use.name;
      if (i + 1U != frames.size() || solved.violated_property != property ||
          solved.witness_kind != CounterexampleKind::Finite) {
        throw Error("counterexample misidentifies the first violation");
      }
      finite_violation = true;
    }
    if (lasso && i >= *solved.loop_start) {
      // Frame i stores the edge INTO i. Count only the outgoing loop
      // edges, never the prefix edge that first reached the loop entry.
      if (has_fairness(expected_limits) && i + 1U < frames.size()) {
        const auto enabled = fair_enabled_at(impl, *claim, expected_limits, engine);
        for (std::size_t j = 0; j < required.size(); ++j) {
          required[j] = j < expected_limits.weak_fair.size()
              ? required[j] && enabled[j] : required[j] || enabled[j];
        }
        record_fair_actions(expected_limits, frames[i + 1U].transitions, taken);
      }
      if (!property_active(true)) throw Error("loop does not postpone the property");
      if (i == *solved.loop_start) loop_key = monitor_key(state) + obligation_key(obligations);
    }
  }

  if (lasso) {
    for (std::size_t j = 0; j < required.size(); ++j) {
      if (required[j] && !taken[j]) throw Error("counterexample loop violates fairness");
    }
    if (frames[*solved.loop_start].embedding != frames.back().embedding ||
        loop_key != monitor_key(state) + obligation_key(obligations)) {
      throw Error("counterexample does not close the full product loop");
    }
  } else if (solved.witness_kind == CounterexampleKind::Deadlock) {
    if (incomplete_domain || !property_active(false)) {
      throw Error("deadlock needs an enumerable alphabet and a pending obligation");
    }
    if (!terminal_state_exhausted(impl, *claim, expected_limits, batch_limit, engine)) {
      throw Error("counterexample does not establish a terminal state");
    }
  } else if (!finite_violation) {
    throw Error("counterexample has no property violation");
  }
  replayed.final_state_name = engine.current_state();
  replayed.final_state = engine.values();
  return replayed;
}

TraceResult validate_counterexample(const Program& program,
                                    const ClaimSolveResult& solved,
                                    SolverEncoding encoding) {
  return validate_counterexample(program, solved.claim, solved.limits, solved, encoding);
}

TraceResult replay_counterexample(const Program& program,
                                  const ClaimSolveResult& solved,
                                  SolverEncoding encoding) {
  return validate_counterexample(program, solved, encoding);
}

}  // namespace dtessl
