#include "runtime_internal.hpp"
#include "internal_ast.hpp"
#include "trace_semantics.hpp"

#include <algorithm>
#include <limits>

namespace dtessl {
using namespace internal;

namespace {

PropertyScope property_scope(const ClaimDeclaration& claim) {
  switch (claim.target_kind) {
    case ClaimDeclaration::TargetKind::Trace: return PropertyScope::Trace;
    case ClaimDeclaration::TargetKind::State: return PropertyScope::State;
    case ClaimDeclaration::TargetKind::Procedure: return PropertyScope::Procedure;
    case ClaimDeclaration::TargetKind::Relation: return PropertyScope::Relation;
  }
  return PropertyScope::Trace;
}

PropertyTruth property_truth(ClaimStatus status) noexcept {
  switch (status) {
    case ClaimStatus::Satisfied: return PropertyTruth::Satisfied;
    case ClaimStatus::Violated: return PropertyTruth::Violated;
    case ClaimStatus::Pending: return PropertyTruth::Pending;
  }
  return PropertyTruth::Pending;
}

ClaimStatus claim_status(const PropertyDecision& decision) {
  switch (decision.disposition) {
    case PropertyDisposition::Admit: return ClaimStatus::Satisfied;
    case PropertyDisposition::RecordViolation:
    case PropertyDisposition::Counterexample: return ClaimStatus::Violated;
    case PropertyDisposition::Defer: return ClaimStatus::Pending;
    case PropertyDisposition::Disable:
    case PropertyDisposition::Reject:
      throw Error("Property disposition cannot be projected as ClaimStatus");
  }
  throw Error("invalid Property disposition");
}

std::vector<ClaimEvaluation> evaluate_trace_claims(
    const Program& source, const TraceSnapshot& trace) {
  const auto& program = *source.implementation();
  FunctionScope function_scope(program.functions, &program.relations, &program.types);
  std::map<std::string, Value, std::less<>> initial_state;
  const auto declaration = std::find_if(
      program.traces.begin(), program.traces.end(),
      [&](const TraceDeclaration& item) { return item.name == trace.name; });
  std::set<std::string, std::less<>> procedures;
  if (declaration != program.traces.end()) procedures = replay_procedure_names(*declaration);
  if (procedures.empty()) {
    initial_state = Engine(source).values();
  } else {
    const bool single = procedures.size() == 1U;
    for (const std::string& procedure : procedures) {
      const Engine initial = Engine::from_procedure(source, procedure);
      for (const auto& [name, value] : initial.values()) {
        initial_state.emplace(procedure + "." + name, value);
        if (single) initial_state.emplace(name, value);
      }
    }
  }
  std::vector<TemporalFrame> frames;
  frames.reserve(trace.rounds.size() + 1U);
  frames.push_back(TemporalFrame{&initial_state, 0U});
  for (const ParallelStepResult& round : trace.rounds) {
    frames.push_back(TemporalFrame{&round.state, round.round});
  }
  std::vector<ClaimEvaluation> results;
  for (const ClaimDeclaration& claim : program.claims) {
    if (claim.target_kind != ClaimDeclaration::TargetKind::Trace ||
        claim.target != trace.name) continue;
    ClaimEvaluation result;
    result.name = claim.name;
    result.trace = trace.name;
    if (claim.count_at_most) {
      std::uint64_t count = 0;
      for (const ParallelStepResult& round : trace.rounds) {
        count += static_cast<std::uint64_t>(std::count_if(
            round.transitions.begin(), round.transitions.end(),
            [&](const StepResult& step) {
              return step.transition == claim.transition ||
                     (claim.transition.find('.') == std::string::npos &&
                      step.transition.starts_with(claim.transition + "."));
            }));
        if (count > claim.limit) {
          result.status = ClaimStatus::Violated;
          result.witness_round = round.round;
          result.detail = "transition count exceeded " + std::to_string(claim.limit);
          break;
        }
      }
      if (result.status != ClaimStatus::Violated) {
        result.status = trace.closed ? ClaimStatus::Satisfied : ClaimStatus::Pending;
        result.detail = trace.closed ? "closed trace stayed within count bound"
                                     : "open trace may still exceed count bound";
      }
    } else {
      std::map<TemporalMemoKey, bool> memo;
      const bool value = evaluate_temporal(claim.property, frames, 0U, memo);
      bool decisive = trace.closed;
      if (!trace.closed && claim.property->kind == TemporalExpr::Kind::Always && !value) {
        decisive = true;
      } else if (!trace.closed &&
                 (claim.property->kind == TemporalExpr::Kind::Eventually ||
                  claim.property->kind == TemporalExpr::Kind::Within) && value) {
        decisive = true;
      } else if (!trace.closed &&
                 claim.property->kind == TemporalExpr::Kind::Within &&
                 frames.size() > claim.property->bound) {
        decisive = true;
      }
      if (!decisive) {
        result.status = ClaimStatus::Pending;
        result.detail = "open trace has no decisive temporal witness yet";
      } else {
        result.status = value ? ClaimStatus::Satisfied : ClaimStatus::Violated;
        result.witness_round = temporal_witness_round(claim.property, frames, value, memo);
        result.detail = value ? "temporal property holds on the typed trace"
                              : "temporal property has a finite counterexample";
      }
    }
    result.status = claim_status(decide_property(
        PropertyUse{claim.name, property_scope(claim), PropertyTrigger::Target,
                    PropertyFailure::Counterexample},
        property_truth(result.status)));
    if (!trace.causal_gaps.empty() && result.status == ClaimStatus::Satisfied) {
      result.status = ClaimStatus::Pending;
      result.detail = "projected trace has causal gaps; satisfaction is not conclusive";
    }
    results.push_back(std::move(result));
  }
  const auto evaluate_obligation = [&](std::string path,
                                       const TemporalExprPtr& property) {
    if (!property) return;
    ClaimEvaluation result;
    result.name = path + ".ensure";
    result.trace = trace.name;
    bool observed = false;
    bool all_hold = true;
    for (std::size_t round_index = 0; round_index < trace.rounds.size();
         ++round_index) {
      const ParallelStepResult& round = trace.rounds[round_index];
      const bool occurred = std::any_of(
          round.transitions.begin(), round.transitions.end(),
          [&](const StepResult& step) { return step.transition == path; });
      if (!occurred) continue;
      observed = true;
      std::map<TemporalMemoKey, bool> memo;
      if (!evaluate_temporal(property, frames, round_index + 1U, memo)) {
        all_hold = false;
        result.witness_round = round.round;
        break;
      }
    }
    if (!observed) return;
    if (!trace.closed) {
      result.status = ClaimStatus::Pending;
      result.detail = "open trace cannot close the transition temporal obligation";
    } else {
      result.status = all_hold ? ClaimStatus::Satisfied : ClaimStatus::Violated;
      result.detail = all_hold
                          ? "all selected transition occurrences satisfy ensure"
                          : "selected transition occurrence violates ensure";
    }
    result.status = claim_status(decide_property(
        PropertyUse{result.name, PropertyScope::Transition,
                    PropertyTrigger::Occurrence, PropertyFailure::Violation},
        property_truth(result.status)));
    if (!trace.causal_gaps.empty() && result.status == ClaimStatus::Satisfied) {
      result.status = ClaimStatus::Pending;
      result.detail = "projected trace has causal gaps; ensure is not conclusive";
    }
    results.push_back(std::move(result));
  };
  for (const Transition& transition : program.transitions) {
    for (const auto& route : transition.routes) {
      evaluate_obligation(transition.path(route), route.obligation);
    }
  }
  return results;
}

}  // namespace

std::vector<ClaimEvaluation> Engine::evaluate_claims(
    std::string_view trace_name, bool close) const {
  return evaluate_trace_claims(program_, captured_trace(trace_name, close));
}

std::vector<ClaimEvaluation> evaluate_named_trace(
    const Program& program, std::string_view name) {
  return evaluate_trace_claims(program, run_named_trace(program, name));
}

std::string_view claim_status_name(ClaimStatus status) noexcept {
  switch (status) {
    case ClaimStatus::Satisfied: return "satisfied";
    case ClaimStatus::Violated: return "violated";
    case ClaimStatus::Pending: return "pending";
  }
  return "unknown";
}

}  // namespace dtessl
