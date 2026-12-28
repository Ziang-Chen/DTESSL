#include "solver_internal.hpp"
#include "internal_ast.hpp"
#include "solver_expansion.hpp"
#include "solver_reduction.hpp"
#include "dtessl/scratch_pool.hpp"

#include <algorithm>

namespace dtessl::internal {

Embedding embedding_of(const Engine& engine) {
  return Embedding{engine.current_states(), engine.values()};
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
  if (solver_exploration_profile_name(limits.profile) == "unknown") {
    throw Error("unknown Solver exploration profile");
  }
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

namespace {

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

std::optional<std::vector<std::map<std::string, Value, std::less<>>>>
enumerate_parameter_tuples(const std::vector<Parameter>& parameters,
                           const TypeRegistry& types) {
  std::vector<std::map<std::string, Value, std::less<>>> tuples(1U);
  for (const Parameter& parameter : parameters) {
    const std::optional<std::vector<Value>> domain =
        generate_static_constraint_domain(*parameter.type, types);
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

}  // namespace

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
            *member.parameters[param_idx].type, program.types);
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

namespace {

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

}  // namespace

// Stateless admission over one before-snapshot. A deadlock checker can
// independently enumerate the terminal state without building a search graph.
std::vector<ExpandedRoundStep> enumerate_rounds(
    const Program::Impl& program, const ClaimDeclaration& claim,
    SolverExplorationProfile profile, std::size_t effective_max_batch_size,
    std::size_t max_round_candidates, const Engine& base_engine,
    EnumerationStatus& expansion) {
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
      return {};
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

  return admitted_rounds;
}

std::vector<bool> fair_enabled_at(const Program::Impl& program,
                                  const ClaimDeclaration& claim,
                                  const SolverLimits& limits, const Engine& engine) {
  EnumerationStatus status;
  const auto steps = enumerate_rounds(program, claim, limits.profile,
                                      resolve_effective_batch_size(limits),
                                      limits.max_round_candidates, engine, status);
  if (status.fatal_error || status.parameterized_inputs || status.candidate_limited) {
    throw Error("fair loop needs complete round admission");
  }
  std::vector<bool> enabled(fair_count(limits));
  for (const auto& step : steps) record_fair_actions(limits, step.transitions, enabled);
  return enabled;
}

bool terminal_state_exhausted(const Program::Impl& program, const ClaimDeclaration& claim,
                              const SolverLimits& limits, std::size_t batch_size,
                              const Engine& engine) {
  EnumerationStatus status;
  const auto successors = enumerate_rounds(program, claim, limits.profile, batch_size,
                                            limits.max_round_candidates, engine, status);
  return successors.empty() && !status.fatal_error && !status.parameterized_inputs &&
         !status.candidate_limited;
}

void expand_base_embedding(const Program::Impl& program,
                           const ClaimDeclaration& claim,
                           SolverExplorationProfile profile,
                           std::size_t effective_max_batch_size,
                           std::size_t max_round_candidates,
                           BaseGraphCache& base_cache,
                           std::size_t embedding_index,
                           std::size_t max_base_embeddings,
                           const ReductionPlan& plan, ClaimSolveResult& result) {
  CachedEmbeddingExpansion expansion;
  expansion.expanded = true;
  const Engine& base_engine = base_cache.engines.at(embedding_index);
  auto admitted_rounds = enumerate_rounds(program, claim, profile,
                                         effective_max_batch_size, max_round_candidates,
                                         base_engine, expansion);
  if (expansion.fatal_error) {
    base_cache.expansions.at(embedding_index) = std::move(expansion);
    return;
  }
  expansion.admitted_any = !admitted_rounds.empty();
  // Only select a singleton after complete admission. Discarded successors
  // never acquire a persistent Engine, an Embedding or a product node.
  if (!plan.movers.empty() && admitted_rounds.size() > 1U &&
      !expansion.candidate_limited && !expansion.parameterized_inputs) {
    const auto mover = std::find_if(admitted_rounds.begin(), admitted_rounds.end(),
        [&](const auto& step) { return plan.movers.contains(step.summary); });
    if (mover != admitted_rounds.end()) {
      result.por_pruned_edges += admitted_rounds.size() - 1U;
      if (mover != admitted_rounds.begin()) std::iter_swap(mover, admitted_rounds.begin());
      admitted_rounds.erase(admitted_rounds.begin() + 1, admitted_rounds.end());
    }
  }
  if (result.limits.dynamic_partial_order_reduction && admitted_rounds.size() > 1U &&
      !expansion.candidate_limited && !expansion.parameterized_inputs) {
    reduce_dynamic(program, claim, plan, admitted_rounds, result);
  }
  if (!plan.instances.empty() && base_cache.orbits.empty())
    base_cache.orbits.insert(plan.orbit(embedding_of(base_engine)));
  bool truncated_by_embedding_limit = false;
  for (ExpandedRoundStep& step : admitted_rounds) {
    Embedding embedding = embedding_of(step.successor);
    std::size_t target_index = 0;
    if (const auto existing = base_cache.embeddings.find(embedding)) {
      target_index = *existing;
    } else {
      // Cross-orbit redirects would break concrete lasso replay. For
      // eventualities only omit entries which strictly increase rank.
      std::string orbit;
      if (!plan.instances.empty()) {
        orbit = plan.orbit(embedding);
        if ((!plan.liveness || plan.progress.contains(step.summary)) &&
            base_cache.orbits.contains(orbit)) {
          ++result.symmetry_pruned_edges;
          continue;
        }
      }
      if (base_cache.embeddings.size() >= max_base_embeddings) {
        result.coverage.embedding_limited = true;
        truncated_by_embedding_limit = true;
        continue;
      }
      if (!plan.instances.empty()) base_cache.orbits.insert(std::move(orbit));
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

}  // namespace dtessl::internal
