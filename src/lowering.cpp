#include "lowering.hpp"
#include "internal_ast.hpp"

#include <algorithm>
#include <functional>
#include <iterator>

namespace dtessl::internal {

namespace {

void validate_schema(StateSchema& schema) {
  constexpr std::size_t schema_depth_limit = 64U;
  constexpr std::size_t schema_node_limit = 4096U;
  std::size_t node_count = 1U;
  std::set<std::string, std::less<>> canonical_paths;
  canonical_paths.insert(schema.name);
  std::function<void(StateSchemaNode&, std::string_view, std::size_t)> validate =
      [&](StateSchemaNode& node, std::string_view parent, std::size_t depth) {
        if (depth > schema_depth_limit) {
          throw Error("recursive state schema exceeds depth limit", node.line, node.column);
        }
        if (++node_count > schema_node_limit) {
          throw Error("recursive state schema exceeds node limit", node.line, node.column);
        }
        node.canonical_path = std::string(parent) + "." + node.name;
        if (!canonical_paths.insert(node.canonical_path).second) {
          throw Error("recursive state path is duplicated: '" + node.canonical_path + "'",
                      node.line, node.column);
        }
        std::set<std::string, std::less<>> sibling_names;
        for (StateSchemaNode& child : node.children) {
          if (!sibling_names.insert(child.name).second) {
            throw Error("recursive state repeats child '" + child.name + "'", child.line,
                        child.column);
          }
          validate(child, node.canonical_path, depth + 1U);
        }
        if (node.kind == StateSchemaNode::Kind::Choice) {
          if (node.children.size() < 2U ||
              std::any_of(node.children.begin(), node.children.end(),
                          [](const StateSchemaNode& child) {
                            return child.kind != StateSchemaNode::Kind::Control;
                          })) {
            throw Error("recursive choice must contain control alternatives", node.line,
                        node.column);
          }
        }
        if (node.kind == StateSchemaNode::Kind::Value && !node.children.empty()) {
          throw Error("typed state value cannot contain child states", node.line, node.column);
        }
      };
  std::set<std::string, std::less<>> root_names;
  for (StateSchemaNode& child : schema.root.children) {
    if (!root_names.insert(child.name).second) {
      throw Error("state schema repeats root child '" + child.name + "'", child.line,
                  child.column);
    }
    validate(child, schema.name, 1U);
  }
}

std::string capture_instance_name(const CaptureBinding& binding) {
  if (binding.session == "default") return binding.trace;
  return binding.trace + "/" + binding.session;
}

}  // namespace

void lower_state(Program::Impl& program, StateSchema schema) {
  validate_schema(schema);
  State root;
  root.name = schema.name;
  root.context = schema.context;
  root.initial = schema.initial;
  root.invariants = schema.invariants;
  root.captures = schema.captures;
  root.line = schema.line;
  root.column = schema.column;
  const auto append_owned_members = [&](const StateSchemaNode& owner, State& lowered) {
    std::function<void(const StateSchemaNode&, std::string)> visit =
        [&](const StateSchemaNode& node, std::string prefix) {
          if (node.kind == StateSchemaNode::Kind::Choice) return;
          if (node.kind == StateSchemaNode::Kind::Value) {
            Field field = *node.value;
            if (!prefix.empty()) field.name = prefix + "." + field.name;
            lowered.fields.push_back(std::move(field));
            return;
          }
          lowered.invariants.insert(lowered.invariants.end(), node.invariants.begin(),
                                    node.invariants.end());
          for (const StateSchemaNode& child : node.children) {
            std::string child_prefix = prefix;
            if (child.kind == StateSchemaNode::Kind::Control) {
              child_prefix += (child_prefix.empty() ? "" : ".") + child.name;
            }
            visit(child, std::move(child_prefix));
          }
        };
    for (const StateSchemaNode& child : owner.children) {
      if (child.kind == StateSchemaNode::Kind::Choice) continue;
      visit(child, {});
    }
  };
  append_owned_members(schema.root, root);
  program.states.push_back(std::move(root));

  std::function<void(const StateSchemaNode&, std::vector<std::string>)> lower =
      [&](const StateSchemaNode& node, std::vector<std::string> ancestors) {
        if (node.kind == StateSchemaNode::Kind::Choice) {
          const std::string context = schema.context + "::" + node.canonical_path;
          for (std::size_t index = 0; index < node.children.size(); ++index) {
            const StateSchemaNode& alternative = node.children[index];
            State state;
            state.name = alternative.canonical_path;
            state.context = context;
            state.initial = index == 0U;
            state.ancestors = ancestors;
            state.line = alternative.line;
            state.column = alternative.column;
            state.invariants = alternative.invariants;
            state.captures = schema.captures;
            if (alternative.product_branch) {
              std::function<void(const StateSchemaNode&)> collect_aliases =
                  [&](const StateSchemaNode& structural) {
                    if (structural.kind == StateSchemaNode::Kind::Choice) return;
                    if (structural.kind == StateSchemaNode::Kind::Control) {
                      const std::string relative =
                          structural.canonical_path.substr(alternative.canonical_path.size());
                      state.aliases.push_back(node.canonical_path + relative);
                    }
                    for (const StateSchemaNode& child : structural.children) {
                      collect_aliases(child);
                    }
                  };
              for (const StateSchemaNode& child : alternative.children) {
                collect_aliases(child);
              }
            }
            append_owned_members(alternative, state);
            program.states.push_back(std::move(state));
            auto child_ancestors = ancestors;
            child_ancestors.push_back(alternative.canonical_path);
            for (const StateSchemaNode& child : alternative.children) {
              lower(child, child_ancestors);
            }
          }
          return;
        }
        for (const StateSchemaNode& child : node.children) lower(child, ancestors);
      };
  for (const StateSchemaNode& child : schema.root.children) lower(child, {});
  program.state_schemas.push_back(std::move(schema));
}

StateRelationTemplate lower_state_relation(Transition parsed) {
  StateRelationTemplate relation;
  relation.name = std::move(parsed.name);
  relation.context = std::move(parsed.declaration_context);
  relation.line = parsed.line;
  relation.column = parsed.column;
  for (auto& route : parsed.routes) {
    relation.routes.push_back(StateRelationRoute{std::move(route.name), std::move(route.from),
                                                 std::move(route.condition),
                                                 std::move(route.lexical_context)});
  }
  return relation;
}

RelationAlternatives relation_alternatives(const StateRelationTemplate& plan) {
  RelationAlternatives alternatives;
  for (const auto& route : plan.routes) {
    std::string label = route.name.empty() ? plan.name : plan.name + "_" + route.name;
    alternatives.push_back(
        {route.pattern,
         {RelationConstraint{
             std::move(label), route.pattern, route.condition, route.lexical_context, {}}}});
  }
  return alternatives;
}

RelationAlternatives conjoin(const RelationAlternatives& left,
                             const RelationAlternatives& right, std::size_t line,
                             std::size_t column) {
  RelationAlternatives product;
  for (const RelationMatcher& left_plan : left) {
    for (const RelationMatcher& right_plan : right) {
      RelationMatcher composed = left_plan;
      for (const StateBinding& source : right_plan.sources) {
        const auto same_context =
            std::find_if(composed.sources.begin(), composed.sources.end(),
                         [&](const StateBinding& existing) {
                           const std::string& left_context = existing.context;
                           const std::string& right_context = source.context;
                           return !left_context.empty() && left_context == right_context;
                         });
        if (same_context != composed.sources.end()) {
          if (same_context->state != source.state) {
            throw Error(
                "conjoined relation templates require incompatible "
                "states in the same context",
                line, column);
          }
          continue;
        }
        composed.sources.push_back(source);
      }
      composed.constraints.insert(composed.constraints.end(), right_plan.constraints.begin(),
                                  right_plan.constraints.end());
      product.push_back(std::move(composed));
    }
  }
  return product;
}

void append_route(Transition& transition, TransitionRoute route) {
  // The incremental from/to grammar starts with one unfinished route.
  auto& routes = transition.routes;
  if (routes.front().from.empty())
    routes.front() = std::move(route);
  else
    routes.push_back(std::move(route));
}

void lower_relation_routes(Transition& transition, RelationAlternatives alternatives,
                           const TransitionRoute& branch) {
  for (auto& matcher : alternatives) {
    auto route = branch;
    if (route.name.empty()) {
      for (const auto& constraint : matcher.constraints) {
        if (!route.name.empty()) route.name += "_and_";
        route.name += constraint.name;
      }
    }
    route.from = std::move(matcher.sources);
    route.relation_constraints = std::move(matcher.constraints);
    append_route(transition, std::move(route));
  }
}

void aggregate_distributed_captures(Program::Impl& program) {
  struct Aggregate {
    std::set<std::pair<std::string, std::string>> states;
    std::set<std::string, std::less<>> transitions;
    std::set<std::string, std::less<>> procedures;
  };
  std::map<CaptureBinding, Aggregate> aggregates;
  for (const State& state : program.states) {
    for (const CaptureBinding& binding : state.captures) {
      aggregates[binding].states.emplace(state.context, state.name);
    }
  }
  for (const Transition& transition : program.transitions) {
    for (const CaptureBinding& binding : transition.captures) {
      aggregates[binding].transitions.insert(transition.name);
    }
  }
  for (const auto& [name, procedure] : program.procedures) {
    for (const CaptureBinding& binding : procedure.captures) {
      aggregates[binding].procedures.insert(name);
    }
  }

  for (const auto& [binding, aggregate] : aggregates) {
    const std::string instance_name = capture_instance_name(binding);
    auto instance = std::find_if(
        program.traces.begin(), program.traces.end(),
        [&](const TraceDeclaration& trace) { return trace.name == instance_name; });
    if (instance == program.traces.end()) {
      TraceDeclaration generated;
      const auto templ = std::find_if(
          program.traces.begin(), program.traces.end(),
          [&](const TraceDeclaration& trace) { return trace.name == binding.trace; });
      if (templ != program.traces.end()) generated = *templ;
      generated.name = instance_name;
      if (generated.capture_mode == TraceCaptureMode::Static) {
        generated.capture_mode = TraceCaptureMode::Projected;
      }
      program.traces.push_back(std::move(generated));
      instance = std::prev(program.traces.end());
    } else if (instance->capture_mode == TraceCaptureMode::Static) {
      instance->capture_mode = TraceCaptureMode::Projected;
    }
    for (const auto& [context, state] : aggregate.states) {
      const bool duplicate = std::any_of(
          instance->capture.begin(), instance->capture.end(), [&](const StateBinding& item) {
            return item.context == context && item.state == state;
          });
      if (!duplicate) instance->capture.push_back(StateBinding{state, context});
    }
    instance->paths.insert(aggregate.transitions.begin(), aggregate.transitions.end());
    instance->captured_procedures.insert(aggregate.procedures.begin(),
                                         aggregate.procedures.end());
  }
}

}  // namespace dtessl::internal
