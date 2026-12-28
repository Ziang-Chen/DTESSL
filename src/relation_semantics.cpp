#include "evaluation.hpp"
#include "type_model.hpp"
#include "value_order.hpp"

#include <functional>
#include <mutex>
#include <span>

// Lazy relation/comprehension semantics. Membership stays predicate-based;
// enumeration is invoked only by a collection consumer or relation algebra.

namespace dtessl::internal {

struct RelationPlanMemo {
  struct KeyLess {
    bool operator()(const std::vector<std::optional<Value>>& left,
                    const std::vector<std::optional<Value>>& right) const {
      if (left.size() != right.size()) return left.size() < right.size();
      for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].has_value() != right[index].has_value()) {
          return !left[index].has_value();
        }
        if (!left[index].has_value()) continue;
        const int order = canonical_compare(*left[index], *right[index]);
        if (order != 0) return order < 0;
      }
      return false;
    }
  };

  static constexpr std::size_t max_entries = 256U;
  mutable std::mutex mutex;
  std::map<std::vector<std::optional<Value>>, Value, KeyLess> entries;
};

void RelationDeclaration::enable_memoization() {
  memo = std::make_shared<RelationPlanMemo>();
}

class RelationContextScope {
 public:
  RelationContextScope(Environment& environment,
                       const RelationDeclaration& declaration)
      : environment_(environment), previous_(environment.lexical_context) {
    if (!declaration.context.empty()) {
      environment_.lexical_context = declaration.context;
    }
  }
  ~RelationContextScope() { environment_.lexical_context = std::move(previous_); }

 private:
  Environment& environment_;
  std::string previous_;
};

bool relation_membership(const RelationDeclaration& declaration,
                         const Value& subject, Environment& environment) {
  RelationContextScope context_scope(environment, declaration);
  if (declaration.derived_expression) {
    const Value relation = materialize_relation(declaration, environment);
    const ValueTuple target = declaration.type->direct_relation_row
                                  ? ValueTuple{{subject}}
                                  : subject.as_tuple();
    return relation_contains_row(relation.as_relation(), target);
  }
  std::span<const Value> arguments;
  if (declaration.parameters.size() == 1U && declaration.type->direct_relation_row) {
    arguments = {&subject, 1};
  } else {
    if (subject.kind() != Value::Kind::Tuple ||
        subject.as_tuple().fields.size() != declaration.parameters.size()) {
      throw Error("relation '" + declaration.name + "' subject has wrong arity");
    }
    arguments = subject.as_tuple().fields;
  }
  std::vector<std::optional<LocalBinding>> bindings(arguments.size());
  for (std::size_t index = 0; index < arguments.size(); ++index) {
    bindings[index].emplace(environment, declaration.parameters[index].name, arguments[index]);
  }
  for (const ComprehensionClause& clause : declaration.clauses) {
    if (clause.kind == ComprehensionClause::Kind::Predicate) {
      if (!evaluate(clause.expression, environment).as_bool()) {
        return false;
      }
      continue;
    }
    const Value& argument = environment.locals.at(clause.binding);
    bool present = false;
    std::size_t work = 0;
    visit_collection_expression(
        clause.expression, environment,
        [&](const Value& candidate) {
          present = equal_values(candidate, argument);
          return present;
        }, work);
    if (!present) {
      return false;
    }
  }
  return true;
}

bool visit_comprehension(const ExprPtr& expression, Environment environment,
                         const CollectionVisitor& visitor, std::size_t& work) {
  if (expression->text == "set_union") {
    // Braces denote an unordered anonymous relation.  A source permutation
    // must therefore not alter enumeration, budgets, or the first witness
    // observed by a consumer.  Each branch remains lazy until the union is
    // demanded; the union boundary is the canonical finite merge barrier.
    ValueSet merged;
    for (const ExprPtr& branch : expression->children) {
      std::size_t branch_work = 0;
      visit_collection_expression(
          branch, environment,
          [&](const Value& item) {
            merged.values.push_back(item);
            if (merged.values.size() > relation_work_limit) {
              throw Error("lazy set union exceeds work budget");
            }
            return false;
          }, branch_work);
    }
    const Value canonical(std::move(merged));
    for (const Value& item : canonical.as_set().values) {
      if (++work > relation_work_limit) throw Error("lazy set union exceeds work budget");
      if (visitor(item)) return true;
    }
    return false;
  }
  std::function<bool(std::size_t)> advance = [&](std::size_t index) {
    if (index == expression->clauses.size()) {
      if (++work > relation_work_limit) throw Error("lazy comprehension exceeds work budget");
      return visitor(evaluate(expression->left, environment));
    }
    const ComprehensionClause& clause = expression->clauses[index];
    if (clause.kind == ComprehensionClause::Kind::Predicate) {
      return evaluate(clause.expression, environment).as_bool()
                 ? advance(index + 1U)
                 : false;
    }
    std::size_t nested_work = 0;
    return visit_collection_expression(
        clause.expression, environment, [&](const Value& item) {
          LocalBinding binding(environment, clause.binding, item);
          return advance(index + 1U);
        }, nested_work);
  };
  return advance(0);
}

Value materialize_relation(const RelationDeclaration& declaration,
                           Environment& environment) {
  RelationContextScope context_scope(environment, declaration);
  std::vector<std::optional<Value>> cache_key;
  const bool use_cache = declaration.memo != nullptr;
  if (use_cache) {
    Environment state_only{environment.state, nullptr, {}, environment.round,
                           nullptr, environment.lexical_context};
    cache_key.reserve(declaration.state_dependencies.size());
    for (const std::string& dep : declaration.state_dependencies) {
      try {
        cache_key.emplace_back(resolve_name(dep, state_only));
      } catch (const Error&) {
        cache_key.emplace_back(std::nullopt);
      }
    }
    std::lock_guard<std::mutex> lock(declaration.memo->mutex);
    const auto found = declaration.memo->entries.find(cache_key);
    if (found != declaration.memo->entries.end()) {
      return found->second;
    }
  }
  const auto remember = [&](Value computed) -> Value {
    if (use_cache) {
      std::lock_guard<std::mutex> lock(declaration.memo->mutex);
      if (declaration.memo->entries.size() >= RelationPlanMemo::max_entries) {
        declaration.memo->entries.clear();
      }
      declaration.memo->entries.emplace(std::move(cache_key), computed);
    }
    return computed;
  };
  if (declaration.derived_expression) {
    return remember(evaluate(declaration.derived_expression, environment));
  }
  if (!declaration.enumerable) {
    throw Error("relation '" + declaration.name +
                "' is decidable but not enumerable; add finite generators");
  }
  auto plan = make_expr(Expr::Kind::Comprehension);
  plan->text = "relation";
  plan->resolved_type = declaration.type;
  plan->clauses = declaration.clauses;
  auto tuple = make_expr(Expr::Kind::Construct);
  tuple->text = "tuple";
  for (const Parameter& parameter : declaration.parameters) {
    tuple->children.push_back(make_name(parameter.name));
  }
  tuple->resolved_type = DataType(DataType::Kind::Tuple, declaration.type->elements);
  plan->left = declaration.parameters.size() == 1U ? tuple->children.front() : tuple;

  std::set<std::string, std::less<>> generated;
  for (const ComprehensionClause& clause : plan->clauses) {
    if (clause.kind == ComprehensionClause::Kind::Generator) generated.insert(clause.binding);
  }
  std::vector<ComprehensionClause> completed;
  for (const Parameter& parameter : declaration.parameters) {
    if (generated.contains(parameter.name)) continue;
    const auto values = generate_static_constraint_domain(*parameter.type, *active_types);
    if (!values) throw Error("relation parameter has no finite generator");
    auto literal = make_literal(Value(ValueSet{*values}));
    completed.push_back(ComprehensionClause{
        ComprehensionClause::Kind::Generator, parameter.name,
        std::move(literal), 0, 0});
  }
  // Relation clauses are declarative conjunctions.  Their source order must
  // not decide whether a parameter has been bound when a predicate runs.
  for (const ComprehensionClause& clause : plan->clauses) {
    if (clause.kind == ComprehensionClause::Kind::Generator) {
      completed.push_back(clause);
    }
  }
  for (const ComprehensionClause& clause : plan->clauses) {
    if (clause.kind == ComprehensionClause::Kind::Predicate) {
      completed.push_back(clause);
    }
  }
  plan->clauses = std::move(completed);

  ValueRelation output{declaration.parameters.size(), {}};
  std::size_t work = 0;
  visit_comprehension(
      plan, environment,
      [&](const Value& item) {
        output.rows.push_back(declaration.parameters.size() == 1U
                                  ? ValueTuple{{item}}
                                  : item.as_tuple());
        if (output.rows.size() > relation_row_limit) {
          throw Error("declared relation exceeds row budget");
        }
        return false;
      }, work);
  return remember(Value(std::move(output)));
}

bool visit_collection_expression(const ExprPtr& expression,
                                 Environment& environment,
                                 const CollectionVisitor& visitor,
                                 std::size_t& work) {
  if (expression->kind == Expr::Kind::Comprehension) {
    return visit_comprehension(expression, environment, visitor, work);
  }
  if (expression->kind == Expr::Kind::Name && active_relations != nullptr) {
    if (const auto found = active_relations->find(expression->text);
        found != active_relations->end()) {
      const Value relation = materialize_relation(found->second, environment);
      for (const ValueTuple& row : relation.as_relation().rows) {
        if (++work > relation_work_limit) throw Error("relation enumeration exceeds work budget");
        const Value item = found->second.type->direct_relation_row
                               ? row.fields.front()
                               : Value(row);
        if (visitor(item)) return true;
      }
      return false;
    }
  }
  const Value collection = evaluate(expression, environment);
  if (collection.kind() == Value::Kind::StringSet) {
    for (const std::string& item : collection.as_string_set().values) {
      if (++work > relation_work_limit) throw Error("collection exceeds work budget");
      if (visitor(Value(item))) return true;
    }
  } else if (collection.kind() == Value::Kind::Set) {
    for (const Value& item : collection.as_set().values) {
      if (++work > relation_work_limit) throw Error("collection exceeds work budget");
      if (visitor(item)) return true;
    }
  } else if (collection.kind() == Value::Kind::Relation) {
    for (const ValueTuple& row : collection.as_relation().rows) {
      if (++work > relation_work_limit) throw Error("relation exceeds work budget");
      const Value item = collection.as_relation().arity == 1U
                             ? row.fields.front()
                             : Value(row);
      if (visitor(item)) return true;
    }
  } else {
    throw Error("expression is not a finite collection");
  }
  return false;
}

}  // namespace dtessl::internal
