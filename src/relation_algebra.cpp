#include "evaluation.hpp"
#include "value_order.hpp"

#include <algorithm>

namespace dtessl::internal {

bool relation_contains_row(const ValueRelation& relation,
                           const ValueTuple& row) {
  return std::binary_search(relation.rows.begin(), relation.rows.end(), row,
                            relation_row_less);
}

namespace {

struct RelationValueKeyLess {
  bool operator()(const Value& left, const Value& right) const {
    return canonical_compare(left, right) < 0;
  }
};

// Normalizes exact integers to Rationals so mixed int/rational equijoins share
// one index key while preserving exact `equal_values` semantics.
Value relation_equality_key(const Value& value) {
  if (value.kind() == Value::Kind::Int) {
    return Value(Rational(value.as_exact_int(), ExactInt(1)));
  }
  return value;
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
                            bool inverse = false) {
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

}  // namespace

Value evaluate_relation_property(const ExprPtr& expr, Environment& environment) {
  const ValueRelation relation =
      evaluate(expr->children[0], environment).as_relation();
  if (expr->text == "subset" || expr->text == "disjoint") {
    const ValueRelation other =
        evaluate(expr->children[1], environment).as_relation();
    return Value(expr->text == "subset"
                     ? relation_subset_of(relation, other)
                     : relation_disjoint_from(relation, other));
  }
  if (expr->text == "functional") {
    return Value(relation_is_functional(relation));
  }
  if (expr->text == "injective") {
    return Value(relation_is_functional(relation, true));
  }
  if (expr->text == "irreflexive") {
    return Value(relation_is_irreflexive(relation));
  }
  if (expr->text == "symmetric") {
    return Value(relation_is_symmetric(relation));
  }
  if (expr->text == "antisymmetric") {
    return Value(relation_is_antisymmetric(relation));
  }
  if (expr->text == "transitive") {
    return Value(relation_is_transitive(relation));
  }
  if (expr->text == "acyclic") {
    return Value(relation_is_acyclic(relation));
  }
  if (expr->text == "left_total" || expr->text == "surjective") {
    const std::vector<Value> carrier = unary_collection_values(
        evaluate(expr->children[1], environment));
    return Value(relation_covers_carrier(
        relation, carrier, expr->text == "left_total" ? 0U : 1U));
  }
  if (expr->text == "bijective") {
    const std::vector<Value> domain = unary_collection_values(
        evaluate(expr->children[1], environment));
    const std::vector<Value> codomain = unary_collection_values(
        evaluate(expr->children[2], environment));
    return Value(relation_is_between_carriers(relation, domain, codomain) &&
                 relation_is_functional(relation) &&
                 relation_is_functional(relation, true) &&
                 relation_covers_carrier(relation, domain, 0U) &&
                 relation_covers_carrier(relation, codomain, 1U));
  }
  const std::vector<Value> carrier = unary_collection_values(
      evaluate(expr->children[1], environment));
  const bool on_carrier =
      relation_is_between_carriers(relation, carrier, carrier);
  const bool reflexive =
      on_carrier && relation_is_reflexive(relation, carrier);
  if (expr->text == "reflexive") return Value(reflexive);
  const bool transitive = relation_is_transitive(relation);
  if (expr->text == "equivalence") {
    return Value(reflexive && relation_is_symmetric(relation) && transitive);
  }
  if (expr->text == "partial_order") {
    return Value(reflexive && relation_is_antisymmetric(relation) &&
                 transitive);
  }
  return Value(relation_is_total_order(relation, carrier));
}

Value evaluate_relation_operation(const ExprPtr& expr, Environment& environment) {
  const auto column = [&](std::size_t index) {
    return static_cast<std::size_t>(expr->children[index]->literal->as_int());
  };
  if (expr->text == "domain" || expr->text == "range") {
    const ValueRelation input =
        evaluate(expr->children[0], environment).as_relation();
    const std::size_t column_index = expr->text == "domain" ? 0U : 1U;
    ValueRelation output{1U, {}};
    output.rows.reserve(input.rows.size());
    for (const ValueTuple& row : input.rows) {
      output.rows.push_back(ValueTuple{{row.fields[column_index]}});
    }
    return Value(std::move(output));
  }
  if (expr->text == "identity") {
    const std::vector<Value> carrier = unary_collection_values(
        evaluate(expr->children[0], environment));
    ValueRelation output{2U, {}};
    output.rows.reserve(carrier.size());
    for (const Value& item : carrier) {
      output.rows.push_back(ValueTuple{{item, item}});
    }
    return Value(std::move(output));
  }
  if (expr->text == "image" || expr->text == "preimage") {
    const ValueRelation relation =
        evaluate(expr->children[0], environment).as_relation();
    const std::vector<Value> input = unary_collection_values(
        evaluate(expr->children[1], environment));
    const std::size_t input_column = expr->text == "image" ? 0U : 1U;
    const std::size_t output_column = expr->text == "image" ? 1U : 0U;
    ValueRelation output{1U, {}};
    std::size_t work = 0;
    for (const ValueTuple& row : relation.rows) {
      if (std::any_of(input.begin(), input.end(), [&](const Value& item) {
            if (++work > relation_work_limit) {
              throw Error("relation image exceeds work budget");
            }
            return equal_values(item, row.fields[input_column]);
          })) {
        output.rows.push_back(ValueTuple{{row.fields[output_column]}});
      }
    }
    return Value(std::move(output));
  }
  if (expr->text == "product") {
    const ValueRelation left =
        evaluate(expr->children[0], environment).as_relation();
    const ValueRelation right =
        evaluate(expr->children[1], environment).as_relation();
    ValueRelation output{left.arity + right.arity, {}};
    std::size_t work = 0;
    for (const ValueTuple& lhs : left.rows) {
      for (const ValueTuple& rhs : right.rows) {
        if (++work > relation_work_limit) {
          throw Error("relation product exceeds work budget");
        }
        ValueTuple row{lhs.fields};
        row.fields.insert(row.fields.end(), rhs.fields.begin(),
                          rhs.fields.end());
        output.rows.push_back(std::move(row));
        if (output.rows.size() > relation_row_limit) {
          throw Error("relation product exceeds row budget");
        }
      }
    }
    return Value(std::move(output));
  }
  if (expr->text == "project") {
    const ValueRelation input = evaluate(expr->children[0], environment).as_relation();
    ValueRelation output{expr->children.size() - 1U, {}};
    output.rows.reserve(input.rows.size());
    for (const ValueTuple& row : input.rows) {
      ValueTuple projected;
      for (std::size_t index = 1; index < expr->children.size(); ++index) {
        projected.fields.push_back(row.fields[column(index)]);
      }
      output.rows.push_back(std::move(projected));
    }
    return Value(std::move(output));
  }
  if (expr->text == "inverse") {
    const ValueRelation input = evaluate(expr->children[0], environment).as_relation();
    ValueRelation output{2, {}};
    output.rows.reserve(input.rows.size());
    for (const ValueTuple& row : input.rows) {
      output.rows.push_back(ValueTuple{{row.fields[1], row.fields[0]}});
    }
    return Value(std::move(output));
  }
  if (expr->text == "union" || expr->text == "intersection" ||
      expr->text == "difference") {
    const ValueRelation left = evaluate(expr->children[0], environment).as_relation();
    const ValueRelation right = evaluate(expr->children[1], environment).as_relation();
    ValueRelation output{left.arity, {}};
    if (expr->text == "union") {
      output.rows = left.rows;
      output.rows.insert(output.rows.end(), right.rows.begin(), right.rows.end());
    } else {
      for (const ValueTuple& row : left.rows) {
        const bool present = relation_contains_row(right, row);
        if ((expr->text == "intersection" && present) ||
            (expr->text == "difference" && !present)) {
          output.rows.push_back(row);
        }
      }
    }
    return Value(std::move(output));
  }
  if (expr->text == "join" || expr->text == "compose") {
    const ValueRelation left = evaluate(expr->children[0], environment).as_relation();
    const std::size_t left_column = expr->text == "join" ? column(1) : 1U;
    const std::size_t right_argument = expr->text == "join" ? 2U : 1U;
    const ValueRelation right =
        evaluate(expr->children[right_argument], environment).as_relation();
    const std::size_t right_column = expr->text == "join" ? column(3) : 0U;
    ValueRelation output{expr->text == "join" ? left.arity + right.arity : 2U, {}};
    std::set<ValueTuple, decltype(&relation_row_less)> unique_rows(&relation_row_less);
    std::size_t work = 0;
    std::map<Value, std::vector<const ValueTuple*>, RelationValueKeyLess>
        right_index;
    for (const ValueTuple& rhs : right.rows) {
      if (++work > relation_work_limit) {
        throw Error("relation join exceeds work budget");
      }
      right_index[relation_equality_key(rhs.fields[right_column])]
          .push_back(&rhs);
    }
    for (const ValueTuple& lhs : left.rows) {
      if (++work > relation_work_limit) {
        throw Error("relation join exceeds work budget");
      }
      const auto matches = right_index.find(
          relation_equality_key(lhs.fields[left_column]));
      if (matches == right_index.end()) continue;
      for (const ValueTuple* rhs : matches->second) {
        if (++work > relation_work_limit) {
          throw Error("relation join exceeds work budget");
        }
        ValueTuple row;
        if (expr->text == "join") {
          row.fields = lhs.fields;
          row.fields.insert(row.fields.end(), rhs->fields.begin(),
                            rhs->fields.end());
        } else {
          row.fields = {lhs.fields[0], rhs->fields[1]};
        }
        unique_rows.insert(std::move(row));
        if (unique_rows.size() > relation_row_limit) {
          throw Error("relation join/compose exceeds row budget");
        }
      }
    }
    output.rows.assign(unique_rows.begin(), unique_rows.end());
    return Value(std::move(output));
  }
  ValueRelation current = relation_transitive_closure(
      evaluate(expr->children[0], environment).as_relation());
  if (expr->text == "reflexive_closure") {
    std::vector<Value> carrier;
    for (const ValueTuple& row : current.rows) {
      carrier.push_back(row.fields[0]);
      carrier.push_back(row.fields[1]);
    }
    for (const Value& item : carrier) {
      current.rows.push_back(ValueTuple{{item, item}});
    }
  }
  return Value(std::move(current));
}

}  // namespace dtessl::internal
