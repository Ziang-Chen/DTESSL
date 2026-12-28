#include "lowering.hpp"
#include "type_model.hpp"
#include "internal_ast.hpp"

#include <algorithm>
#include <functional>

namespace dtessl::internal {

void lower_compact(Program::Impl& program, CompactDeclarations& declarations) {
  auto& [states, transitions, procedures, traces] = declarations;
  if (states.empty() && transitions.empty() && procedures.empty() && traces.empty()) return;

  std::map<std::string, std::string, std::less<>> parent;
  std::map<std::string, std::pair<std::size_t, std::size_t>, std::less<>> locations;
  for (const CompactStateDeclaration& declaration : states) {
    for (const std::string& name : declaration.names) {
      if (!parent.emplace(name, name).second) {
        throw Error("duplicate compact state '" + name + "'", declaration.line,
                    declaration.column);
      }
      locations.emplace(name, std::pair{declaration.line, declaration.column});
    }
  }
  if (parent.empty()) {
    const auto& declaration =
        !transitions.empty()  ? std::pair{transitions.front().line, transitions.front().column}
        : !procedures.empty() ? std::pair{procedures.front().line, procedures.front().column}
                              : std::pair{traces.front().line, traces.front().column};
    throw Error("compact model must declare states before use", declaration.first,
                declaration.second);
  }

  const auto find_root = [&](std::string name) {
    while (parent.at(name) != name) name = parent.at(name);
    return name;
  };
  const auto require_state = [&](std::string_view name, std::size_t line, std::size_t column) {
    if (!parent.contains(name)) {
      throw Error("compact model references unknown state '" + std::string(name) + "'", line,
                  column);
    }
  };
  for (auto& transition : transitions) {
    if (transition.unordered_from)
      std::sort(transition.from_states.begin(), transition.from_states.end());
    if (transition.unordered_to)
      std::sort(transition.to_states.begin(), transition.to_states.end());
    for (const std::string& state : transition.from_states) {
      require_state(state, transition.line, transition.column);
    }
    for (const std::string& state : transition.to_states) {
      require_state(state, transition.line, transition.column);
    }
    if (transition.from_states.size() != transition.to_states.size()) {
      throw Error("compact pattern/update containers must cover the same state axes",
                  transition.line, transition.column);
    }
    if (transition.unordered_from || transition.unordered_to) {
      std::set<std::string, std::less<>> sources(transition.from_states.begin(),
                                                 transition.from_states.end());
      std::set<std::string, std::less<>> targets(transition.to_states.begin(),
                                                 transition.to_states.end());
      if (sources != targets) {
        throw Error("unordered compact containers pair state axes by name", transition.line,
                    transition.column);
      }
      continue;
    }
    for (std::size_t index = 0; index < transition.from_states.size(); ++index) {
      const std::string left = find_root(transition.from_states[index]);
      const std::string right = find_root(transition.to_states[index]);
      if (left != right) {
        const std::string keep = std::min(left, right);
        const std::string merge = std::max(left, right);
        parent[merge] = keep;
      }
    }
  }
  for (auto& [name, root] : parent) root = find_root(name);

  std::map<std::string, std::string, std::less<>> contexts;
  for (const auto& [name, root] : parent) {
    static_cast<void>(name);
    contexts.try_emplace(root, "compact_" + root);
  }
  const auto context_for = [&](std::string_view state) -> const std::string& {
    return contexts.at(parent.at(std::string(state)));
  };

  std::map<std::pair<std::string, std::string>, const CompactFieldInitialization*> fields;
  for (const CompactProcedureDeclaration& procedure : procedures) {
    for (const std::string& state : procedure.active_states) {
      require_state(state, procedure.line, procedure.column);
    }
    for (const CompactFieldInitialization& field : procedure.fields) {
      require_state(field.state, field.line, field.column);
      const auto key = std::pair{parent.at(field.state), field.field};
      const auto [found, inserted] = fields.emplace(key, &field);
      if (!inserted &&
          (found->second->type != field.type || found->second->value != field.value)) {
        throw Error("compact procedures disagree on default field '" + field.field +
                        "' for state axis @" + context_for(field.state),
                    field.line, field.column);
      }
    }
  }

  // Each union retains the lexicographically first state as its root.
  for (const auto& [name, root] : parent) {
    const auto [line, column] = locations.at(name);
    State state;
    state.name = name;
    state.context = context_for(name);
    state.initial = root == name;
    state.line = line;
    state.column = column;
    for (const auto& [key, field] : fields) {
      if (key.first != root) continue;
      state.fields.push_back(Field{key.second, field->type, field->value, Field::Merge::Reject,
                                   field->line, field->column});
    }
    program.states.push_back(std::move(state));
  }

  const std::function<void(const ExprPtr&)> rewrite_names = [&](const ExprPtr& expression) {
    if (!expression) return;
    if (expression->kind == Expr::Kind::RelationMatch && expression->text == "~" &&
        expression->left && expression->left->kind == Expr::Kind::Name &&
        parent.contains(expression->left->text) && expression->right &&
        expression->right->kind == Expr::Kind::Name) {
      if (const auto relation = program.relations.find(expression->right->text);
          relation != program.relations.end() && relation->second.type->direct_relation_row &&
          relation->second.type->elements.front().kind == DataType::Kind::Named &&
          relation->second.type->elements.front().elements.empty() &&
          program.types.at(relation->second.type->elements.front().name).kind ==
              TypeDefinition::Kind::Name) {
        expression->left =
            make_literal(Value(ValueName{relation->second.type->elements.front().name,
                                         expression->left->text}),
                         expression->line, expression->column);
      }
    }
    if (expression->kind == Expr::Kind::Name) {
      const std::size_t dot = expression->text.find('.');
      if (dot != std::string::npos) {
        const std::string state = expression->text.substr(0, dot);
        if (parent.contains(state)) {
          expression->text = contexts.size() == 1U
                                 ? expression->text.substr(dot + 1U)
                                 : context_for(state) + expression->text.substr(dot);
        }
      }
    }
    rewrite_names(expression->left);
    rewrite_names(expression->right);
    rewrite_names(expression->third);
    for (const ExprPtr& child : expression->children) rewrite_names(child);
    for (const MatchArm& arm : expression->arms) rewrite_names(arm.body);
    for (const ComprehensionClause& clause : expression->clauses) {
      rewrite_names(clause.expression);
    }
  };
  for (const CompactTransitionDeclaration& transition : transitions) {
    rewrite_names(transition.condition);
    for (const CompactTransitionDeclaration::Update& update : transition.updates) {
      rewrite_names(update.value);
    }
  }

  std::set<std::string, std::less<>> explicit_families;
  for (const CompactTransitionDeclaration& transition : transitions) {
    if (!transition.family.empty()) explicit_families.insert(transition.family);
  }
  std::vector<std::pair<std::string, std::vector<const CompactTransitionDeclaration*>>>
      transition_families;
  std::map<std::string, std::size_t, std::less<>> family_indexes;
  std::map<std::string, std::size_t, std::less<>> generated_ordinals;
  for (const CompactTransitionDeclaration& transition : transitions) {
    std::string family_name = transition.family;
    if (family_name.empty()) {
      const std::string base =
          transition.from_states.front() + "_to_" + transition.to_states.front();
      family_name = base;
      std::size_t& ordinal = generated_ordinals[base];
      while (explicit_families.contains(family_name) || family_indexes.contains(family_name)) {
        family_name = base + "_" + std::to_string(++ordinal + 1U);
      }
    }
    const auto [found, inserted] =
        family_indexes.try_emplace(family_name, transition_families.size());
    if (inserted) transition_families.push_back({family_name, {}});
    transition_families[found->second].second.push_back(&transition);
  }
  for (const CompactProcedureDeclaration& procedure : procedures) {
    if (!procedure.injection.empty() && !family_indexes.contains(procedure.injection)) {
      throw Error("compact procedure inject references undefined transition '" +
                      procedure.injection + "'",
                  procedure.line, procedure.column);
    }
  }

  for (const auto& [family_name, routes] : transition_families) {
    Transition family;
    family.name = family_name;
    family.event = family_name;
    family.line = routes.front()->line;
    family.column = routes.front()->column;
    std::map<std::string, std::size_t, std::less<>> route_names;
    for (const auto* item : routes) {
      const auto& compact = *item;
      std::string route_name = compact.from_states.front() + "_to_" + compact.to_states.front();
      const std::size_t ordinal = ++route_names[route_name];
      if (ordinal != 1U) route_name += "_" + std::to_string(ordinal);
      auto& route = family.routes.emplace_back();
      route.name = std::move(route_name);
      for (const std::string& state : compact.from_states) {
        route.from.push_back(
            StateBinding{state, context_for(state), compact.line, compact.column});
      }
      for (const std::string& state : compact.to_states) {
        TransitionTarget target{
            StateBinding{state, context_for(state), compact.line, compact.column}, {}};
        for (const CompactTransitionDeclaration::Update& update : compact.updates) {
          if (update.state != state) continue;
          target.assignments.push_back(
              Assignment{update.field, update.value, update.line, update.column});
        }
        route.to.push_back(std::move(target));
      }
      route.condition = compact.condition;
    }
    program.transitions.push_back(std::move(family));
  }

  for (const CompactProcedureDeclaration& compact : procedures) {
    ProcedureDeclaration procedure;
    procedure.name = compact.name;
    procedure.initial_context = "compact";
    procedure.line = compact.line;
    procedure.column = compact.column;
    std::set<std::string, std::less<>> selected_contexts;
    for (const std::string& state : compact.active_states) {
      const std::string& context = context_for(state);
      if (!selected_contexts.insert(context).second) continue;
      procedure.initial_states.push_back(
          StateBinding{state, context, compact.line, compact.column});
    }
    if (!program.procedures.emplace(procedure.name, std::move(procedure)).second) {
      throw Error("duplicate procedure declaration '" + compact.name + "'", compact.line,
                  compact.column);
    }
  }

  for (const CompactTraceDeclaration& compact : traces) {
    std::string procedure_name = compact.procedure;
    if (procedure_name == "procedure") {
      if (procedures.size() != 1U) {
        throw Error("trace @procedure requires exactly one compact procedure", compact.line,
                    compact.column);
      }
      procedure_name = procedures.front().name;
    }
    const auto procedure = std::find_if(
        procedures.begin(), procedures.end(),
        [&](const CompactProcedureDeclaration& item) { return item.name == procedure_name; });
    if (procedure == procedures.end()) {
      throw Error("compact trace references unknown compact procedure '" + procedure_name + "'",
                  compact.line, compact.column);
    }
    TraceDeclaration trace;
    trace.name = procedure_name;
    trace.root_context = "compact";
    trace.line = compact.line;
    trace.column = compact.column;
    trace.capture_mode = TraceCaptureMode::Closed;
    trace.captured_procedures.insert(procedure_name);
    if (!procedure->injection.empty()) {
      trace.replay.push_back({{procedure_name, {procedure->injection, {}}, {}}});
    }
    program.traces.push_back(std::move(trace));
  }
}

}  // namespace dtessl::internal
