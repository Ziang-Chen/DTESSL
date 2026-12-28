#include "verification.hpp"

namespace dtessl::internal {

void collect_reads(const ExprPtr& expr, const TypeEnvironment& state,
                   std::set<std::string, std::less<>> shadowed,
                   std::set<std::string, std::less<>>& reads) {
  if (!expr) return;
  if (expr->kind == Expr::Kind::Name) {
    if (active_relations != nullptr) {
      if (const auto relation = active_relations->find(expr->text);
          relation != active_relations->end()) {
        auto relation_shadowed = shadowed;
        for (const Parameter& parameter : relation->second.parameters) {
          relation_shadowed.insert(parameter.name);
        }
        const TypeEnvironment scoped = lexical_context_types(
            state, relation->second.context, relation->second.line,
            relation->second.column);
        std::set<std::string, std::less<>> relation_reads;
        if (relation->second.derived_expression) {
          collect_reads(relation->second.derived_expression, scoped,
                        relation_shadowed, relation_reads);
        } else {
          for (const ComprehensionClause& clause : relation->second.clauses) {
            collect_reads(clause.expression, scoped, relation_shadowed,
                          relation_reads);
          }
        }
        for (const std::string& read : relation_reads) {
          const std::string qualified = relation->second.context + "." + read;
          reads.insert(!relation->second.context.empty() && state.contains(qualified)
                           ? qualified
                           : read);
        }
        return;
      }
    }
    std::string path = expr->text.starts_with("before.") ? expr->text.substr(7) : expr->text;
    std::string best;
    for (const auto& [key, type] : state) {
      static_cast<void>(type);
      if ((path == key || (path.starts_with(key) && path.size() > key.size() &&
                           path[key.size()] == '.')) &&
          key.size() > best.size()) {
        best = key;
      }
    }
    if (!best.empty() && !shadowed.contains(best)) reads.insert(std::move(best));
    return;
  }
  if (expr->kind == Expr::Kind::Exists || expr->kind == Expr::Kind::ForAll) {
    collect_reads(expr->left, state, shadowed, reads);
    shadowed.insert(expr->text);
    collect_reads(expr->right, state, std::move(shadowed), reads);
    return;
  }
  if (expr->kind == Expr::Kind::Select) {
    collect_reads(expr->left, state, shadowed, reads);
    shadowed.insert(expr->text);
    collect_reads(expr->right, state, shadowed, reads);
    for (const ExprPtr& score : expr->children) {
      collect_reads(score, state, shadowed, reads);
    }
    return;
  }
  if (expr->kind == Expr::Kind::Match) {
    collect_reads(expr->left, state, shadowed, reads);
    for (const MatchArm& arm : expr->arms) {
      auto arm_shadowed = shadowed;
      if (!arm.binding.empty()) arm_shadowed.insert(arm.binding);
      collect_reads(arm.body, state, std::move(arm_shadowed), reads);
    }
    return;
  }
  if (expr->kind == Expr::Kind::Comprehension) {
    auto comprehension_shadowed = shadowed;
    for (const ComprehensionClause& clause : expr->clauses) {
      collect_reads(clause.expression, state, comprehension_shadowed, reads);
      if (clause.kind == ComprehensionClause::Kind::Generator) {
        comprehension_shadowed.insert(clause.binding);
      }
    }
    collect_reads(expr->left, state, std::move(comprehension_shadowed), reads);
    return;
  }
  collect_reads(expr->left, state, shadowed, reads);
  collect_reads(expr->right, state, shadowed, reads);
  collect_reads(expr->third, state, shadowed, reads);
  for (const ExprPtr& child : expr->children) {
    collect_reads(child, state, shadowed, reads);
  }
}

void collect_action_reads(const std::shared_ptr<ActionExpr>& action,
                          const TypeEnvironment& state,
                          const std::set<std::string, std::less<>>& shadowed,
                          std::set<std::string, std::less<>>& reads) {
  if (!action) return;
  if (action->kind == ActionExpr::Kind::DoCall) {
    for (const ExprPtr& argument : action->arguments) {
      collect_reads(argument, state, shadowed, reads);
    }
    return;
  }
  if (action->kind != ActionExpr::Kind::Call) {
    for (const auto& child : action->children) {
      collect_action_reads(child, state, shadowed, reads);
    }
    return;
  }
  for (const ExprPtr& argument : action->arguments) {
    collect_reads(argument, state, shadowed, reads);
  }
  if (action->context.starts_with("before.")) {
    reads.insert(action->context.substr(action->context.find('.') + 1));
  } else if (!shadowed.contains(action->context) && state.contains(action->context)) {
    reads.insert(action->context);
  }
}

namespace {

// Only scope-independent checks can use this walk. Read collection above
// handles the different binding rules of quantifiers, clauses and match arms.
template <typename Visit>
void walk_expression(const ExprPtr& expr, const Visit& visit) {
  if (!expr) return;
  visit(*expr);
  walk_expression(expr->left, visit);
  walk_expression(expr->right, visit);
  walk_expression(expr->third, visit);
  for (const auto& child : expr->children) walk_expression(child, visit);
  for (const auto& arm : expr->arms) walk_expression(arm.body, visit);
  for (const auto& clause : expr->clauses) walk_expression(clause.expression, visit);
}

bool observes_time(const Expr& expr) {
  return expr.kind == Expr::Kind::Name &&
         (expr.text == "round" || expr.text.starts_with("before."));
}

}  // namespace

void verify_pure_expression(const Program::Impl& program, const ExprPtr& expr,
                            std::set<std::string, std::less<>>* calls) {
  walk_expression(expr, [&](const Expr& node) {
    if (observes_time(node)) {
      throw Error("pure function cannot observe automaton state or logical round",
                  node.line, node.column);
    }
    if (calls && node.kind == Expr::Kind::Construct && program.functions.contains(node.text)) {
      calls->insert(node.text);
    }
    if (node.kind == Expr::Kind::Name && program.relations.contains(node.text)) {
      throw Error("pure function cannot capture named RelationPlan '" + node.text +
                      "'; pass a finite RelationValue parameter",
                  node.line, node.column);
    }
  });
}

void verify_relations_and_functions(Program::Impl& program) {
  static const std::set<std::string, std::less<>> reserved_functions{
      "tuple", "project", "join", "compose", "inverse", "closure",
      "union", "intersection", "difference", "domain", "range", "product",
      "identity", "image", "preimage", "reflexive_closure", "subset",
      "disjoint", "functional", "injective", "reflexive", "irreflexive",
      "symmetric", "antisymmetric", "transitive", "acyclic", "equivalence",
      "partial_order", "left_total", "surjective", "bijective", "total_order",
      "none", "some", "ok", "err"};
  std::map<std::string, std::set<std::string, std::less<>>, std::less<>> call_graph;
  std::map<std::string, std::set<std::string, std::less<>>, std::less<>> relation_graph;
  TypeEnvironment relation_state_types;
  const bool one_initial_state = std::count_if(
      program.states.begin(), program.states.end(),
      [](const State& state) { return state.initial; }) == 1;
  for (const State& state : program.states) {
    for (const Field& field : state.fields) {
      relation_state_types.insert_or_assign(state_key(state.context, field.name), field.type);
      if (one_initial_state) relation_state_types.insert_or_assign(field.name, field.type);
    }
  }
  std::set<std::string, std::less<>> uncacheable_relations;
  for (const auto& [name, relation] : program.relations) {
    auto& dependencies = relation_graph[name];
    const auto record_dependency = [&](const Expr& node) {
      if (observes_time(node)) uncacheable_relations.insert(name);
      if (node.kind == Expr::Kind::Name && program.relations.contains(node.text)) {
        dependencies.insert(node.text);
      }
    };
    if (program.types.contains(name) || reserved_functions.contains(name) ||
        program.functions.contains(name)) {
      throw Error("relation name '" + name + "' conflicts with a type, function, or builtin",
                  relation.line, relation.column);
    }
    const TypeEnvironment scoped_relation_state = lexical_context_types(
        relation_state_types, relation.context, relation.line, relation.column);
    if (relation.derived_expression) {
      walk_expression(relation.derived_expression, record_dependency);
      const DataType actual = infer_type(relation.derived_expression,
                                         scoped_relation_state, {}, {},
                                         program.types);
      if (actual != relation.type) {
        throw Error("derived relation '" + name + "' expression has type '" +
                        type_identity(actual) + "', expected '" +
                        type_identity(relation.type) + "'",
                    relation.line, relation.column);
      }
      continue;
    }
    TypeEnvironment parameters;
    for (const Parameter& parameter : relation.parameters) {
      parameters.emplace(parameter.name, parameter.type);
    }
    for (const ComprehensionClause& clause : relation.clauses) {
      walk_expression(clause.expression, record_dependency);
      if (clause.kind == ComprehensionClause::Kind::Predicate) {
        if (infer_type(clause.expression, scoped_relation_state, {}, parameters,
                       program.types).kind !=
            DataType::Kind::Bool) {
          throw Error("relation rule clause must be bool", clause.line, clause.column);
        }
        continue;
      }
      const DataType domain = infer_type(clause.expression, scoped_relation_state, {},
                                         parameters, program.types);
      DataType item;
      if (domain.kind == DataType::Kind::Set) {
        item = *domain.first;
      } else if (domain.kind == DataType::Kind::Relation) {
        item = domain.direct_relation_row
                   ? domain.elements.front()
                   : DataType(DataType::Kind::Tuple, domain.elements);
      } else {
        throw Error("relation generator needs a finite set or relation",
                    clause.line, clause.column);
      }
      if (item != parameters.at(clause.binding)) {
        throw Error("relation generator item type does not match parameter '" +
                        clause.binding + "'",
                    clause.line, clause.column);
      }
    }
  }
  std::set<std::string, std::less<>> relation_visiting;
  std::set<std::string, std::less<>> relation_visited;
  std::function<void(const std::string&)> visit_relation =
      [&](const std::string& name) {
        if (relation_visiting.contains(name)) {
          throw Error("recursive relation rule cycle contains '" + name +
                      "'; use closure/compose for finite recursion");
        }
        if (relation_visited.contains(name)) return;
        relation_visiting.insert(name);
        for (const std::string& dependency : relation_graph[name]) {
          visit_relation(dependency);
          // Dependencies have their final cache policy when the call returns.
          if (uncacheable_relations.contains(dependency)) uncacheable_relations.insert(name);
        }
        relation_visiting.erase(name);
        relation_visited.insert(name);
      };
  for (const auto& [name, relation] : program.relations) {
    static_cast<void>(relation);
    visit_relation(name);
  }
  for (auto& [name, relation] : program.relations) {
    if (!relation.enumerable || uncacheable_relations.contains(name)) {
      relation.cacheable = false;
      relation.memo.reset();
      continue;
    }
    const TypeEnvironment scoped = lexical_context_types(
        relation_state_types, relation.context, relation.line,
        relation.column);
    std::set<std::string, std::less<>> shadowed;
    for (const Parameter& parameter : relation.parameters) {
      shadowed.insert(parameter.name);
    }
    std::set<std::string, std::less<>> local_reads;
    if (relation.derived_expression) {
      collect_reads(relation.derived_expression, scoped, shadowed,
                    local_reads);
    } else {
      for (const ComprehensionClause& clause : relation.clauses) {
        collect_reads(clause.expression, scoped, shadowed, local_reads);
      }
    }
    relation.state_dependencies.clear();
    for (const std::string& read : local_reads) {
      const std::string qualified = relation.context + "." + read;
      relation.state_dependencies.insert(
          !relation.context.empty() &&
                  relation_state_types.contains(qualified)
              ? qualified
              : read);
    }
    relation.cacheable = true;
    relation.memo = std::make_shared<RelationPlanMemo>();
  }
  for (const auto& [name, function] : program.functions) {
    if (program.types.contains(name) || program.relations.contains(name) ||
        reserved_functions.contains(name)) {
      throw Error("function name '" + name + "' conflicts with a type or builtin",
                  function.line, function.column);
    }
    TypeEnvironment parameters;
    for (const Parameter& parameter : function.parameters) {
      if (!parameters.emplace(parameter.name, parameter.type).second) {
        throw Error("duplicate function parameter '" + parameter.name + "'",
                    parameter.line, parameter.column);
      }
    }
    verify_pure_expression(program, function.body, &call_graph[name]);
    if (infer_type(function.body, {}, {}, parameters, program.types) != function.result) {
      throw Error("function '" + name + "' body has the wrong result type",
                  function.line, function.column);
    }
  }
  std::set<std::string, std::less<>> visiting;
  std::set<std::string, std::less<>> visited;
  std::function<void(const std::string&)> reject_recursive = [&](const std::string& name) {
    if (visiting.contains(name)) throw Error("recursive function cycle contains '" + name + "'");
    if (visited.contains(name)) return;
    visiting.insert(name);
    for (const std::string& called : call_graph[name]) reject_recursive(called);
    visiting.erase(name);
    visited.insert(name);
  };
  for (const auto& [name, function] : program.functions) {
    static_cast<void>(function);
    reject_recursive(name);
  }
}

}  // namespace dtessl::internal
