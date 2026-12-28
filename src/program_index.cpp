#include "internal_ast.hpp"

#include <algorithm>
#include <iterator>
#include <unordered_set>

namespace dtessl::internal {

const State& find_state(const Program::Impl& program, std::string_view name) {
  if (!program.state_index.empty()) {
    if (const auto indexed = program.state_index.find(name);
        indexed != program.state_index.end()) {
      return program.states.at(program.state_positions_by_id.at(indexed->second));
    }
    if (const auto alias = program.state_alias_index.find(name);
        alias != program.state_alias_index.end()) {
      return program.states.at(program.state_positions_by_id.at(alias->second));
    }
    throw Error("unknown state '" + std::string(name) + "'");
  }
  const auto found = std::find_if(program.states.begin(), program.states.end(),
                                  [&](const State& state) { return state.name == name; });
  if (found == program.states.end()) {
    throw Error("unknown state '" + std::string(name) + "'");
  }
  return *found;
}

const State& find_state(const Program::Impl& program, StateId state_id) {
  if (state_id >= program.state_positions_by_id.size()) {
    throw Error("invalid encoded StateId");
  }
  return program.states.at(program.state_positions_by_id[state_id]);
}

const Field& find_field(const State& state, std::string_view name) {
  const auto found = std::find_if(state.fields.begin(), state.fields.end(),
                                  [&](const Field& field) { return field.name == name; });
  if (found == state.fields.end()) {
    throw Error("state '" + state.name + "' has no field '" + std::string(name) + "'");
  }
  return *found;
}

std::string state_key(std::string_view context, std::string_view field) {
  return context.empty() ? std::string(field)
                         : std::string(context) + "." + std::string(field);
}

std::map<std::string, Value, std::less<>> local_state_values(
    const std::map<std::string, Value, std::less<>>& values,
    std::string_view context, const State& state) {
  std::map<std::string, Value, std::less<>> result;
  for (const Field& field : state.fields) {
    auto found = values.find(state_key(context, field.name));
    if (found == values.end()) found = values.find(field.name);
    if (found == values.end()) {
      throw Error("missing field '" + state_key(context, field.name) + "'");
    }
    result.emplace(field.name, found->second);
  }
  return result;
}

std::string binding_set_text(const std::vector<StateBinding>& bindings) {
  std::string result = "{";
  for (std::size_t index = 0; index < bindings.size(); ++index) {
    if (index != 0) result += ", ";
    result += bindings[index].state;
    if (!bindings[index].context.empty()) result += "@" + bindings[index].context;
  }
  result += "}";
  return result;
}

std::string target_set_text(const std::vector<TransitionTarget>& targets) {
  std::vector<StateBinding> bindings;
  bindings.reserve(targets.size());
  for (const TransitionTarget& target : targets) bindings.push_back(target.binding);
  return binding_set_text(bindings);
}

void index_states(Program::Impl& program) {
  program.state_index.clear();
  std::map<std::string, std::size_t, std::less<>> initials_per_context;
  for (const State& state : program.states) {
    if (!program.state_index.emplace(state.name, invalid_dense_id).second) {
      throw Error("duplicate state '" + state.name + "'", state.line, state.column);
    }
    initials_per_context[state.context] += state.initial ? 1U : 0U;
    std::unordered_set<std::string> fields;
    for (const Field& field : state.fields) {
      if (!fields.insert(field.name).second) {
        throw Error("duplicate field '" + field.name + "' in state '" + state.name + "'",
                    field.line, field.column);
      }
    }
  }
  program.context_index.clear();
  program.context_names.clear();
  for (const auto& [context, count] : initials_per_context) {
    if (count != 1U) {
      throw Error("context '" + context + "' must have exactly one initial state",
                  program.states.front().line, program.states.front().column);
    }
    const ContextId id = program.context_names.size();
    program.context_index.emplace(context, id);
    program.context_names.push_back(context);
  }
  program.state_positions_by_id.clear();
  StateId next_state_id = 0;
  for (auto& [name, id] : program.state_index) {
    static_cast<void>(name);
    id = next_state_id++;
  }
  program.state_positions_by_id.resize(program.states.size());
  for (std::size_t position = 0; position < program.states.size(); ++position) {
    State& state = program.states[position];
    state.context_id = program.context_index.at(state.context);
    state.state_id = program.state_index.at(state.name);
    program.state_positions_by_id[state.state_id] = position;
  }
  program.state_alias_index.clear();
  for (const State& state : program.states) {
    for (const std::string& alias : state.aliases) {
      if (program.state_index.contains(alias) ||
          !program.state_alias_index.emplace(alias, state.state_id).second) {
        throw Error("structural state alias is duplicated: '" + alias + "'",
                    state.line, state.column);
      }
    }
  }
  program.raw_key_map = RawKeyMap{};
  for (const std::string& context : program.context_names) {
    static_cast<void>(program.raw_key_map.add(RawSlotKind::Control, context));
  }
  std::set<std::string, std::less<>> raw_value_paths;
  for (const State& state : program.states) {
    for (const Field& field : state.fields) {
      raw_value_paths.insert(state_key(state.context, field.name));
    }
  }
  for (const std::string& path : raw_value_paths) {
    static_cast<void>(program.raw_key_map.add(RawSlotKind::Value, path));
  }
  for (auto& [name, procedure] : program.procedures) {
    static_cast<void>(name);
    std::set<std::string, std::less<>> contexts;
    for (StateBinding& binding : procedure.initial_states) {
      const State& state = find_state(program, binding.state);
      if (binding.context.empty()) binding.context = state.context;
      binding.context_id = state.context_id;
      binding.state_id = state.state_id;
      if (binding.context != state.context) {
        throw Error("procedure initial state '" + state.name + "' belongs to @" +
                        state.context + ", not @" + binding.context,
                    binding.line, binding.column);
      }
      if (!contexts.insert(binding.context).second) {
        throw Error("procedure initial combination repeats @" + binding.context,
                    binding.line, binding.column);
      }
    }
  }
}

namespace {

// Both encodings group routes by the ordered set of source contexts.
// Keys and lookups remain independent for reference and dense execution.
template <typename Bucket, typename Context, typename StateKey>
void index_signature(std::vector<Bucket>& buckets,
                     std::vector<std::pair<Context, StateKey>> signature,
                     RouteId route_id) {
  std::sort(signature.begin(), signature.end());
  std::vector<Context> contexts;
  std::vector<StateKey> states;
  for (auto& [context, state] : signature) {
    contexts.push_back(std::move(context));
    states.push_back(std::move(state));
  }
  auto bucket = std::find_if(buckets.begin(), buckets.end(),
                             [&](const Bucket& item) { return item.contexts == contexts; });
  if (bucket == buckets.end()) {
    buckets.push_back({std::move(contexts), {}});
    bucket = std::prev(buckets.end());
  }
  bucket->routes[std::move(states)].push_back(route_id);
}

}  // namespace

void index_routes(Program::Impl& program) {
  program.transition_index.clear();
  program.event_index.clear();
  program.route_state_index.clear();
  program.dense_route_state_index.clear();
  program.dense_route_state_index.resize(program.transitions.size());
  for (std::size_t index = 0; index < program.transitions.size(); ++index) {
    const Transition& transition = program.transitions[index];
    program.transition_index.emplace(transition.name, index);
    program.event_index[transition.event].push_back(index);
    for (RouteId route_index = 0; route_index < transition.routes.size(); ++route_index) {
      const auto& sources = transition.routes[route_index].from;
      std::vector<std::pair<std::string, std::string>> signature;
      std::vector<std::pair<ContextId, StateId>> dense_signature;
      for (const StateBinding& binding : sources) {
        signature.emplace_back(binding.context, binding.state);
        dense_signature.emplace_back(binding.context_id, binding.state_id);
      }
      index_signature(program.route_state_index[transition.name], std::move(signature),
                      route_index);
      index_signature(program.dense_route_state_index[index], std::move(dense_signature),
                      route_index);
    }
  }
}

}  // namespace dtessl::internal
