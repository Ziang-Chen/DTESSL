#include "evaluation.hpp"
#include "type_model.hpp"
#include "value_order.hpp"

#include <algorithm>
#include <limits>

namespace dtessl::internal {

Value evaluate_quantifier(const ExprPtr& expr, Environment& environment) {
  const bool existential = expr->kind == Expr::Kind::Exists;
  std::size_t work = 0;
  std::size_t enumeration_work = 0;
  const bool stopped = visit_collection_expression(
      expr->left, environment, [&](const Value& item) {
        if (++work > relation_work_limit) throw Error("quantifier exceeds work budget");
        LocalBinding binding(environment, expr->text, item);
        return evaluate(expr->right, environment).as_bool() == existential;
      }, enumeration_work);
  return Value(existential ? stopped : !stopped);
}

Value evaluate_select(const ExprPtr& expr, Environment& environment) {
  std::optional<ValueTuple> selected;
  std::vector<Value> selected_score;
  bool tied = false;
  std::size_t work = 0;
  visit_collection_expression(expr->left, environment, [&](const Value& item) {
    const ValueTuple row = expr->direct_relation_binding
                               ? ValueTuple{{item}}
                               : item.as_tuple();
    LocalBinding binding(environment, expr->text, item);
    if (!evaluate(expr->right, environment).as_bool()) return false;
    std::vector<Value> score;
    score.reserve(expr->children.size());
    for (const ExprPtr& component : expr->children) {
      score.push_back(evaluate(component, environment));
    }
    if (!selected) {
      selected = row;
      selected_score = std::move(score);
      return false;
    }
    int order = 0;
    for (std::size_t index = 0; index < score.size(); ++index) {
      order = compare_values(score[index], selected_score[index]);
      if (order != 0) break;
    }
    if (order == 0 && row != *selected) {
      tied = true;
    }
    if (order < 0) {
      tied = false;
      selected = row;
      selected_score = std::move(score);
    }
    return false;
  }, work);
  if (tied) {
    throw Error("select lex score is ambiguous for distinct relation rows");
  }
  const std::string identity = type_identity(*expr->resolved_type);
  if (!selected) return Value(ValueVariant{identity, "none", {}});
  const Value selected_value = expr->direct_relation_binding
                                   ? selected->fields.front()
                                   : Value(std::move(*selected));
  return Value(ValueVariant{identity, "some", {selected_value}});
}

Value evaluate_count(const ExprPtr& expr, Environment& environment) {
  if (expr->left->kind == Expr::Kind::Comprehension ||
      (expr->left->kind == Expr::Kind::Name && active_relations != nullptr &&
       active_relations->contains(expr->left->text))) {
    std::size_t size = 0;
    std::size_t work = 0;
    visit_collection_expression(
        expr->left, environment,
        [&](const Value&) {
          ++size;
          return false;
        }, work);
    return Value(static_cast<std::int64_t>(size));
  }
  const Value collection = evaluate(expr->left, environment);
  std::size_t size = 0;
  switch (collection.kind()) {
    case Value::Kind::StringSet: size = collection.as_string_set().values.size(); break;
    case Value::Kind::List: size = collection.as_list().values.size(); break;
    case Value::Kind::Set: size = collection.as_set().values.size(); break;
    case Value::Kind::Map: size = collection.as_map().entries.size(); break;
    case Value::Kind::Bag: size = collection.as_bag().entries.size(); break;
    case Value::Kind::Relation: size = collection.as_relation().rows.size(); break;
    case Value::Kind::Bool:
    case Value::Kind::Int:
    case Value::Kind::Rational:
    case Value::Kind::String:
    case Value::Kind::Record:
    case Value::Kind::Variant:
    case Value::Kind::Newtype: throw Error("count needs a finite collection");
    case Value::Kind::Name: throw Error("count needs a finite collection");
    case Value::Kind::Tuple: throw Error("count needs a finite collection");
  }
  if (size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) {
    throw Error("set size exceeds int range");
  }
  return Value(static_cast<std::int64_t>(size));
}

Value evaluate_comprehension(const ExprPtr& expr, Environment& environment) {
  if (!expr->resolved_type) throw Error("unverified comprehension");
  std::size_t work = 0;
  if (expr->text == "set" || expr->text == "set_union") {
    ValueSet output;
    visit_collection_expression(
        expr, environment,
        [&](const Value& item) {
          output.values.push_back(item);
          if (output.values.size() > relation_row_limit) {
            throw Error("set comprehension exceeds row budget");
          }
          return false;
        }, work);
    return Value(std::move(output));
  }
  ValueRelation output{expr->resolved_type->elements.size(), {}};
  visit_comprehension(
      expr, environment,
      [&](const Value& item) {
        output.rows.push_back(expr->resolved_type->direct_relation_row
                                  ? ValueTuple{{item}}
                                  : item.as_tuple());
        if (output.rows.size() > relation_row_limit) {
          throw Error("relation comprehension exceeds row budget");
        }
        return false;
      }, work);
  return Value(std::move(output));
}

Value evaluate_set_update(const ExprPtr& expr, Environment& environment) {
  const Value collection = evaluate(expr->left, environment);
  const Value item = evaluate(expr->right, environment);
  if (collection.kind() == Value::Kind::StringSet) {
    StringSet result = collection.as_string_set();
    if (expr->kind == Expr::Kind::SetInsert) result.values.insert(item.as_string());
    else result.values.erase(item.as_string());
    return Value(std::move(result));
  }
  ValueSet result = collection.as_set();
  if (expr->kind == Expr::Kind::SetInsert) {
    result.values.push_back(item);
  } else {
    result.values.erase(
        std::remove_if(result.values.begin(), result.values.end(), [&](const Value& value) {
          return canonical_compare(value, item) == 0;
        }),
        result.values.end());
  }
  return Value(std::move(result));
}

}  // namespace dtessl::internal
