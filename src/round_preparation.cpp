#include "runtime_internal.hpp"
#include "internal_ast.hpp"
#include "environment.hpp"
#include "value_order.hpp"

#include <algorithm>

namespace dtessl::internal {
namespace {

bool fields_less(const std::map<std::string, Value, std::less<>>& left,
                 const std::map<std::string, Value, std::less<>>& right) {
  auto lhs = left.begin();
  auto rhs = right.begin();
  while (lhs != left.end() && rhs != right.end()) {
    if (lhs->first != rhs->first) return lhs->first < rhs->first;
    const int order = canonical_compare(lhs->second, rhs->second);
    if (order != 0) return order < 0;
    ++lhs;
    ++rhs;
  }
  return lhs == left.end() && rhs != right.end();
}

bool event_less(const Event& left, const Event& right) {
  if (left.name != right.name) return left.name < right.name;
  return fields_less(left.fields, right.fields);
}

// Keep the reference lookup independent of dense context and state IDs.
std::vector<RouteId> dense_routes(const Program::Impl& program, TransitionId candidate_index,
                                  const std::vector<StateId>& active_ids) {
  std::vector<RouteId> candidate_routes;
  for (const DenseRouteStateIndexBucket& bucket :
       program.dense_route_state_index.at(candidate_index)) {
    std::vector<StateId> signature;
    signature.reserve(bucket.contexts.size());
    bool complete = true;
    for (const ContextId context_id : bucket.contexts) {
      const StateId active = active_ids.at(context_id);
      if (active == invalid_dense_id) {
        complete = false;
        break;
      }
      signature.push_back(active);
    }
    if (!complete) continue;
    const auto indexed_routes = bucket.routes.find(signature);
    if (indexed_routes != bucket.routes.end()) {
      candidate_routes.insert(candidate_routes.end(), indexed_routes->second.begin(),
                              indexed_routes->second.end());
    }
  }
  return candidate_routes;
}

std::vector<RouteId> reference_routes(const Program::Impl& program,
                                      const Transition& transition, const Engine& engine) {
  const auto& states = engine.current_states();
  std::vector<RouteId> candidate_routes;
  for (const RouteStateIndexBucket& bucket : program.route_state_index.at(transition.name)) {
    std::vector<std::string> signature;
    signature.reserve(bucket.contexts.size());
    bool complete = true;
    for (const std::string& context : bucket.contexts) {
      const auto active = states.find(context);
      if (active == states.end()) {
        complete = false;
        break;
      }
      signature.push_back(active->second);
    }
    if (!complete) continue;
    const auto indexed_routes = bucket.routes.find(signature);
    if (indexed_routes != bucket.routes.end()) {
      candidate_routes.insert(candidate_routes.end(), indexed_routes->second.begin(),
                              indexed_routes->second.end());
    }
  }
  return candidate_routes;
}

}  // namespace

bool transition_input_less(const TransitionInput& left, const TransitionInput& right) {
  if (left.transition != right.transition) return left.transition < right.transition;
  return fields_less(left.fields, right.fields);
}

std::vector<RouteChoice> RoundPreparation::enabled_routes(const RoundInput& input) const {
  const auto& [event, injected_transition] = input;
  const auto& values = engine.values();
  std::vector<RouteChoice> enabled;
  std::vector<std::size_t> candidate_indices;
  if (!injected_transition.empty()) {
    candidate_indices.push_back(program.transition_index.at(injected_transition));
  } else {
    const auto candidates = program.event_index.find(event.name);
    if (candidates != program.event_index.end()) candidate_indices = candidates->second;
  }
  for (const std::size_t candidate_index : candidate_indices) {
    const Transition& transition = program.transitions[candidate_index];
    if (!transition.procedure_scope.empty() && transition.procedure_scope != procedure) {
      continue;
    }
    validate_event(transition, event, program.types);
    const auto candidate_routes = encoding == SolverEncoding::DenseIds
                                      ? dense_routes(program, candidate_index, active_ids)
                                      : reference_routes(program, transition, engine);
    for (const RouteId route_index : candidate_routes) {
      const TransitionRoute& route = transition.routes.at(route_index);
      Environment environment{values,        &event,  {},
                              round_id - 1U, nullptr, route.lexical_context};
      const std::string path = transition.path(route);
      const PropertyDecision decision = evaluate_instant_property(
          route.condition, environment,
          PropertyUse{path + ".where", PropertyScope::Transition, PropertyTrigger::Candidate,
                      PropertyFailure::Disable});
      if (decision.disposition == PropertyDisposition::Admit) {
        bool constraints_admit = true;
        for (const auto& constraint : route.relation_constraints) {
          Environment constraint_environment{
              values, &event, {}, round_id - 1U, nullptr, constraint.lexical_context};
          const PropertyDecision match = evaluate_instant_property(
              constraint.condition, constraint_environment,
              PropertyUse{path + "." + constraint.name, PropertyScope::Transition,
                          PropertyTrigger::Candidate, PropertyFailure::Disable});
          if (match.disposition == PropertyDisposition::Disable) {
            constraints_admit = false;
            break;
          }
          if (match.disposition != PropertyDisposition::Admit) {
            throw Error("invalid relation template predicate disposition");
          }
        }
        if (!constraints_admit) continue;
        enabled.push_back({transition, route});
      } else if (decision.disposition != PropertyDisposition::Disable) {
        throw Error("invalid transition guard Property disposition");
      }
    }
  }
  if (enabled.empty()) {
    throw Error("no transition accepts event '" + event.name + "' from active state set " +
                engine.current_state());
  }
  return enabled;
}

PreparedStep RoundPreparation::propose(RouteChoice candidate, const RoundInput& input) const {
  const auto& event = input.first;
  const auto& values = engine.values();
  const auto& states = engine.current_states();
  const auto& [transition, route] = candidate;
  Environment environment{values, &event, {}, round_id - 1U, nullptr, route.lexical_context};
  PreparedStep decision{candidate, input, {}, {}, {}};
  for (const TransitionTarget& target : route.to) {
    const State& target_state = find_state(program, target.binding.state_id);
    const bool single_context = states.size() == 1U;
    if (active_ids.at(target.binding.context_id) != target.binding.state_id) {
      for (const auto& [field, value] : initial_values(target_state)) {
        decision.writes.insert_or_assign(
            single_context ? field : state_key(target.binding.context, field), value);
      }
    }
    for (const Assignment& assignment : target.assignments) {
      Value value = evaluate(assignment.value, environment);
      const Field& field = find_field(target_state, assignment.field);
      if (!value_matches_base_type(value, *field.type, program.types)) {
        throw Error("assignment to '" + assignment.field + "' has the wrong type");
      }
      if (!static_type_constraint_accepts(value, *field.type, program.types)) {
        throw Error("assignment to '" + assignment.field + "' leaves its finite domain");
      }
      decision.writes.insert_or_assign(
          single_context ? assignment.field
                         : state_key(target.binding.context, assignment.field),
          std::move(value));
    }
  }
  if (route.action) {
    const State& source = find_state(program, route.from.front().state_id);
    decision.actions = build_action_plan(route.action, environment, source, program.dos);
  }
  if (transition.optimized_score) {
    auto score_state = values;
    const auto& scope = transition.optimization_scope;
    const State* score_target = nullptr;
    for (const auto& target : route.to) {
      const auto& binding = target.binding;
      if (binding.context == scope) score_target = &find_state(program, binding.state_id);
      if (active_ids.at(binding.context_id) == binding.state_id) continue;
      const auto& old_state = find_state(program, active_ids.at(binding.context_id));
      for (const Field& field : old_state.fields) {
        score_state.erase(states.size() == 1U ? field.name
                                              : state_key(binding.context, field.name));
      }
    }
    for (const auto& [field, value] : decision.writes) {
      score_state.insert_or_assign(field, value);
    }
    auto score_before = values;
    if (states.size() == 1U) {
      const State& target_state =
          score_target ? *score_target : find_state(program, states.at(scope));
      for (const Field& field : target_state.fields) {
        const auto value = score_state.find(field.name);
        if (value != score_state.end()) {
          score_state.insert_or_assign(state_key(scope, field.name), value->second);
        }
      }
      const State& before_scope_state =
          find_state(program, states.at(transition.optimization_scope));
      for (const Field& field : before_scope_state.fields) {
        const auto value = values.find(field.name);
        if (value != values.end()) {
          score_before.insert_or_assign(state_key(transition.optimization_scope, field.name),
                                        value->second);
        }
      }
    }
    Environment score_environment{score_state, &event, {}, round_id - 1U, &score_before};
    Value score = evaluate(transition.optimized_score, score_environment);
    if (!is_exact_numeric(score)) {
      throw Error("optimized_score for transition '" + transition.name +
                  "' did not evaluate to an exact number");
    }
    decision.optimized_score = std::move(score);
  }
  return decision;
}

PreparedStep RoundPreparation::select(const RoundInput& input) const {
  const auto& event = input.first;
  const auto enabled = enabled_routes(input);
  // Construct every enabled route before reporting ambiguity. Even a losing
  // route can fail construction. Retain only the current maximum and tie.
  std::optional<PreparedStep> best{propose(enabled.front(), input)};
  const auto& scope = enabled.front().family.optimization_scope;
  bool ambiguous = false;
  bool tied = false;
  for (std::size_t i = 1; i < enabled.size(); ++i) {
    auto next = propose(enabled[i], input);
    if (ambiguous || scope.empty() || !best->optimized_score || !next.optimized_score ||
        next.choice.family.optimization_scope != scope) {
      ambiguous = true;
      continue;
    }
    const int order = compare_values(*next.optimized_score, *best->optimized_score);
    if (order > 0) {
      best.emplace(std::move(next));
      tied = false;
    } else if (order == 0) {
      tied = true;
    }
  }
  if (ambiguous) {
    throw Error("event '" + event.name +
                "' enables multiple transitions without one common optimized_score scope");
  }
  if (tied) {
    throw Error("optimized_score ties multiple transitions for event '" + event.name +
                "' in @" + scope);
  }
  return std::move(*best);
}

std::vector<PreparedStep> RoundPreparation::prepare(
    const std::vector<RoundInput>& inputs) const {
  std::vector<PreparedStep> prepared;
  prepared.reserve(inputs.size());

  std::vector<const RoundInput*> ordered_inputs;
  ordered_inputs.reserve(inputs.size());
  for (const auto& input : inputs) ordered_inputs.push_back(&input);
  std::stable_sort(ordered_inputs.begin(), ordered_inputs.end(),
                   [](const auto* left, const auto* right) {
                     if (event_less(left->first, right->first)) return true;
                     if (event_less(right->first, left->first)) return false;
                     return left->second < right->second;
                   });

  for (const auto* input : ordered_inputs) prepared.push_back(select(*input));
  return prepared;
}

}  // namespace dtessl::internal
