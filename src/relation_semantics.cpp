#include "internal_ast.hpp"

// Lazy relation/comprehension semantics. Membership stays predicate-based;
// enumeration is invoked only by a collection consumer or relation algebra.

namespace dtessl::internal {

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

// Normalizes exact integers to Rationals so mixed int/rational equijoins share
// one index key while preserving exact `equal_values` semantics.
Value relation_equality_key(const Value& value) {
  if (value.kind() == Value::Kind::Int) {
    return Value(Rational(value.as_exact_int(), ExactInt(1)));
  }
  return value;
}

bool relation_row_less(const ValueTuple& left, const ValueTuple& right) {
  for (std::size_t index = 0; index < left.fields.size(); ++index) {
    const int order = canonical_compare(left.fields[index], right.fields[index]);
    if (order != 0) return order < 0;
  }
  return false;
}

bool relation_contains_row(const ValueRelation& relation,
                           const ValueTuple& row) {
  return std::binary_search(relation.rows.begin(), relation.rows.end(), row,
                            relation_row_less);
}

std::vector<Value> unary_collection_values(const Value& collection) {
  if (collection.kind() == Value::Kind::StringSet) {
    std::vector<Value> result;
    result.reserve(collection.as_string_set().values.size());
    for (const std::string& item : collection.as_string_set().values) {
      result.emplace_back(item);
    }
    return result;
  }
  if (collection.kind() == Value::Kind::Set) {
    return collection.as_set().values;
  }
  if (collection.kind() == Value::Kind::Relation &&
      collection.as_relation().arity == 1U) {
    std::vector<Value> result;
    result.reserve(collection.as_relation().rows.size());
    for (const ValueTuple& row : collection.as_relation().rows) {
      result.push_back(row.fields.front());
    }
    return result;
  }
  throw Error("expected a finite set or unary relation domain");
}

bool relation_subset_of(const ValueRelation& left,
                        const ValueRelation& right) {
  return std::includes(right.rows.begin(), right.rows.end(),
                       left.rows.begin(), left.rows.end(), relation_row_less);
}

bool relation_disjoint_from(const ValueRelation& left,
                            const ValueRelation& right) {
  std::size_t lhs = 0;
  std::size_t rhs = 0;
  while (lhs < left.rows.size() && rhs < right.rows.size()) {
    if (!relation_row_less(left.rows[lhs], right.rows[rhs]) &&
        !relation_row_less(right.rows[rhs], left.rows[lhs])) {
      return false;
    }
    if (relation_row_less(left.rows[lhs], right.rows[rhs])) ++lhs;
    else ++rhs;
  }
  return true;
}

bool relation_is_functional(const ValueRelation& relation,
                            bool inverse) {
  std::size_t work = 0;
  if (!inverse) {
    // Rows in ValueRelation are canonically sorted and deduplicated by
    // (field[0], field[1]). Distinct field[1] values for the same field[0]
    // therefore appear on adjacent rows.
    for (std::size_t index = 1U; index < relation.rows.size(); ++index) {
      if (++work > relation_work_limit) {
        throw Error("relation property exceeds work budget");
      }
      if (equal_values(relation.rows[index - 1U].fields[0],
                       relation.rows[index].fields[0]) &&
          !equal_values(relation.rows[index - 1U].fields[1],
                        relation.rows[index].fields[1])) {
        return false;
      }
    }
    return true;
  }
  std::map<Value, Value, RelationValueKeyLess> seen;
  for (const ValueTuple& row : relation.rows) {
    if (++work > relation_work_limit) {
      throw Error("relation property exceeds work budget");
    }
    const Value key = relation_equality_key(row.fields[1]);
    const auto [it, inserted] = seen.emplace(key, row.fields[0]);
    if (!inserted && !equal_values(it->second, row.fields[0])) {
      return false;
    }
  }
  return true;
}

bool relation_is_symmetric(const ValueRelation& relation) {
  for (const ValueTuple& row : relation.rows) {
    if (!relation_contains_row(
            relation, ValueTuple{{row.fields[1], row.fields[0]}})) {
      return false;
    }
  }
  return true;
}

bool relation_is_antisymmetric(const ValueRelation& relation) {
  for (const ValueTuple& row : relation.rows) {
    if (equal_values(row.fields[0], row.fields[1])) continue;
    if (relation_contains_row(
            relation, ValueTuple{{row.fields[1], row.fields[0]}})) {
      return false;
    }
  }
  return true;
}

bool relation_is_transitive(const ValueRelation& relation) {
  std::size_t work = 0;
  std::map<Value, std::vector<Value>, RelationValueKeyLess> outgoing;
  for (const ValueTuple& row : relation.rows) {
    if (++work > relation_work_limit) {
      throw Error("relation transitivity exceeds work budget");
    }
    outgoing[row.fields[0]].push_back(row.fields[1]);
  }
  for (const ValueTuple& left : relation.rows) {
    if (++work > relation_work_limit) {
      throw Error("relation transitivity exceeds work budget");
    }
    const auto targets = outgoing.find(left.fields[1]);
    if (targets == outgoing.end()) continue;
    for (const Value& next : targets->second) {
      if (++work > relation_work_limit) {
        throw Error("relation transitivity exceeds work budget");
      }
      if (!relation_contains_row(relation, ValueTuple{{left.fields[0], next}})) {
        return false;
      }
    }
  }
  return true;
}

ValueRelation relation_transitive_closure(ValueRelation base) {
  std::size_t work = 0;
  std::map<Value, std::vector<Value>, RelationValueKeyLess> adjacency;
  for (const ValueTuple& row : base.rows) {
    if (++work > relation_work_limit) {
      throw Error("relation closure exceeds work budget");
    }
    adjacency[row.fields[0]].push_back(row.fields[1]);
  }
  ValueRelation output{2U, {}};
  std::vector<Value> frontier;
  for (const auto& [source, direct_neighbors] : adjacency) {
    std::set<Value, RelationValueKeyLess> reached;
    frontier.clear();
    for (const Value& neighbor : direct_neighbors) {
      if (++work > relation_work_limit) {
        throw Error("relation closure exceeds work budget");
      }
      if (reached.insert(neighbor).second) {
        if (output.rows.size() + reached.size() > relation_row_limit) {
          throw Error("relation closure exceeds row budget");
        }
        frontier.push_back(neighbor);
      }
    }
    for (std::size_t cursor = 0; cursor < frontier.size(); ++cursor) {
      const auto next_it = adjacency.find(frontier[cursor]);
      if (next_it == adjacency.end()) continue;
      for (const Value& candidate : next_it->second) {
        if (++work > relation_work_limit) {
          throw Error("relation closure exceeds work budget");
        }
        if (reached.insert(candidate).second) {
          if (output.rows.size() + reached.size() > relation_row_limit) {
            throw Error("relation closure exceeds row budget");
          }
          frontier.push_back(candidate);
        }
      }
    }
    for (const Value& target : reached) {
      output.rows.push_back(ValueTuple{{source, target}});
    }
  }
  return Value(std::move(output)).as_relation();
}

bool relation_is_reflexive(const ValueRelation& relation,
                           const std::vector<Value>& domain) {
  return std::all_of(domain.begin(), domain.end(), [&](const Value& item) {
    return relation_contains_row(relation, ValueTuple{{item, item}});
  });
}

bool relation_is_irreflexive(const ValueRelation& relation) {
  return std::none_of(relation.rows.begin(), relation.rows.end(),
                      [](const ValueTuple& row) {
                        return equal_values(row.fields[0], row.fields[1]);
                      });
}

bool relation_is_acyclic(const ValueRelation& relation) {
  std::size_t work = 0;
  std::map<Value, std::vector<Value>, RelationValueKeyLess> adjacency;
  for (const ValueTuple& row : relation.rows) {
    if (++work > relation_work_limit) {
      throw Error("relation acyclicity exceeds work budget");
    }
    if (equal_values(row.fields[0], row.fields[1])) return false;
    adjacency[row.fields[0]].push_back(row.fields[1]);
  }
  // 0 = unvisited, 1 = active on DFS stack, 2 = verified cycle-free.
  std::map<Value, std::uint8_t, RelationValueKeyLess> color;
  std::vector<std::pair<Value, std::size_t>> stack;
  for (const auto& [start, neighbors] : adjacency) {
    static_cast<void>(neighbors);
    if (color[start] != 0U) continue;
    color[start] = 1U;
    stack.emplace_back(start, 0U);
    while (!stack.empty()) {
      auto& [node, edge_index] = stack.back();
      const auto out_it = adjacency.find(node);
      if (out_it == adjacency.end() || edge_index == out_it->second.size()) {
        color[node] = 2U;
        stack.pop_back();
        continue;
      }
      if (++work > relation_work_limit) {
        throw Error("relation acyclicity exceeds work budget");
      }
      const Value& next = out_it->second[edge_index++];
      const std::uint8_t next_color = color[next];
      if (next_color == 1U) return false;
      if (next_color == 0U && adjacency.contains(next)) {
        color[next] = 1U;
        stack.emplace_back(next, 0U);
      } else if (next_color == 0U) {
        color[next] = 2U;
      }
    }
  }
  return true;
}

bool relation_covers_carrier(const ValueRelation& relation,
                             const std::vector<Value>& carrier,
                             std::size_t column) {
  std::size_t work = 0;
  std::set<Value, RelationValueKeyLess> present;
  for (const ValueTuple& row : relation.rows) {
    if (++work > relation_work_limit) {
      throw Error("relation coverage exceeds work budget");
    }
    present.insert(relation_equality_key(row.fields[column]));
  }
  for (const Value& item : carrier) {
    if (++work > relation_work_limit) {
      throw Error("relation coverage exceeds work budget");
    }
    if (!present.contains(relation_equality_key(item))) return false;
  }
  return true;
}

bool relation_is_between_carriers(const ValueRelation& relation,
                                  const std::vector<Value>& domain,
                                  const std::vector<Value>& codomain) {
  std::size_t work = 0;
  std::set<Value, RelationValueKeyLess> domain_set;
  std::set<Value, RelationValueKeyLess> codomain_set;
  for (const Value& item : domain) {
    if (++work > relation_work_limit) {
      throw Error("relation carrier check exceeds work budget");
    }
    domain_set.insert(relation_equality_key(item));
  }
  for (const Value& item : codomain) {
    if (++work > relation_work_limit) {
      throw Error("relation carrier check exceeds work budget");
    }
    codomain_set.insert(relation_equality_key(item));
  }
  for (const ValueTuple& row : relation.rows) {
    if (++work > relation_work_limit) {
      throw Error("relation carrier check exceeds work budget");
    }
    if (!domain_set.contains(relation_equality_key(row.fields[0])) ||
        !codomain_set.contains(relation_equality_key(row.fields[1]))) {
      return false;
    }
  }
  return true;
}

bool relation_is_total_order(const ValueRelation& relation,
                             const std::vector<Value>& carrier) {
  if (!relation_is_between_carriers(relation, carrier, carrier) ||
      !relation_is_reflexive(relation, carrier) ||
      !relation_is_antisymmetric(relation) ||
      !relation_is_transitive(relation)) {
    return false;
  }
  std::size_t work = 0;
  for (const Value& left : carrier) {
    for (const Value& right : carrier) {
      if (++work > relation_work_limit) {
        throw Error("total-order property exceeds work budget");
      }
      if (!relation_contains_row(relation, ValueTuple{{left, right}}) &&
          !relation_contains_row(relation, ValueTuple{{right, left}})) {
        return false;
      }
    }
  }
  return true;
}

bool visit_collection_expression(const ExprPtr& expression,
                                 Environment& environment,
                                 const CollectionVisitor& visitor,
                                 std::size_t& work);
Value materialize_relation(const RelationDeclaration& declaration,
                           Environment& environment);

bool relation_membership(const RelationDeclaration& declaration,
                         const Value& subject, Environment& environment) {
  RelationContextScope context_scope(environment, declaration);
  if (declaration.derived_expression) {
    const Value relation = materialize_relation(declaration, environment);
    const ValueTuple target = declaration.type.direct_relation_row
                                  ? ValueTuple{{subject}}
                                  : subject.as_tuple();
    return std::binary_search(
        relation.as_relation().rows.begin(), relation.as_relation().rows.end(),
        target, [](const ValueTuple& left, const ValueTuple& right) {
          for (std::size_t index = 0; index < left.fields.size(); ++index) {
            const int order = canonical_compare(left.fields[index],
                                                right.fields[index]);
            if (order != 0) return order < 0;
          }
          return false;
        });
  }
  std::vector<Value> arguments;
  if (declaration.parameters.size() == 1U && declaration.type.direct_relation_row) {
    arguments.push_back(subject);
  } else {
    if (subject.kind() != Value::Kind::Tuple ||
        subject.as_tuple().fields.size() != declaration.parameters.size()) {
      throw Error("relation '" + declaration.name + "' subject has wrong arity");
    }
    arguments = subject.as_tuple().fields;
  }
  std::map<std::string, std::optional<Value>, std::less<>> saved;
  for (std::size_t index = 0; index < declaration.parameters.size(); ++index) {
    const std::string& name = declaration.parameters[index].name;
    const auto previous = environment.locals.find(name);
    saved.emplace(name, previous == environment.locals.end()
                            ? std::nullopt
                            : std::optional<Value>(previous->second));
    environment.locals.insert_or_assign(name, arguments[index]);
  }
  const auto restore = [&]() {
    for (const auto& [name, value] : saved) {
      if (value) environment.locals.insert_or_assign(name, *value);
      else environment.locals.erase(name);
    }
  };
  try {
    for (const ComprehensionClause& clause : declaration.clauses) {
      if (clause.kind == ComprehensionClause::Kind::Predicate) {
        if (!evaluate(clause.expression, environment).as_bool()) {
          restore();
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
        restore();
        return false;
      }
    }
  } catch (...) {
    restore();
    throw;
  }
  restore();
  return true;
}

bool visit_comprehension(const ExprPtr& expression, Environment& environment,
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
  std::map<std::string, std::optional<Value>, std::less<>> saved;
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
    if (!saved.contains(clause.binding)) {
      const auto previous = environment.locals.find(clause.binding);
      saved.emplace(clause.binding, previous == environment.locals.end()
                                        ? std::nullopt
                                        : std::optional<Value>(previous->second));
    }
    bool stopped = false;
    std::size_t nested_work = 0;
    visit_collection_expression(
        clause.expression, environment,
        [&](const Value& item) {
          environment.locals.insert_or_assign(clause.binding, item);
          stopped = advance(index + 1U);
          return stopped;
        }, nested_work);
    return stopped;
  };
  try {
    const bool stopped = advance(0);
    for (const auto& [name, value] : saved) {
      if (value) environment.locals.insert_or_assign(name, *value);
      else environment.locals.erase(name);
    }
    return stopped;
  } catch (...) {
    for (const auto& [name, value] : saved) {
      if (value) environment.locals.insert_or_assign(name, *value);
      else environment.locals.erase(name);
    }
    throw;
  }
}

Value materialize_relation(const RelationDeclaration& declaration,
                           Environment& environment) {
  RelationContextScope context_scope(environment, declaration);
  std::vector<std::optional<Value>> cache_key;
  const bool use_cache = declaration.cacheable && declaration.memo != nullptr;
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
  auto plan = std::make_shared<Expr>();
  plan->kind = Expr::Kind::Comprehension;
  plan->text = "relation";
  plan->resolved_type = declaration.type;
  plan->clauses = declaration.clauses;
  auto tuple = std::make_shared<Expr>();
  tuple->kind = Expr::Kind::Construct;
  tuple->text = "tuple";
  for (const Parameter& parameter : declaration.parameters) {
    tuple->children.push_back(make_name(parameter.name));
  }
  tuple->resolved_type = DataType(DataType::Kind::Tuple, declaration.type.elements);
  plan->left = declaration.parameters.size() == 1U ? tuple->children.front() : tuple;

  std::set<std::string, std::less<>> generated;
  for (const ComprehensionClause& clause : plan->clauses) {
    if (clause.kind == ComprehensionClause::Kind::Generator) generated.insert(clause.binding);
  }
  std::vector<ComprehensionClause> completed;
  for (const Parameter& parameter : declaration.parameters) {
    if (generated.contains(parameter.name)) continue;
    const auto values = generate_static_constraint_domain(parameter.type, *active_types);
    if (!values) throw Error("relation parameter has no finite generator");
    auto literal = std::make_shared<Expr>();
    literal->kind = Expr::Kind::Literal;
    literal->literal = Value(ValueSet{*values});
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
        const Value item = found->second.type.direct_relation_row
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
