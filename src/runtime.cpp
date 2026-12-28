#include "runtime_internal.hpp"
#include "internal_ast.hpp"
#include "trace_semantics.hpp"

#include <algorithm>
#include <limits>

namespace dtessl {
using namespace internal;

Engine::Engine(Program program)
    : Engine(std::move(program), {}, SolverEncoding::DenseIds) {}

Engine::Engine(Program program, SolverEncoding encoding)
    : Engine(std::move(program), {}, encoding) {}

Engine::Engine(Program program,
               std::map<std::string, std::string, std::less<>> initial_states)
    : Engine(std::move(program), std::move(initial_states),
             SolverEncoding::DenseIds) {}

Engine::Engine(Program program,
               std::map<std::string, std::string, std::less<>> initial_states,
               SolverEncoding encoding)
    : program_(std::move(program)), encoding_(encoding) {
  if (program_.empty()) throw Error("cannot construct an engine from an empty program");
  const Program::Impl& implementation = *program_.implementation();
  active_state_ids_.assign(implementation.context_names.size(), invalid_dense_id);
  FunctionScope function_scope(implementation.functions, &implementation.relations,
                               &implementation.types);
  const std::size_t initial_count = static_cast<std::size_t>(std::count_if(
      implementation.states.begin(), implementation.states.end(),
      [](const State& state) { return state.initial; }));
  for (const State& state : implementation.states) {
    if (!state.initial) continue;
    active_states_.emplace(state.context, state.name);
    active_state_ids_.at(state.context_id) = state.state_id;
    for (const auto& [field, value] : initial_values(state)) {
      values_.emplace(initial_count == 1U ? field : state_key(state.context, field), value);
    }
  }
  for (const auto& [context, state_name] : initial_states) {
    const State& state = find_state(implementation, state_name);
    if (state.context != context) {
      throw Error("initial override '" + state_name + "' does not belong to @" + context);
    }
    const State& previous = find_state(implementation, active_states_.at(context));
    for (const Field& field : previous.fields) {
      values_.erase(initial_count == 1U ? field.name : state_key(context, field.name));
    }
    active_states_.insert_or_assign(context, state_name);
    active_state_ids_.at(state.context_id) = state.state_id;
    for (const auto& [field, value] : initial_values(state)) {
      values_.insert_or_assign(initial_count == 1U ? field : state_key(context, field), value);
    }
    verify_invariants(state, initial_values(state), 0);
  }
  for (const TraceDeclaration& trace : implementation.traces) {
    if (trace.capture_mode == TraceCaptureMode::Static) continue;
    TraceSnapshot snapshot = capture_seeds(trace);
    if (trace.capture_mode == TraceCaptureMode::Projected) {
      snapshot.causal_gaps.push_back(
          "projected capture omits decisions outside selected @ contexts");
    }
    captured_traces_.emplace(trace.name, std::move(snapshot));
  }
}

Engine Engine::from_procedure(Program program, std::string_view procedure_name,
                              SolverEncoding encoding) {
  if (program.empty()) throw Error("cannot start a procedure from an empty program");
  const auto& procedures = program.implementation()->procedures;
  const auto found = procedures.find(procedure_name);
  if (found == procedures.end()) {
    throw Error("unknown procedure '" + std::string(procedure_name) + "'");
  }
  std::map<std::string, std::string, std::less<>> initial_states;
  for (const StateBinding& binding : found->second.initial_states) {
    initial_states.emplace(binding.context, binding.state);
  }
  const std::string initial_context = found->second.initial_context;
  Engine result(std::move(program), std::move(initial_states), encoding);
  result.procedure_name_ = std::string(procedure_name);
  result.initial_context_ = initial_context;
  return result;
}

ParallelStepResult Engine::step_parallel(const std::vector<Event>& events) {
  if (round_ == std::numeric_limits<std::uint64_t>::max()) {
    throw Error("simulation round overflow");
  }
  return step_parallel_at(events, round_ + 1U);
}

ParallelStepResult Engine::step_parallel_at(const std::vector<Event>& events,
                                            std::uint64_t round_id) {
  std::vector<std::pair<Event, std::string>> inputs;
  inputs.reserve(events.size());
  for (const Event& event : events) inputs.emplace_back(event, std::string{});
  return step_inputs_at(inputs, round_id);
}

StepResult Engine::step_transition(const TransitionInput& transition) {
  ParallelStepResult result = step_transitions({transition});
  return std::move(result.transitions.front());
}

ParallelStepResult Engine::step_transitions(
    const std::vector<TransitionInput>& transitions) {
  if (round_ == std::numeric_limits<std::uint64_t>::max()) {
    throw Error("simulation round overflow");
  }
  return step_transitions_at(transitions, round_ + 1U);
}

ParallelStepResult Engine::step_transitions_at(
    const std::vector<TransitionInput>& transitions, std::uint64_t round_id) {
  const Program::Impl& program = *program_.implementation();
  std::vector<std::pair<Event, std::string>> inputs;
  inputs.reserve(transitions.size());
  for (const TransitionInput& input : transitions) {
    const auto indexed = program.transition_index.find(input.transition);
    if (indexed == program.transition_index.end()) {
      throw Error("unknown injected transition '" + input.transition + "'");
    }
    const Transition& transition = program.transitions[indexed->second];
    inputs.emplace_back(Event{transition.event, input.fields}, input.transition);
  }
  return step_inputs_at(inputs, round_id);
}

ParallelStepResult Engine::step_occurrences_at(
    const std::vector<OccurrenceInput>& occurrences,
    std::uint64_t round_id) {
  if (occurrences.empty()) throw Error("a replay round needs at least one occurrence");
  const Program::Impl& program = *program_.implementation();
  std::vector<std::pair<Event, std::string>> inputs;
  inputs.reserve(occurrences.size());
  for (const OccurrenceInput& occurrence : occurrences) {
    if (!occurrence.target_procedure.empty() &&
        occurrence.target_procedure != procedure_name_) {
      throw Error("occurrence targets another procedure instance");
    }
    if (!occurrence.target_context.empty() &&
        occurrence.target_context != initial_context_) {
      throw Error("occurrence target context does not match the Engine entry");
    }
    if (occurrence.kind == OccurrenceInputKind::Event) {
      if (occurrence.event.empty() || occurrence.symbol != occurrence.event) {
        throw Error("stored Event occurrence has inconsistent identity");
      }
      inputs.emplace_back(Event{occurrence.event, occurrence.fields},
                          std::string{});
      continue;
    }
    const auto indexed = program.transition_index.find(occurrence.symbol);
    if (indexed == program.transition_index.end()) {
      throw Error("stored occurrence references unknown transition '" +
                  occurrence.symbol + "'");
    }
    const Transition& transition = program.transitions[indexed->second];
    if (transition.event != occurrence.event) {
      throw Error("stored Transition occurrence has inconsistent Event identity");
    }
    inputs.emplace_back(Event{occurrence.event, occurrence.fields},
                        occurrence.symbol);
  }
  return step_inputs_at(inputs, round_id);
}

ParallelStepResult Engine::step_inputs_at(
    const std::vector<std::pair<Event, std::string>>& inputs,
    std::uint64_t round_id) {
  if (inputs.empty()) throw Error("a parallel step needs at least one transition");
  if (round_id == 0U || round_id <= round_) {
    throw Error("causal RoundId must advance monotonically for an Engine");
  }
  const Program::Impl& program = *program_.implementation();
  FunctionScope function_scope(program.functions, &program.relations, &program.types);
  const RoundPreparation preparation{program, *this, active_state_ids_, procedure_name_,
                                     encoding_, round_id};
  auto prepared = preparation.prepare(inputs);

  std::vector<StateId> next_active_ids = active_state_ids_;
  std::vector<StateId> round_targets(active_state_ids_.size(), invalid_dense_id);
  for (const PreparedStep& decision : prepared) {
    for (const auto& target : decision.choice.route.to) {
      const auto context_id = target.binding.context_id;
      const auto state_id = target.binding.state_id;
      StateId& selected = round_targets.at(context_id);
      if (selected != invalid_dense_id && selected != state_id) {
        throw Error("parallel transitions choose different states for @" +
                    program.context_names.at(context_id));
      }
      selected = state_id;
      next_active_ids.at(context_id) = state_id;
    }
  }
  std::map<std::string, std::string, std::less<>> next_active = active_states_;
  for (ContextId context_id = 0; context_id < round_targets.size(); ++context_id) {
    if (round_targets[context_id] == invalid_dense_id) continue;
    next_active.insert_or_assign(program.context_names.at(context_id),
                                 find_state(program, round_targets[context_id]).name);
  }
  std::map<std::string, Value, std::less<>> next = values_;
  for (const auto& [context, target_state] : next_active) {
    const auto previous = active_states_.find(context);
    if (previous == active_states_.end() || previous->second == target_state) continue;
    const State& old_state = find_state(program, previous->second);
    for (const Field& field : old_state.fields) {
      next.erase(active_states_.size() == 1U ? field.name : state_key(context, field.name));
    }
  }
  std::map<std::string, std::vector<Value>, std::less<>> candidates;
  for (const PreparedStep& decision : prepared) {
    for (const auto& [field, value] : decision.writes) {
      candidates[field].push_back(value);
    }
  }
  for (const auto& [name, values] : candidates) {
    if (values.size() == 1) {
      next.insert_or_assign(name, values.front());
      continue;
    }
    const std::size_t dot = name.find('.');
    const std::string context =
        dot == std::string::npos && next_active.size() == 1U
            ? next_active.begin()->first
            : (dot == std::string::npos ? "" : name.substr(0, dot));
    const std::string field_name = dot == std::string::npos ? name : name.substr(dot + 1U);
    const Field& field = find_field(find_state(program, next_active.at(context)), field_name);
    if (field.merge == Field::Merge::Reject) {
      throw Error("parallel transitions write the same field '" + name + "'");
    }
    if (field.merge == Field::Merge::Equal) {
      if (!std::all_of(values.begin() + 1, values.end(),
                       [&](const Value& value) { return value == values.front(); })) {
        throw Error("equal merge disagrees for field '" + name + "'");
      }
      next.insert_or_assign(name, values.front());
      continue;
    }
    if (next.at(name).kind() == Value::Kind::StringSet) {
      StringSet merged = next.at(name).as_string_set();
      for (const Value& value : values) {
        const StringSet& candidate = value.as_string_set();
        merged.values.insert(candidate.values.begin(), candidate.values.end());
      }
      next.insert_or_assign(name, Value(std::move(merged)));
      continue;
    }
    ValueSet merged = next.at(name).as_set();
    for (const Value& value : values) {
      const auto& candidate = value.as_set().values;
      merged.values.insert(merged.values.end(), candidate.begin(), candidate.end());
    }
    next.insert_or_assign(name, Value(std::move(merged)));
  }
  for (const auto& [context, state_name] : next_active) {
    const State& state = find_state(program, state_name);
    const auto local = local_state_values(next, context, state);
    // Admission applies to the final owned fields, after all proposals merge.
    // Check before publishing any state, round, trace or causal-writer updates.
    for (const Field& field : state.fields) {
      if (!static_type_constraint_accepts(local.at(field.name), *field.type,
                                          program.types)) {
        throw Error("field '" + state_key(context, field.name) +
                    "' leaves its finite domain after merge");
      }
    }
    verify_invariants(state, local, round_id);
  }

  ParallelStepResult result;
  result.round = round_id;
  result.state = next;
  const Embedding before_embedding{active_states_, values_};
  const Embedding after_embedding{next_active, next};
  const EmbeddingDelta round_delta =
      diff_embedding(before_embedding, after_embedding);
  const std::string before_digest = embedding_digest(before_embedding);
  const std::string after_digest = embedding_digest(after_embedding);
  if (apply_embedding_delta(before_embedding, round_delta) != after_embedding) {
    throw Error("internal EmbeddingDelta round reconstruction failed");
  }
  result.transitions.reserve(prepared.size());
  for (std::size_t index = 0; index < prepared.size(); ++index) {
    PreparedStep& decision = prepared[index];
    StepResult step_result;
    step_result.round = result.round;
    step_result.id = "r" + std::to_string(result.round) + ":" + std::to_string(index);
    const auto& [family, route] = decision.choice;
    const auto& [event, injected] = decision.request;
    step_result.case_name = route.name;
    step_result.transition_family = family.name;
    step_result.transition = family.path(route);
    step_result.input.kind = injected.empty() ? OccurrenceInputKind::Event
                                              : OccurrenceInputKind::Transition;
    step_result.input.symbol = injected.empty() ? event.name : injected;
    step_result.input.event = event.name;
    step_result.input.fields = event.fields;
    step_result.input.target_procedure = procedure_name_;
    step_result.input.target_context = initial_context_;
    step_result.optimization_scope = family.optimization_scope;
    step_result.optimized_score = std::move(decision.optimized_score);
    step_result.from_state = binding_set_text(route.from);
    step_result.to_state = target_set_text(route.to);
    step_result.before_active_states = active_states_;
    step_result.active_states = next_active;
    step_result.before_state = values_;
    step_result.state = next;
    step_result.before_embedding_digest = before_digest;
    step_result.embedding_digest = after_digest;
    step_result.delta = round_delta;
    step_result.actions = std::move(decision.actions);
    step_result.reads = route.reads;
    step_result.writes = route.writes;
    const auto include_writers = [&](const auto& writers, const std::string& key) {
      if (const auto found = writers.find(key); found != writers.end()) {
        step_result.causal_predecessors.insert(found->second.begin(), found->second.end());
      }
    };
    for (const auto& binding : route.from) include_writers(last_state_writers_, binding.context);
    for (const auto& field : route.reads) include_writers(last_writers_, field);
    result.transitions.push_back(std::move(step_result));
  }

  for (const auto& [field, values] : candidates) {
    static_cast<void>(values);
    last_writers_[field].clear();
  }
  for (const StepResult& decision : result.transitions) {
    for (const std::string& field : decision.writes) {
      last_writers_[field].insert(decision.id);
    }
  }
  for (const PreparedStep& decision : prepared) {
    for (const auto& target : decision.choice.route.to) {
      last_state_writers_[target.binding.context].clear();
    }
  }
  for (std::size_t index = 0; index < prepared.size(); ++index) {
    for (const auto& target : prepared[index].choice.route.to) {
      last_state_writers_[target.binding.context].insert(result.transitions[index].id);
    }
  }

  round_ = round_id;
  active_states_ = std::move(next_active);
  active_state_ids_ = std::move(next_active_ids);
  values_ = std::move(next);

  for (auto& [name, trace] : captured_traces_) {
    static_cast<void>(name);
    capture_engine_round(trace, result, active_states_, procedure_name_);
  }
  return result;
}

StepResult Engine::step(const Event& event) {
  ParallelStepResult result = step_parallel(std::vector<Event>{event});
  return std::move(result.transitions.front());
}

std::string Engine::current_state() const {
  if (active_states_.size() == 1U && active_states_.begin()->first.empty()) {
    return active_states_.begin()->second;
  }
  std::string result = "{";
  bool first = true;
  for (const auto& [context, state] : active_states_) {
    if (!first) result += ", ";
    first = false;
    result += state;
    if (!context.empty()) result += "@" + context;
  }
  return result + "}";
}
const std::map<std::string, std::string, std::less<>>& Engine::current_states() const noexcept {
  return active_states_;
}

const std::string& Engine::initial_context() const noexcept { return initial_context_; }
std::uint64_t Engine::current_round() const noexcept { return round_; }
const std::map<std::string, Value, std::less<>>& Engine::values() const { return values_; }

}  // namespace dtessl
