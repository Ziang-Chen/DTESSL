#include "internal_ast.hpp"

// High-performance semantic search layer. The Solver owns transition expansion
// and Claim counterexample search; runtime.cpp owns execution, procedure
// persistence, replay and capture.

namespace dtessl {
using namespace internal;

namespace {

Embedding embedding_of(const Engine& engine) {
  return Embedding{engine.current_states(), engine.values()};
}

bool guard_disabled_error(const Error& error) {
  return std::string_view(error.what()).starts_with(
      "no transition accepts event '");
}

bool singleton_post_guard_rejected(const Error& error) {
  const std::string_view text(error.what());
  return text.find("leaves its finite domain") != std::string_view::npos ||
         text.starts_with("invariant failed in state '");
}

bool batch_admission_rejected(const Error& error) {
  const std::string_view text(error.what());
  return singleton_post_guard_rejected(error) ||
         text.starts_with("parallel transitions write the same field '") ||
         text.starts_with("equal merge disagrees for field '") ||
         text.starts_with("parallel transitions choose different states for @");
}

std::string round_transition_summary(std::span<const std::string> transitions) {
  if (transitions.empty()) return {};
  if (transitions.size() == 1U) return transitions.front();
  std::string summary;
  for (std::size_t index = 0; index < transitions.size(); ++index) {
    if (index != 0U) summary += " | ";
    summary += transitions[index];
  }
  return summary;
}

std::size_t resolve_effective_batch_size(const SolverLimits& limits) {
  const bool bag_profile =
      limits.profile == SolverExplorationProfile::AtomicTransitionBag ||
      limits.profile == SolverExplorationProfile::AtomicEventBag;
  if (!bag_profile) {
    if (limits.max_batch_size > 1U) {
      throw Error(
          "single-input Solver profile requires max_batch_size <= 1");
    }
    return 1U;
  }
  const std::size_t resolved =
      limits.max_batch_size == 0U ? 2U : limits.max_batch_size;
  if (resolved > event_batch_size_limit) {
    throw Error("Solver max_batch_size exceeds event_batch_size_limit");
  }
  return resolved;
}

bool observes_round(const ExprPtr& expression) {
  if (!expression) return false;
  if (expression->kind == Expr::Kind::Name && expression->text == "round") {
    return true;
  }
  if (observes_round(expression->left) || observes_round(expression->right) ||
      observes_round(expression->third)) {
    return true;
  }
  if (std::any_of(expression->children.begin(), expression->children.end(),
                  observes_round)) {
    return true;
  }
  if (std::any_of(expression->clauses.begin(), expression->clauses.end(),
                  [](const ComprehensionClause& clause) {
                    return observes_round(clause.expression);
                  })) {
    return true;
  }
  return std::any_of(expression->arms.begin(), expression->arms.end(),
                     [](const MatchArm& arm) {
                       return observes_round(arm.body);
                     });
}

bool observes_round(const TemporalExprPtr& expression) {
  if (!expression) return false;
  return observes_round(expression->atom) || observes_round(expression->left) ||
         observes_round(expression->right);
}

bool action_observes_round(const std::shared_ptr<ActionExpr>& action) {
  if (!action) return false;
  if (std::any_of(action->arguments.begin(), action->arguments.end(),
                  [](const ExprPtr& expression) {
                    return observes_round(expression);
                  })) {
    return true;
  }
  return std::any_of(action->children.begin(), action->children.end(),
                     action_observes_round);
}

bool targets_observe_round(const std::vector<TransitionTarget>& targets) {
  for (const TransitionTarget& target : targets) {
    for (const Assignment& assignment : target.assignments) {
      if (observes_round(assignment.value)) return true;
    }
  }
  return false;
}

bool program_observes_round(const Program::Impl& program) {
  for (const State& state : program.states) {
    if (std::any_of(state.invariants.begin(), state.invariants.end(),
                    [](const ExprPtr& expression) {
                      return observes_round(expression);
                    })) {
      return true;
    }
  }
  for (const Transition& transition : program.transitions) {
    const auto relation_observes_round =
        [](const std::vector<RelationConstraint>& constraints) {
      return std::any_of(constraints.begin(), constraints.end(),
                         [](const RelationConstraint& constraint) {
                           return observes_round(constraint.condition);
                         });
    };
    if (observes_round(transition.condition) ||
        observes_round(transition.obligation) ||
        observes_round(transition.optimized_score) ||
        targets_observe_round(transition.to) ||
        action_observes_round(transition.action) ||
        relation_observes_round(transition.relation_constraints)) {
      return true;
    }
    for (const TransitionAlternative& alternative : transition.alternatives) {
      if (observes_round(alternative.condition) ||
          observes_round(alternative.obligation) ||
          targets_observe_round(alternative.to) ||
          action_observes_round(alternative.action) ||
          relation_observes_round(alternative.relation_constraints)) {
        return true;
      }
    }
  }
  return false;
}

struct ExpandedRoundStep {
  std::string summary;
  std::vector<std::string> transitions;
  std::vector<OccurrenceInput> inputs;
  EmbeddingDelta delta;
  Engine successor;
};

struct CachedOutgoingEdge {
  std::size_t target_embedding{0};
  std::string summary;
  std::vector<std::string> transitions;
  std::vector<OccurrenceInput> inputs;
  EmbeddingDelta delta;
};

struct CachedEmbeddingExpansion {
  bool expanded{false};
  bool parameterized_inputs{false};
  bool candidate_limited{false};
  std::optional<std::string> fatal_error;
  std::vector<CachedOutgoingEdge> edges;
};

struct BaseGraphCacheKey {
  int entry_kind{0};
  std::string entry_target;
  SolverExplorationProfile profile{SolverExplorationProfile::SingleTransition};
  std::size_t max_batch_size{1};
  std::size_t max_round_candidates{4096};

  friend bool operator<(const BaseGraphCacheKey& left,
                        const BaseGraphCacheKey& right) {
    return std::tie(left.entry_kind, left.entry_target, left.profile,
                    left.max_batch_size, left.max_round_candidates) <
           std::tie(right.entry_kind, right.entry_target, right.profile,
                    right.max_batch_size, right.max_round_candidates);
  }
};

struct BaseGraphCache {
  EmbeddingStore embeddings;
  std::vector<Engine> engines;
  std::vector<CachedEmbeddingExpansion> expansions;
};

struct TransitionObligationSpec {
  std::string trigger;
  PropertyUse use;
  ClaimMonitorSpec monitor;
};

struct ActiveObligation {
  bool active{false};
  ClaimMonitorState state;
};

std::string obligation_key(const std::vector<ActiveObligation>& obligations) {
  std::string result;
  for (const ActiveObligation& obligation : obligations) {
    result += obligation.active ? "|1:" : "|0:";
    if (obligation.active) result += monitor_key(obligation.state);
  }
  return result;
}

std::vector<ActiveObligation> advance_obligations(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& previous, const Engine& successor,
    std::span<const std::string> transitions) {
  std::vector<ActiveObligation> current = previous;
  for (std::size_t index = 0; index < specs.size(); ++index) {
    const TransitionObligationSpec& spec = specs[index];
    ActiveObligation& item = current[index];
    const bool triggered = std::any_of(
        transitions.begin(), transitions.end(),
        [&](const std::string& selected) {
          return transition_matches(selected, spec.trigger);
        });
    if (item.active) {
      item.state = advance_monitor_round(spec.monitor, item.state, successor,
                                         transitions);
      if (item.state.phase == MonitorPhase::Satisfied) item.active = false;
    }
    if (triggered && !item.active) {
      ClaimMonitorState empty;
      empty.since_values.assign(spec.monitor.since_slots.size(), 0U);
      item.state =
          advance_monitor_round(spec.monitor, empty, successor, transitions);
      item.active = item.state.phase != MonitorPhase::Satisfied;
    }
  }
  return current;
}

bool obligation_has_disposition(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& obligations,
    PropertyDisposition disposition) {
  for (std::size_t index = 0; index < obligations.size(); ++index) {
    if (obligations[index].active &&
        obligations[index].state.phase == MonitorPhase::Violated &&
        decide_property(specs[index].use, PropertyTruth::Violated).disposition ==
            disposition) {
      return true;
    }
  }
  return false;
}

bool pending_liveness_obligation(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& obligations) {
  for (std::size_t index = 0; index < specs.size(); ++index) {
    if (obligations[index].active &&
        obligations[index].state.phase == MonitorPhase::Waiting &&
        needs_acceptance_cycle(specs[index].monitor.goal)) return true;
  }
  return false;
}

Engine make_claim_initial_engine(const Program& program,
                                 const Program::Impl& impl,
                                 const ClaimDeclaration& claim,
                                 SolverEncoding encoding) {
  if (claim.target_kind == ClaimDeclaration::TargetKind::Procedure) {
    return Engine::from_procedure(program, claim.target, encoding);
  }
  if (claim.target_kind == ClaimDeclaration::TargetKind::State) {
    const State& state = find_state(impl, claim.target);
    return Engine(program, {{state.context, state.name}}, encoding);
  }
  return Engine(program, encoding);
}

std::optional<std::vector<std::map<std::string, Value, std::less<>>>>
enumerate_parameter_tuples(const std::vector<Parameter>& parameters,
                           const TypeRegistry& types) {
  std::vector<std::map<std::string, Value, std::less<>>> tuples(1U);
  for (const Parameter& parameter : parameters) {
    const std::optional<std::vector<Value>> domain =
        generate_static_constraint_domain(parameter.type, types);
    if (!domain || domain->empty() ||
        tuples.size() > finite_domain_value_limit / domain->size()) {
      return std::nullopt;
    }
    std::vector<std::map<std::string, Value, std::less<>>> expanded;
    expanded.reserve(tuples.size() * domain->size());
    for (const auto& fields : tuples) {
      for (const Value& value : *domain) {
        auto item = fields;
        item.emplace(parameter.name, value);
        expanded.push_back(std::move(item));
      }
    }
    tuples = std::move(expanded);
  }
  return tuples;
}

std::vector<OccurrenceInput> generate_single_candidate_inputs(
    const Program::Impl& program, const ClaimDeclaration& claim,
    const Engine& base_engine, SolverExplorationProfile profile,
    bool& parameterized_inputs) {
  std::vector<OccurrenceInput> candidates;
  const std::string target_procedure =
      claim.target_kind == ClaimDeclaration::TargetKind::Procedure
          ? claim.target
          : std::string{};
  const std::string target_context = base_engine.initial_context();
  const bool event_mode =
      profile == SolverExplorationProfile::OpenEvent ||
      profile == SolverExplorationProfile::AtomicEventBag;

  if (!event_mode) {
    for (const Transition& transition : program.transitions) {
      if (!transition.procedure_scope.empty() &&
          (claim.target_kind != ClaimDeclaration::TargetKind::Procedure ||
           transition.procedure_scope != claim.target)) {
        continue;
      }
      const auto domains =
          enumerate_parameter_tuples(transition.parameters, program.types);
      if (!domains) {
        parameterized_inputs = true;
        continue;
      }
      for (const auto& fields : *domains) {
        candidates.push_back(OccurrenceInput{
            OccurrenceInputKind::Transition, transition.name, transition.event,
            fields, target_procedure, target_context});
      }
    }
    return candidates;
  }

  std::set<std::string, std::less<>> seen_events;
  for (const Transition& transition : program.transitions) {
    if (!transition.procedure_scope.empty()) {
      if (claim.target_kind == ClaimDeclaration::TargetKind::Procedure &&
          transition.procedure_scope == claim.target) {
        const auto domains =
            enumerate_parameter_tuples(transition.parameters, program.types);
        if (!domains) {
          parameterized_inputs = true;
          continue;
        }
        for (const auto& fields : *domains) {
          candidates.push_back(OccurrenceInput{
              OccurrenceInputKind::Transition, transition.name,
              transition.event, fields, target_procedure, target_context});
        }
      }
      continue;
    }
    if (!seen_events.insert(transition.event).second) continue;
    const auto family_it = program.event_index.find(transition.event);
    if (family_it == program.event_index.end()) continue;

    struct ValueCanonicalLess {
      bool operator()(const Value& left, const Value& right) const {
        return canonical_compare(left, right) < 0;
      }
    };
    std::vector<std::set<Value, ValueCanonicalLess>> merged_domains(
        transition.parameters.size());
    bool enumerable = true;
    for (const TransitionId member_id : family_it->second) {
      const Transition& member = program.transitions.at(member_id);
      if (!member.procedure_scope.empty()) continue;
      if (member.parameters.size() != transition.parameters.size()) {
        enumerable = false;
        break;
      }
      for (std::size_t param_idx = 0; param_idx < member.parameters.size();
           ++param_idx) {
        const auto domain = generate_static_constraint_domain(
            member.parameters[param_idx].type, program.types);
        if (!domain || domain->empty()) {
          enumerable = false;
          break;
        }
        merged_domains[param_idx].insert(domain->begin(), domain->end());
        if (merged_domains[param_idx].size() > finite_domain_value_limit) {
          enumerable = false;
          break;
        }
      }
      if (!enumerable) break;
    }
    if (!enumerable) {
      parameterized_inputs = true;
      continue;
    }
    std::vector<std::map<std::string, Value, std::less<>>> tuples(1U);
    for (std::size_t param_idx = 0; param_idx < transition.parameters.size();
         ++param_idx) {
      const auto& domain = merged_domains[param_idx];
      if (domain.empty() ||
          tuples.size() > finite_domain_value_limit / domain.size()) {
        enumerable = false;
        break;
      }
      std::vector<std::map<std::string, Value, std::less<>>> expanded;
      expanded.reserve(tuples.size() * domain.size());
      for (const auto& fields : tuples) {
        for (const Value& value : domain) {
          auto item = fields;
          item.emplace(transition.parameters[param_idx].name, value);
          expanded.push_back(std::move(item));
        }
      }
      tuples = std::move(expanded);
    }
    if (!enumerable) {
      parameterized_inputs = true;
      continue;
    }
    for (const auto& fields : tuples) {
      candidates.push_back(OccurrenceInput{
          OccurrenceInputKind::Event, transition.event, transition.event,
          fields, target_procedure, target_context});
    }
  }
  return candidates;
}

ExpandedRoundStep build_round_step(const ParallelStepResult& round_result,
                                   Engine successor) {
  ExpandedRoundStep step{
      {}, {}, {},
      round_result.transitions.empty() ? EmbeddingDelta{}
                                       : round_result.transitions.front().delta,
      std::move(successor)};
  step.transitions.reserve(round_result.transitions.size());
  step.inputs.reserve(round_result.transitions.size());
  for (const StepResult& item : round_result.transitions) {
    step.transitions.push_back(item.transition);
    step.inputs.push_back(item.input);
  }
  step.summary = round_transition_summary(step.transitions);
  return step;
}

void expand_base_embedding(const Program::Impl& program,
                           const ClaimDeclaration& claim,
                           SolverExplorationProfile profile,
                           std::size_t effective_max_batch_size,
                           std::size_t max_round_candidates,
                           BaseGraphCache& base_cache,
                           std::size_t embedding_index,
                           std::size_t max_base_embeddings,
                           bool& embedding_limited) {
  CachedEmbeddingExpansion expansion;
  expansion.expanded = true;
  const Engine base_engine = base_cache.engines.at(embedding_index);
  const std::uint64_t next_round = base_engine.current_round() + 1U;
  const std::vector<OccurrenceInput> single_candidates =
      generate_single_candidate_inputs(program, claim, base_engine, profile,
                                       expansion.parameterized_inputs);

  std::vector<OccurrenceInput> guard_enabled;
  std::vector<ExpandedRoundStep> admitted_rounds;
  std::size_t candidates_probed = 0U;

  for (const OccurrenceInput& candidate : single_candidates) {
    if (candidates_probed >= max_round_candidates) {
      expansion.candidate_limited = true;
      break;
    }
    ++candidates_probed;
    Engine successor = base_engine;
    try {
      ParallelStepResult stepped =
          successor.step_occurrences_at({candidate}, next_round);
      guard_enabled.push_back(candidate);
      admitted_rounds.push_back(
          build_round_step(stepped, std::move(successor)));
    } catch (const Error& error) {
      if (guard_disabled_error(error)) continue;
      if (singleton_post_guard_rejected(error)) {
        if (effective_max_batch_size > 1U) {
          guard_enabled.push_back(candidate);
        }
        continue;
      }
      expansion.fatal_error =
          "transition expansion stopped: " + std::string(error.what());
      base_cache.expansions.at(embedding_index) = std::move(expansion);
      return;
    }
  }

  if (effective_max_batch_size > 1U && !guard_enabled.empty() &&
      !expansion.candidate_limited) {
    ScratchPool bag_scratch(4096U, 1024U * 1024U);
    const auto enumerate_bags = [&](auto& self, std::size_t* chosen,
                                    std::size_t depth, std::size_t start_idx,
                                    std::size_t target_size) -> void {
      if (expansion.fatal_error || expansion.candidate_limited) return;
      if (depth == target_size) {
        if (candidates_probed >= max_round_candidates) {
          expansion.candidate_limited = true;
          return;
        }
        ++candidates_probed;
        std::vector<OccurrenceInput> batch;
        batch.reserve(target_size);
        for (std::size_t pos = 0; pos < target_size; ++pos) {
          batch.push_back(guard_enabled[chosen[pos]]);
        }
        Engine successor = base_engine;
        try {
          ParallelStepResult stepped =
              successor.step_occurrences_at(batch, next_round);
          admitted_rounds.push_back(
              build_round_step(stepped, std::move(successor)));
        } catch (const Error& error) {
          if (guard_disabled_error(error) || batch_admission_rejected(error)) {
            return;
          }
          expansion.fatal_error =
              "transition expansion stopped: " + std::string(error.what());
        }
        return;
      }
      for (std::size_t idx = start_idx; idx < guard_enabled.size(); ++idx) {
        chosen[depth] = idx;
        self(self, chosen, depth + 1U, idx, target_size);
        if (expansion.fatal_error || expansion.candidate_limited) return;
      }
    };
    for (std::size_t bag_size = 2U; bag_size <= effective_max_batch_size;
         ++bag_size) {
      bag_scratch.reset();
      auto* chosen = static_cast<std::size_t*>(bag_scratch.allocate(
          bag_size * sizeof(std::size_t), alignof(std::size_t)));
      enumerate_bags(enumerate_bags, chosen, 0U, 0U, bag_size);
      if (expansion.fatal_error || expansion.candidate_limited) break;
    }
  }

  bool truncated_by_embedding_limit = false;
  for (ExpandedRoundStep& step : admitted_rounds) {
    Embedding embedding = embedding_of(step.successor);
    std::size_t target_index = 0;
    if (const auto existing = base_cache.embeddings.find(embedding)) {
      target_index = *existing;
    } else {
      if (base_cache.embeddings.size() >= max_base_embeddings) {
        embedding_limited = true;
        truncated_by_embedding_limit = true;
        continue;
      }
      const auto inserted = base_cache.embeddings.insert(
          std::move(embedding), embedding_index, step.summary, step.delta);
      target_index = inserted.index;
      if (target_index != base_cache.engines.size()) {
        throw Error("EmbeddingStore and executable snapshot table diverged");
      }
      base_cache.engines.push_back(std::move(step.successor));
      base_cache.expansions.emplace_back();
    }
    expansion.edges.push_back(CachedOutgoingEdge{
        target_index, std::move(step.summary), std::move(step.transitions),
        std::move(step.inputs), std::move(step.delta)});
  }
  if (truncated_by_embedding_limit) {
    // Keep partially truncated expansions unmarked so a later call with a
    // larger max_embeddings bound can expand the omitted successors.
    expansion.expanded = false;
  }
  base_cache.expansions.at(embedding_index) = std::move(expansion);
}

}  // namespace

struct Solver::Cache {
  std::map<BaseGraphCacheKey, BaseGraphCache> graphs;
  ScratchPool scratch{64U * 1024U, 16U * 1024U * 1024U};
};

Solver::Solver(Program program, SolverEncoding encoding)
    : program_(std::move(program)),
      encoding_(encoding),
      cache_(std::make_shared<Cache>()) {
  if (program_.empty()) {
    throw Error("cannot construct a Solver from an empty program");
  }
}

Embedding Solver::initial_embedding() const {
  return embedding_of(Engine(program_, encoding_));
}

const RawKeyMap& Solver::raw_key_map() const {
  return program_.implementation()->raw_key_map;
}

std::size_t Solver::cached_base_embeddings() const noexcept {
  if (!cache_) return 0U;
  std::size_t total = 0U;
  for (const auto& [key, graph] : cache_->graphs) {
    static_cast<void>(key);
    total += graph.embeddings.size();
  }
  return total;
}

ClaimSolveResult Solver::verify_claim(std::string_view claim_name,
                                      SolverLimits limits) const {
  if (limits.max_embeddings == 0U || limits.max_depth == 0U ||
      limits.max_round_candidates == 0U) {
    throw Error("Solver limits must be positive");
  }
  const std::size_t effective_batch_size =
      resolve_effective_batch_size(limits);
  const Program::Impl& program = *program_.implementation();
  const auto claim = std::find_if(
      program.claims.begin(), program.claims.end(),
      [&](const ClaimDeclaration& item) { return item.name == claim_name; });
  if (claim == program.claims.end()) {
    throw Error("unknown Claim '" + std::string(claim_name) + "'");
  }

  ClaimSolveResult result;
  result.claim = claim->name;
  result.profile = limits.profile;
  result.effective_max_batch_size = effective_batch_size;
  if (observes_round(claim->property) || program_observes_round(program)) {
    result.status = ClaimSolveStatus::Inconclusive;
    result.detail =
        "round-dependent semantics need an explicit finite time model in the "
        "EmbeddingExpand product";
    return result;
  }
  const std::optional<ClaimMonitorSpec> compiled = compile_claim_monitor(*claim);
  if (!compiled) {
    result.status = ClaimSolveStatus::Inconclusive;
    result.detail =
        "temporal nesting is outside the deterministic ClaimMonitor fragment";
    return result;
  }
  FunctionScope function_scope(program.functions, &program.relations,
                               &program.types);
  const ClaimMonitorSpec& monitor = *compiled;
  const PropertyScope claim_scope =
      claim->target_kind == ClaimDeclaration::TargetKind::Trace
          ? PropertyScope::Trace
          : (claim->target_kind == ClaimDeclaration::TargetKind::State
                 ? PropertyScope::State
                 : (claim->target_kind == ClaimDeclaration::TargetKind::Procedure
                        ? PropertyScope::Procedure
                        : PropertyScope::Relation));
  const PropertyUse claim_use{claim->name, claim_scope,
                              PropertyTrigger::Target,
                              PropertyFailure::Counterexample};
  std::vector<TransitionObligationSpec> obligation_specs;
  const auto add_obligation = [&](std::string trigger,
                                  const TemporalExprPtr& property) {
    if (!property) return true;
    const std::optional<ClaimMonitorSpec> compiled_obligation =
        compile_property_monitor(property);
    if (!compiled_obligation) return false;
    const std::string property_name = trigger + ".ensure";
    obligation_specs.push_back(TransitionObligationSpec{
        trigger,
        PropertyUse{property_name, PropertyScope::Transition,
                    PropertyTrigger::Occurrence, PropertyFailure::Violation},
        *compiled_obligation});
    return true;
  };
  for (const Transition& transition : program.transitions) {
    const std::string base =
        transition.name +
        (transition.case_name.empty() ? "" : "." + transition.case_name);
    if (!add_obligation(base, transition.obligation)) {
      result.status = ClaimSolveStatus::Inconclusive;
      result.detail = "transition ensure uses unsupported temporal nesting";
      return result;
    }
    for (const TransitionAlternative& alternative : transition.alternatives) {
      const std::string path =
          transition.name +
          (alternative.name.empty() ? "" : "." + alternative.name);
      if (!add_obligation(path, alternative.obligation)) {
        result.status = ClaimSolveStatus::Inconclusive;
        result.detail = "transition ensure uses unsupported temporal nesting";
        return result;
      }
    }
  }

  const int entry_kind =
      claim->target_kind == ClaimDeclaration::TargetKind::Procedure
          ? 1
          : (claim->target_kind == ClaimDeclaration::TargetKind::State ? 2 : 0);
  const std::string entry_target =
      entry_kind == 0 ? std::string{} : claim->target;
  const BaseGraphCacheKey cache_key{entry_kind, entry_target, limits.profile,
                                    effective_batch_size,
                                    limits.max_round_candidates};
  BaseGraphCache& base_cache = cache_->graphs[cache_key];
  if (base_cache.embeddings.size() == 0U) {
    Engine initial =
        make_claim_initial_engine(program_, program, *claim, encoding_);
    const auto root = base_cache.embeddings.insert(embedding_of(initial));
    if (root.index != 0U) {
      throw Error("initial Embedding must occupy index zero");
    }
    base_cache.engines.push_back(std::move(initial));
    base_cache.expansions.emplace_back();
  }

  struct ProductEdgeInfo {
    std::size_t target{0};
    std::string summary;
    std::vector<std::string> transitions;
    std::vector<OccurrenceInput> inputs;
    EmbeddingDelta delta;
  };
  struct ProductNode {
    std::size_t embedding{0};
    ClaimMonitorState monitor;
    std::vector<ActiveObligation> obligations;
    std::optional<std::size_t> parent;
    std::string transition;
    std::vector<std::string> transitions;
    std::vector<OccurrenceInput> inputs;
    EmbeddingDelta incoming_delta;
    std::size_t depth{0};
  };

  ClaimMonitorState empty_monitor;
  empty_monitor.since_values.assign(monitor.since_slots.size(), 0U);
  ClaimMonitorState initial_monitor =
      advance_monitor(monitor, empty_monitor, base_cache.engines.front());
  std::vector<ProductNode> nodes;
  std::vector<ActiveObligation> initial_obligations(obligation_specs.size());
  nodes.push_back(ProductNode{0U,
                              std::move(initial_monitor),
                              std::move(initial_obligations),
                              {},
                              {},
                              {},
                              {},
                              {},
                              0U});
  std::vector<std::vector<ProductEdgeInfo>> product_edges(1U);
  std::map<std::pair<std::size_t, std::string>, std::size_t> product_index;
  product_index.emplace(
      std::pair{std::size_t{0U},
                monitor_key(nodes.front().monitor) +
                    obligation_key(nodes.front().obligations)},
      0U);
  std::set<std::string, std::less<>> monitor_states{
      monitor_key(nodes.front().monitor)};
  std::set<std::size_t> reachable_embeddings{0U};

  const auto counterexample = [&](std::size_t index) {
    std::vector<std::size_t> path;
    for (std::optional<std::size_t> cursor = index; cursor;
         cursor = nodes[*cursor].parent) {
      path.push_back(*cursor);
    }
    std::reverse(path.begin(), path.end());
    std::vector<CounterexampleFrame> frames;
    frames.reserve(path.size());
    for (const std::size_t item : path) {
      const ProductNode& node = nodes[item];
      const EmbeddingRecord& embedding = base_cache.embeddings.at(node.embedding);
      frames.push_back(CounterexampleFrame{
          node.depth, embedding.digest, node.transition, node.transitions,
          node.inputs, node.incoming_delta, embedding.embedding});
    }
    return frames;
  };
  const auto update_counts = [&]() {
    result.explored_embeddings = reachable_embeddings.size();
    result.explored_product_states = nodes.size();
    result.executable_embedding_snapshots = reachable_embeddings.size();
    result.claim_monitor_states = monitor_states.size();
  };

  if (nodes.front().monitor.phase == MonitorPhase::Violated) {
    const PropertyDecision decision =
        decide_property(claim_use, PropertyTruth::Violated);
    if (decision.disposition != PropertyDisposition::Counterexample) {
      throw Error("invalid Claim Property disposition");
    }
    result.status = ClaimSolveStatus::Counterexample;
    result.counterexample = counterexample(0U);
    result.detail = "initial Embedding is rejected by ClaimMonitor";
    update_counts();
    return result;
  }
  if (claim->target_kind == ClaimDeclaration::TargetKind::State) {
    if (nodes.front().monitor.phase == MonitorPhase::Satisfied ||
        monitor.goal == MonitorGoal::Always ||
        monitor.goal == MonitorGoal::WeakUntil ||
        monitor.goal == MonitorGoal::CountAtMost) {
      result.status = ClaimSolveStatus::Verified;
      result.detail = "typed state satisfies the local ClaimMonitor";
    } else {
      result.status = ClaimSolveStatus::Inconclusive;
      result.detail =
          "a state target has no path on which to discharge a future obligation";
    }
    update_counts();
    return result;
  }

  std::size_t cursor = 0;
  bool depth_limited = false;
  bool embedding_limited = false;
  bool candidate_limited = false;
  bool parameterized_inputs = false;

  while (cursor < nodes.size()) {
    result.max_depth_reached =
        std::max(result.max_depth_reached, nodes[cursor].depth);
    if (nodes[cursor].depth >= limits.max_depth) {
      depth_limited = true;
      ++cursor;
      continue;
    }
    if (nodes[cursor].monitor.phase == MonitorPhase::Satisfied &&
        terminal_satisfaction(monitor.goal) && obligation_specs.empty() &&
        std::none_of(nodes[cursor].obligations.begin(),
                     nodes[cursor].obligations.end(),
                     [](const ActiveObligation& item) { return item.active; })) {
      ++cursor;
      continue;
    }

    const std::size_t base_index = nodes[cursor].embedding;
    if (base_cache.expansions.at(base_index).expanded) {
      ++result.cached_embedding_hits;
    } else {
      const std::size_t remaining_budget =
          limits.max_embeddings > reachable_embeddings.size()
              ? base_cache.embeddings.size() +
                    (limits.max_embeddings - reachable_embeddings.size())
              : base_cache.embeddings.size();
      expand_base_embedding(program, *claim, limits.profile,
                            effective_batch_size, limits.max_round_candidates,
                            base_cache, base_index, remaining_budget,
                            embedding_limited);
    }

    const CachedEmbeddingExpansion expansion =
        base_cache.expansions.at(base_index);
    if (expansion.fatal_error) {
      result.status = ClaimSolveStatus::Inconclusive;
      update_counts();
      result.detail = *expansion.fatal_error;
      return result;
    }
    if (expansion.parameterized_inputs) parameterized_inputs = true;
    if (expansion.candidate_limited) candidate_limited = true;

    const bool enabled_any = !expansion.edges.empty();
    for (const CachedOutgoingEdge& edge : expansion.edges) {
      if (!reachable_embeddings.contains(edge.target_embedding) &&
          reachable_embeddings.size() >= limits.max_embeddings) {
        embedding_limited = true;
        continue;
      }
      ++result.explored_edges;
      reachable_embeddings.insert(edge.target_embedding);
      const Engine& successor = base_cache.engines.at(edge.target_embedding);
      ClaimMonitorState successor_monitor = advance_monitor_round(
          monitor, nodes[cursor].monitor, successor, edge.transitions);
      std::vector<ActiveObligation> successor_obligations =
          advance_obligations(obligation_specs, nodes[cursor].obligations,
                              successor, edge.transitions);
      const std::string next_monitor_key =
          monitor_key(successor_monitor) + obligation_key(successor_obligations);
      monitor_states.insert(next_monitor_key);
      const auto key = std::pair{edge.target_embedding, next_monitor_key};
      std::size_t successor_index = 0;
      if (const auto existing = product_index.find(key);
          existing != product_index.end()) {
        successor_index = existing->second;
      } else {
        if (nodes.size() >= limits.max_embeddings) {
          embedding_limited = true;
          continue;
        }
        successor_index = nodes.size();
        product_index.emplace(key, successor_index);
        nodes.push_back(ProductNode{
            edge.target_embedding, std::move(successor_monitor),
            std::move(successor_obligations), cursor, edge.summary,
            edge.transitions, edge.inputs, edge.delta,
            nodes[cursor].depth + 1U});
        product_edges.emplace_back();
        const bool claim_counterexample =
            nodes.back().monitor.phase == MonitorPhase::Violated &&
            decide_property(claim_use, PropertyTruth::Violated).disposition ==
                PropertyDisposition::Counterexample;
        const bool ensure_violation = obligation_has_disposition(
            obligation_specs, nodes.back().obligations,
            PropertyDisposition::RecordViolation);
        if (claim_counterexample || ensure_violation) {
          result.status = ClaimSolveStatus::Counterexample;
          result.counterexample = counterexample(successor_index);
          result.max_depth_reached = nodes.back().depth;
          result.detail =
              claim_counterexample
                  ? "reachable Product state is a Claim counterexample"
                  : "reachable Product state violates transition ensure";
          update_counts();
          return result;
        }
      }
      product_edges[cursor].push_back(
          ProductEdgeInfo{successor_index, edge.summary, edge.transitions,
                          edge.inputs, edge.delta});
    }

    const bool pending_claim = needs_acceptance_cycle(monitor.goal) &&
        nodes[cursor].monitor.phase == MonitorPhase::Waiting;
    const bool pending_ensure = pending_liveness_obligation(
        obligation_specs, nodes[cursor].obligations);
    if ((pending_claim || pending_ensure) && !enabled_any &&
        !parameterized_inputs && !candidate_limited) {
      result.status = ClaimSolveStatus::Counterexample;
      result.counterexample = counterexample(cursor);
      result.detail = "pending temporal obligation reaches a deadlock";
      update_counts();
      return result;
    }
    ++cursor;
  }

  if (needs_acceptance_cycle(monitor.goal) || !obligation_specs.empty()) {
    std::vector<std::size_t> cycle_nodes;
    std::vector<ProductEdgeInfo> cycle_edges;
    bool cycle = false;
    for (std::size_t condition = 0;
         condition <= obligation_specs.size() && !cycle; ++condition) {
      if (condition == 0U && !needs_acceptance_cycle(monitor.goal)) continue;
      if (condition != 0U &&
          !needs_acceptance_cycle(
              obligation_specs[condition - 1U].monitor.goal)) {
        continue;
      }
      const auto waiting = [&](std::size_t node) {
        if (condition == 0U) {
          return nodes[node].monitor.phase == MonitorPhase::Waiting;
        }
        const ActiveObligation& obligation =
            nodes[node].obligations[condition - 1U];
        return obligation.active &&
               obligation.state.phase == MonitorPhase::Waiting;
      };
      cache_->scratch.reset();
      auto* color = static_cast<std::uint8_t*>(cache_->scratch.allocate(
          nodes.size() * sizeof(std::uint8_t), alignof(std::uint8_t)));
      std::fill_n(color, nodes.size(), std::uint8_t{0U});
      std::vector<ProductEdgeInfo> incoming(nodes.size());
      for (std::size_t index = 0; index < nodes.size() && !cycle; ++index) {
        if (!waiting(index) || color[index] != 0U) continue;
        std::vector<std::pair<std::size_t, std::size_t>> stack{{index, 0U}};
        color[index] = 1U;
        while (!stack.empty() && !cycle) {
          auto& [current, edge_index] = stack.back();
          if (edge_index == product_edges[current].size()) {
            color[current] = 2U;
            stack.pop_back();
            continue;
          }
          const ProductEdgeInfo& edge = product_edges[current][edge_index++];
          if (!waiting(edge.target)) continue;
          if (color[edge.target] == 0U) {
            color[edge.target] = 1U;
            incoming[edge.target] = edge;
            stack.emplace_back(edge.target, 0U);
          } else if (color[edge.target] == 1U) {
            cycle = true;
            const auto begin = std::find_if(
                stack.begin(), stack.end(), [&](const auto& frame) {
                  return frame.first == edge.target;
                });
            for (auto item = begin; item != stack.end(); ++item) {
              cycle_nodes.push_back(item->first);
              if (item != begin) cycle_edges.push_back(incoming[item->first]);
            }
            cycle_edges.push_back(edge);
          }
        }
      }
    }
    if (cycle) {
      result.status = ClaimSolveStatus::Counterexample;
      result.counterexample = counterexample(cycle_nodes.front());
      for (std::size_t index = 1U; index < cycle_nodes.size(); ++index) {
        const EmbeddingRecord& embedding =
            base_cache.embeddings.at(nodes[cycle_nodes[index]].embedding);
        const ProductEdgeInfo& edge = cycle_edges[index - 1U];
        result.counterexample.push_back(CounterexampleFrame{
            result.counterexample.back().depth + 1U, embedding.digest,
            edge.summary, edge.transitions, edge.inputs, edge.delta,
            embedding.embedding});
      }
      const EmbeddingRecord& target =
          base_cache.embeddings.at(nodes[cycle_nodes.front()].embedding);
      const ProductEdgeInfo& closing = cycle_edges.back();
      result.counterexample.push_back(CounterexampleFrame{
          result.counterexample.back().depth + 1U, target.digest,
          closing.summary, closing.transitions, closing.inputs, closing.delta,
          target.embedding});
      result.detail =
          "pending temporal obligation has a reachable accepting-cycle counterexample";
      update_counts();
      return result;
    }
  }

  update_counts();
  if (parameterized_inputs) {
    result.status = ClaimSolveStatus::Inconclusive;
    result.detail = "parameterized transitions need explicit finite input domains";
  } else if (depth_limited || embedding_limited || candidate_limited) {
    result.status = ClaimSolveStatus::BoundedVerified;
    result.detail = "no counterexample found within configured Solver bounds";
  } else {
    result.status = ClaimSolveStatus::Verified;
    result.detail =
        "finite EmbeddingExpand x ClaimMonitor product exhausted without a counterexample";
  }
  return result;
}

TraceResult replay_counterexample(const Program& program,
                                  const ClaimSolveResult& solved,
                                  SolverEncoding encoding) {
  if (program.empty()) {
    throw Error("cannot replay a counterexample without a Program");
  }
  if (solved.status != ClaimSolveStatus::Counterexample ||
      solved.counterexample.empty()) {
    throw Error("ClaimSolveResult does not contain a counterexample trace");
  }
  const Program::Impl& impl = *program.implementation();
  const auto claim = std::find_if(
      impl.claims.begin(), impl.claims.end(),
      [&](const ClaimDeclaration& item) { return item.name == solved.claim; });
  if (claim == impl.claims.end()) {
    throw Error("counterexample references unknown Claim '" + solved.claim + "'");
  }
  Engine engine = make_claim_initial_engine(program, impl, *claim, encoding);
  const Embedding initial = embedding_of(engine);
  if (initial != solved.counterexample.front().embedding ||
      embedding_digest(initial) !=
          solved.counterexample.front().embedding_digest) {
    throw Error("counterexample initial Embedding disagrees with fresh Engine");
  }
  TraceResult replayed;
  replayed.rounds.reserve(solved.counterexample.size() - 1U);
  for (std::size_t index = 1U; index < solved.counterexample.size(); ++index) {
    const CounterexampleFrame& frame = solved.counterexample[index];
    if (frame.inputs.empty()) {
      throw Error("counterexample frame at depth " +
                  std::to_string(frame.depth) + " has no OccurrenceInput batch");
    }
    const Embedding before = embedding_of(engine);
    ParallelStepResult round =
        engine.step_occurrences_at(frame.inputs, static_cast<std::uint64_t>(index));
    const Embedding after = embedding_of(engine);
    if (after != frame.embedding ||
        embedding_digest(after) != frame.embedding_digest ||
        diff_embedding(before, after) != frame.delta) {
      throw Error("counterexample replay diverged at depth " +
                  std::to_string(frame.depth));
    }
    std::vector<std::string> actual_paths;
    actual_paths.reserve(round.transitions.size());
    for (const StepResult& step : round.transitions) {
      actual_paths.push_back(step.transition);
    }
    if (actual_paths != frame.transitions ||
        round_transition_summary(actual_paths) != frame.transition) {
      throw Error("counterexample replay derived a different route at depth " +
                  std::to_string(frame.depth));
    }
    replayed.rounds.push_back(std::move(round));
  }
  replayed.final_state_name = engine.current_state();
  replayed.final_state = engine.values();
  return replayed;
}

std::string_view claim_solve_status_name(ClaimSolveStatus status) noexcept {
  switch (status) {
    case ClaimSolveStatus::Counterexample: return "counterexample";
    case ClaimSolveStatus::Verified: return "verified";
    case ClaimSolveStatus::BoundedVerified: return "bounded-verified";
    case ClaimSolveStatus::Inconclusive: return "inconclusive";
  }
  return "unknown";
}

std::string_view solver_exploration_profile_name(
    SolverExplorationProfile profile) noexcept {
  switch (profile) {
    case SolverExplorationProfile::SingleTransition: return "single-transition";
    case SolverExplorationProfile::OpenEvent: return "open-event";
    case SolverExplorationProfile::AtomicTransitionBag:
      return "atomic-transition-bag";
    case SolverExplorationProfile::AtomicEventBag: return "atomic-event-bag";
  }
  return "unknown";
}

}  // namespace dtessl
