#include "verification.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <unordered_set>

namespace dtessl::internal {

namespace {

void verify_state_templates(Program::Impl& program) {
  for (auto& [name, relation] : program.state_relation_templates) {
    if (program.types.contains(name) || program.functions.contains(name) ||
        program.relations.contains(name)) {
      throw Error("state relation name '" + name +
                      "' conflicts with a type, function, or value relation",
                  relation.line, relation.column);
    }
    if (!relation.context.empty() && !program.context_index.contains(relation.context)) {
      throw Error("unknown relation context @" + relation.context, relation.line,
                  relation.column);
    }
    for (StateRelationRoute& route : relation.routes) {
      TypeEnvironment source_types;
      std::set<std::string, std::less<>> source_contexts;
      for (StateBinding& binding : route.pattern) {
        const State& source = find_state(program, binding.state);
        if (binding.context.empty()) binding.context = source.context;
        binding.context_id = source.context_id;
        binding.state_id = source.state_id;
        if (binding.context != source.context) {
          throw Error("state '" + source.name + "' belongs to @" + source.context + ", not @" +
                          binding.context,
                      binding.line, binding.column);
        }
        if (!source_contexts.insert(binding.context).second) {
          throw Error("state relation source repeats context @" + binding.context, binding.line,
                      binding.column);
        }
        for (const Field& field : source.fields) {
          source_types.emplace(state_key(binding.context, field.name), *field.type);
          if (route.pattern.size() == 1U) {
            source_types.emplace(field.name, *field.type);
          }
        }
      }
      const TypeEnvironment scoped = lexical_context_types(source_types, route.lexical_context,
                                                           relation.line, relation.column);
      if (infer_type(route.condition, scoped, {}, {}, program.types).kind !=
          DataType::Kind::Bool) {
        throw Error("where clause in state relation '" + name + "' must be bool", relation.line,
                    relation.column);
      }
    }
  }
}

void normalize_sources(const Program::Impl& program, std::vector<StateBinding>& bindings) {
  std::vector<StateBinding> normalized;
  for (StateBinding binding : bindings) {
    if (binding.state != "_") {
      binding.state = find_state(program, binding.state).name;
    }
    if (std::none_of(normalized.begin(), normalized.end(), [&](const StateBinding& item) {
          return item.state == binding.state && item.context == binding.context;
        })) {
      normalized.push_back(std::move(binding));
    }
  }
  bindings = std::move(normalized);
}

void normalize_targets(const Program::Impl& program, std::vector<TransitionTarget>& targets) {
  std::vector<TransitionTarget> normalized;
  for (TransitionTarget target : targets) {
    target.binding.state = find_state(program, target.binding.state).name;
    const auto existing =
        std::find_if(normalized.begin(), normalized.end(), [&](const TransitionTarget& item) {
          return item.binding.state == target.binding.state &&
                 item.binding.context == target.binding.context;
        });
    if (existing == normalized.end()) {
      normalized.push_back(std::move(target));
    } else {
      existing->assignments.insert(existing->assignments.end(),
                                   std::make_move_iterator(target.assignments.begin()),
                                   std::make_move_iterator(target.assignments.end()));
    }
  }
  targets = std::move(normalized);
}

void expand_ancestors(const Program::Impl& program, TransitionRoute& route) {
  auto& bindings = route.from;
  std::vector<StateBinding> expanded;
  for (const StateBinding& binding : bindings) {
    if (binding.state != "_") {
      const State& state = find_state(program, binding.state);
      for (const std::string& ancestor : state.ancestors) {
        if (std::none_of(bindings.begin(), bindings.end(),
                         [&](const StateBinding& item) { return item.state == ancestor; }) &&
            std::none_of(expanded.begin(), expanded.end(),
                         [&](const StateBinding& item) { return item.state == ancestor; })) {
          expanded.push_back(StateBinding{ancestor, {}, binding.line, binding.column});
        }
      }
    }
    expanded.push_back(binding);
  }
  bindings = std::move(expanded);
  std::vector<TransitionTarget> recursive_targets;
  for (const TransitionTarget& target : route.to) {
    const State& state = find_state(program, target.binding.state);
    for (const std::string& ancestor : state.ancestors) {
      if (std::none_of(
              route.to.begin(), route.to.end(),
              [&](const TransitionTarget& item) { return item.binding.state == ancestor; }) &&
          std::none_of(
              recursive_targets.begin(), recursive_targets.end(),
              [&](const TransitionTarget& item) { return item.binding.state == ancestor; })) {
        recursive_targets.push_back(TransitionTarget{
            StateBinding{ancestor, {}, target.binding.line, target.binding.column}, {}});
      }
    }
    recursive_targets.push_back(target);
  }
  route.to = std::move(recursive_targets);
}

void expand_routes(const Program::Impl& program, Transition& transition) {
  if (transition.routes.empty() ||
      std::any_of(transition.routes.begin(), transition.routes.end(),
                  [](const auto& route) { return route.from.empty() || route.to.empty(); })) {
    throw Error("transition '" + transition.name + "' needs from and to", transition.line,
                transition.column);
  }
  // Expand source-side wildcard patterns to a finite, statically known set
  // of executable alternatives. Target patterns remain forbidden.
  std::map<std::string, std::pair<std::size_t, std::size_t>, std::less<>> case_names;
  for (const TransitionRoute& route : transition.routes) {
    if (!route.name.empty()) {
      const auto location = std::pair{route.from.front().line, route.from.front().column};
      const auto [found, inserted] = case_names.emplace(route.name, location);
      if (!inserted && found->second != location) {
        throw Error("duplicate case name '" + transition.name + "." + route.name + "'",
                    transition.line, transition.column);
      }
    }
  }
  std::vector<TransitionRoute> expanded_routes;
  expanded_routes.reserve(transition.routes.size());
  for (auto& route : transition.routes) {
    normalize_sources(program, route.from);
    normalize_targets(program, route.to);
    expand_ancestors(program, route);
    if (std::none_of(route.from.begin(), route.from.end(),
                     [](const StateBinding& binding) { return binding.state == "_"; })) {
      expanded_routes.push_back(std::move(route));
      continue;
    }

    std::vector<std::vector<StateBinding>> sources(1);
    for (const StateBinding& binding : route.from) {
      if (binding.state != "_") {
        for (auto& source : sources) source.push_back(binding);
        continue;
      }
      if (binding.context.empty()) {
        throw Error("wildcard state pattern requires an explicit @ context", binding.line,
                    binding.column);
      }
      if (!program.context_index.contains(binding.context)) {
        throw Error("wildcard state pattern references unknown context @" + binding.context,
                    binding.line, binding.column);
      }
      // Preserve source order, then state declaration order within each wildcard.
      std::vector<std::vector<StateBinding>> next;
      for (const auto& source : sources) {
        for (const auto& state : program.states) {
          if (state.context != binding.context) continue;
          auto& item = next.emplace_back(source);
          item.push_back(StateBinding{state.name, binding.context, binding.line, binding.column});
        }
      }
      sources = std::move(next);
    }
    route.from.clear();
    for (auto& source : sources) {
      expanded_routes.emplace_back(route).from = std::move(source);
    }
  }
  transition.routes = std::move(expanded_routes);
}

bool bind_routes(const Program::Impl& program, Transition& transition) {
  auto& routes = transition.routes;
  const bool legacy_single = std::all_of(routes.begin(), routes.end(), [](const auto& route) {
    return route.from.size() == 1U && route.to.size() == 1U;
  });
  TypeEnvironment state_types;
  for (TransitionRoute& route : routes) {
    std::set<std::string, std::less<>> source_contexts;
    for (StateBinding& binding : route.from) {
      const State& source = find_state(program, binding.state);
      if (binding.context.empty()) binding.context = source.context;
      binding.context_id = source.context_id;
      binding.state_id = source.state_id;
      if (binding.context != source.context) {
        throw Error("state '" + source.name + "' belongs to @" + source.context + ", not @" +
                        binding.context,
                    binding.line, binding.column);
      }
      if (!source_contexts.insert(binding.context).second) {
        throw Error("transition source repeats context @" + binding.context, binding.line,
                    binding.column);
      }
      for (const Field& field : source.fields) {
        const std::string key = state_key(binding.context, field.name);
        const auto [found, inserted] = state_types.emplace(key, *field.type);
        if (!inserted && found->second != *field.type) {
          throw Error("alternative states disagree on field type '" + key + "'");
        }
        if (legacy_single) state_types.emplace(field.name, *field.type);
      }
    }
    std::set<std::string, std::less<>> target_contexts;
    for (TransitionTarget& target : route.to) {
      const State& state = find_state(program, target.binding.state);
      if (target.binding.context.empty()) target.binding.context = state.context;
      target.binding.context_id = state.context_id;
      target.binding.state_id = state.state_id;
      if (target.binding.context != state.context) {
        throw Error("state '" + state.name + "' belongs to @" + state.context + ", not @" +
                        target.binding.context,
                    target.binding.line, target.binding.column);
      }
      if (!target_contexts.insert(target.binding.context).second) {
        throw Error("transition target repeats context @" + target.binding.context,
                    target.binding.line, target.binding.column);
      }
    }
  }
  return legacy_single;
}

using EventSchemas = std::map<std::string, std::vector<Parameter>, std::less<>>;

TypeEnvironment verify_event_schema(const Transition& transition, EventSchemas& event_schemas) {
  std::unordered_set<std::string> parameters;
  TypeEnvironment event_types;
  for (const Parameter& parameter : transition.parameters) {
    if (!parameters.insert(parameter.name).second) {
      throw Error("duplicate event parameter '" + parameter.name + "'", parameter.line,
                  parameter.column);
    }
    event_types.emplace(parameter.name, *parameter.type);
  }
  const auto [schema, inserted] =
      event_schemas.emplace(transition.event, transition.parameters);
  if (!inserted) {
    const auto& previous = schema->second;
    if (previous.size() != transition.parameters.size()) {
      throw Error("event '" + transition.event + "' has inconsistent schemas", transition.line,
                  transition.column);
    }
    for (std::size_t index = 0; index < previous.size(); ++index) {
      if (previous[index].name != transition.parameters[index].name ||
          previous[index].type != transition.parameters[index].type) {
        throw Error("event '" + transition.event + "' has inconsistent schemas",
                    transition.line, transition.column);
      }
    }
  }
  return event_types;
}

void verify_constraints(const Program::Impl& program, Transition& transition,
                        const TypeEnvironment& event_types) {
  for (TransitionRoute& route : transition.routes) {
    for (RelationConstraint& constraint : route.relation_constraints) {
      TypeEnvironment constraint_types;
      for (StateBinding& binding : constraint.pattern) {
        const State& source = find_state(program, binding.state);
        if (binding.context.empty()) binding.context = source.context;
        binding.context_id = source.context_id;
        binding.state_id = source.state_id;
        for (const Field& field : source.fields) {
          constraint_types.emplace(state_key(binding.context, field.name), *field.type);
          if (constraint.pattern.size() == 1U) {
            constraint_types.emplace(field.name, *field.type);
          }
        }
      }
      const TypeEnvironment scoped = lexical_context_types(
          constraint_types, constraint.lexical_context, transition.line, transition.column);
      if (infer_type(constraint.condition, scoped, event_types, {}, program.types).kind !=
          DataType::Kind::Bool) {
        throw Error("relation template predicate must be bool", transition.line,
                    transition.column);
      }
      collect_reads(constraint.condition, scoped, {}, constraint.reads);
      if (!constraint.lexical_context.empty()) {
        std::set<std::string, std::less<>> qualified;
        for (const std::string& read : constraint.reads) {
          const std::string scoped_name = state_key(constraint.lexical_context, read);
          qualified.insert(scoped.contains(scoped_name) ? scoped_name : read);
        }
        constraint.reads = std::move(qualified);
      }
      route.reads.insert(constraint.reads.begin(), constraint.reads.end());
    }
  }
}

TypeEnvironment verify_optimization(const Program::Impl& program, const Transition& transition,
                                    const TypeEnvironment& event_types) {
  TypeEnvironment optimization_types;
  if (transition.optimized_score) {
    bool scope_found = false;
    for (const State& state : program.states) {
      if (state.context != transition.optimization_scope) continue;
      scope_found = true;
      for (const Field& field : state.fields) {
        const std::string qualified = state_key(transition.optimization_scope, field.name);
        const auto [qualified_type, inserted] =
            optimization_types.emplace(qualified, *field.type);
        if (!inserted && qualified_type->second != *field.type) {
          throw Error("states in optimization scope @" + transition.optimization_scope +
                          " disagree on field type '" + field.name + "'",
                      transition.line, transition.column);
        }
        const auto [local_type, local_inserted] =
            optimization_types.emplace(field.name, *field.type);
        if (!local_inserted && local_type->second != *field.type) {
          throw Error("states in optimization scope @" + transition.optimization_scope +
                          " disagree on field type '" + field.name + "'",
                      transition.line, transition.column);
        }
      }
    }
    if (!scope_found) {
      throw Error(
          "transition optimization references unknown scope @" + transition.optimization_scope,
          transition.line, transition.column);
    }
    const DataType score_type = infer_type(transition.optimized_score, optimization_types,
                                           event_types, {}, program.types);
    if (score_type.kind != DataType::Kind::Int && score_type.kind != DataType::Kind::Rational) {
      throw Error(
          "optimized_score in transition '" + transition.name + "' must be int or rational",
          transition.optimized_score->line, transition.optimized_score->column);
    }
  } else if (!transition.optimization_scope.empty()) {
    throw Error("transition @ scope requires optimized_score", transition.line,
                transition.column);
  }
  return optimization_types;
}

void verify_route_bodies(const Program::Impl& program, Transition& transition,
                         const TypeEnvironment& event_types,
                         const TypeEnvironment& optimization_types,
                         const ActionPortRegistry& action_ports, bool legacy_single) {
  auto& routes = transition.routes;
  const auto route_state_types = [&](const TransitionRoute& route) {
    TypeEnvironment result;
    for (const StateBinding& binding : route.from) {
      const State& source = find_state(program, binding.state);
      for (const Field& field : source.fields) {
        result.emplace(state_key(binding.context, field.name), *field.type);
        if (legacy_single) result.emplace(field.name, *field.type);
      }
    }
    return lexical_context_types(result, route.lexical_context, transition.line,
                                 transition.column);
  };
  for (const TransitionRoute& route : routes) {
    const TypeEnvironment local_types = route_state_types(route);
    if (infer_type(route.condition, local_types, event_types, {}, program.types).kind !=
        DataType::Kind::Bool) {
      throw Error("where clause in transition '" + transition.name + "' must be bool",
                  route.condition->line, route.condition->column);
    }
    if (route.obligation) {
      TypeEnvironment obligation_types = local_types;
      for (const TransitionTarget& target : route.to) {
        const State& target_state = find_state(program, target.binding.state);
        for (const Field& field : target_state.fields) {
          const std::string qualified = state_key(target.binding.context, field.name);
          const auto [found, inserted] = obligation_types.emplace(qualified, *field.type);
          if (!inserted && found->second != *field.type) {
            throw Error("transition ensure sees incompatible field type '" + qualified + "'",
                        transition.line, transition.column);
          }
          if (legacy_single) obligation_types.emplace(field.name, *field.type);
        }
      }
      verify_temporal_expression(route.obligation, obligation_types, program.types);
    }
  }
  for (const TransitionRoute& route : routes) {
    const TypeEnvironment local_types = route_state_types(route);
    for (const TransitionTarget& target : route.to) {
      const State& target_state = find_state(program, target.binding.state);
      std::unordered_set<std::string> assigned;
      for (const Assignment& assignment : target.assignments) {
        const Field& field = find_field(target_state, assignment.field);
        if (!assigned.insert(assignment.field).second) {
          throw Error("field '" + assignment.field + "' is assigned twice", assignment.line,
                      assignment.column);
        }
        if (assignment.value->kind == Expr::Kind::OptionLiteral &&
            assignment.value->children.empty()) {
          if (field.type->kind != DataType::Kind::Option) {
            throw Error("empty option [] requires an expected [T] type", assignment.line,
                        assignment.column);
          }
          assignment.value->resolved_type = field.type;
        } else if (!same_base_type(infer_type(assignment.value, local_types, event_types, {},
                                              program.types),
                                   *field.type)) {
          throw Error("assignment to '" + assignment.field + "' has the wrong type",
                      assignment.line, assignment.column);
        }
      }
    }
  }
  if (!legacy_single) {
    std::function<void(const std::shared_ptr<ActionExpr>&)> require_context =
        [&](const std::shared_ptr<ActionExpr>& action) {
          if (!action) return;
          if (action->kind == ActionExpr::Kind::Call && action->context.empty()) {
            throw Error("actions in a composite transition require explicit @ context",
                        transition.line, transition.column);
          }
          for (const auto& child : action->children) require_context(child);
        };
    for (const TransitionRoute& route : routes) require_context(route.action);
  }
  for (const TransitionRoute& route : routes) {
    const TypeEnvironment local_types = route_state_types(route);
    verify_route_action(program, transition, route, local_types, event_types, action_ports);
  }

  std::set<std::string, std::less<>> shadowed;
  for (const Parameter& parameter : transition.parameters) shadowed.insert(parameter.name);
  for (TransitionRoute& route : routes) {
    const TypeEnvironment local_types = route_state_types(route);
    collect_reads(route.condition, local_types, shadowed, route.reads);
    for (const TransitionTarget& target : route.to) {
      const State& target_state = find_state(program, target.binding.state);
      for (const Assignment& assignment : target.assignments) {
        route.writes.insert(legacy_single
                                ? assignment.field
                                : state_key(target.binding.context, assignment.field));
        collect_reads(assignment.value, local_types, shadowed, route.reads);
      }
      const auto matching_source =
          std::find_if(route.from.begin(), route.from.end(), [&](const StateBinding& source) {
            return source.context == target.binding.context &&
                   source.state == target.binding.state;
          });
      if (matching_source == route.from.end()) {
        for (const Field& field : target_state.fields) {
          route.writes.insert(legacy_single ? field.name
                                            : state_key(target.binding.context, field.name));
        }
      }
    }
    collect_action_reads(route.action, local_types, shadowed, route.reads);
    if (transition.optimized_score) {
      collect_reads(transition.optimized_score, optimization_types, shadowed, route.reads);
    }
    if (!route.lexical_context.empty()) {
      std::set<std::string, std::less<>> qualified;
      for (const std::string& read : route.reads) {
        const std::string scoped = state_key(route.lexical_context, read);
        qualified.insert(local_types.contains(scoped) ? scoped : read);
      }
      route.reads = std::move(qualified);
    }
  }
}

}  // namespace

void verify_routes(Program::Impl& program, const ActionPortRegistry& action_ports) {
  verify_state_templates(program);
  std::unordered_set<std::string> names;
  EventSchemas event_schemas;
  for (Transition& transition : program.transitions) {
    if (!names.insert(transition.name).second) {
      throw Error("duplicate transition '" + transition.name + "'", transition.line,
                  transition.column);
    }
    expand_routes(program, transition);
    const bool legacy_single = bind_routes(program, transition);
    const auto event_types = verify_event_schema(transition, event_schemas);
    verify_constraints(program, transition, event_types);
    const auto optimization_types = verify_optimization(program, transition, event_types);
    verify_route_bodies(program, transition, event_types, optimization_types, action_ports,
                        legacy_single);
  }
}

}  // namespace dtessl::internal
