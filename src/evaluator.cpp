#include "internal_ast.hpp"

#include <charconv>

// Evaluate typed expressions and construct action proposals without parser state.
namespace dtessl::internal {

thread_local const FunctionRegistry* active_functions = nullptr;
thread_local const RelationRegistry* active_relations = nullptr;
thread_local const TypeRegistry* active_types = nullptr;

Value resolve_name(const std::string& name, const Environment& environment) {
  if (name == "round") {
    if (environment.round > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      throw Error("simulation round exceeds int range");
    }
    return Value(static_cast<std::int64_t>(environment.round));
  }
  std::string path = name;
  bool before = false;
  if (path.starts_with("before.")) {
    before = true;
    path.erase(0, 7);
  }
  std::size_t cursor = 0;
  auto next_component = [&]() {
    const std::size_t dot = path.find('.', cursor);
    std::string component = path.substr(cursor, dot == std::string::npos ? dot : dot - cursor);
    cursor = dot == std::string::npos ? path.size() : dot + 1U;
    return component;
  };
  std::string root;
  Value value(false);
  bool found_root = false;
  root = next_component();
  if (!before) {
    if (const auto local = environment.locals.find(root);
        local != environment.locals.end()) {
      value = local->second;
      found_root = true;
    } else if (environment.event != nullptr) {
      const auto found = environment.event->fields.find(root);
      if (found != environment.event->fields.end()) {
        value = found->second;
        found_root = true;
      }
    }
  }
  if (!found_root) {
    const auto& state_values = before && environment.before_state != nullptr
                                   ? *environment.before_state
                                   : environment.state;
    if (!environment.lexical_context.empty()) {
      const std::string prefix = environment.lexical_context + ".";
      std::size_t scoped_match = 0U;
      for (const auto& [key, item] : state_values) {
        if (!key.starts_with(prefix)) continue;
        const std::string_view local(key.data() + prefix.size(),
                                     key.size() - prefix.size());
        if ((path == local ||
             (path.starts_with(local) && path.size() > local.size() &&
              path[local.size()] == '.')) &&
            local.size() > scoped_match) {
          scoped_match = local.size();
          root = std::string(local);
          value = item;
          found_root = true;
        }
      }
      if (found_root) {
        cursor = scoped_match == path.size() ? path.size() : scoped_match + 1U;
      }
    }
    if (found_root) {
      // Continue below for a nested record/tuple projection.
    } else {
    cursor = 0;
    std::size_t matched = 0;
    for (const auto& [key, item] : state_values) {
      if (path == key || (path.starts_with(key) && path.size() > key.size() &&
                          path[key.size()] == '.')) {
        if (key.size() > matched) {
          matched = key.size();
          root = key;
          value = item;
          found_root = true;
        }
      }
    }
    if (found_root) cursor = matched == path.size() ? path.size() : matched + 1U;
    }
  }
  if (!found_root) throw Error("unknown value '" + root + "'");
  while (cursor < path.size()) {
    const std::string field_name = next_component();
    if (value.kind() == Value::Kind::Tuple) {
      std::size_t index = 0;
      const auto parsed = std::from_chars(field_name.data(),
                                          field_name.data() + field_name.size(), index);
      if (parsed.ec != std::errc{} || parsed.ptr != field_name.data() + field_name.size() ||
          index >= value.as_tuple().fields.size()) {
        throw Error("tuple index '" + field_name + "' is out of range");
      }
      Value selected = value.as_tuple().fields[index];
      value = std::move(selected);
      continue;
    }
    const auto field = std::lower_bound(
        value.as_record().fields.begin(), value.as_record().fields.end(), field_name,
        [](const auto& item, const std::string& target) { return item.first < target; });
    if (field == value.as_record().fields.end() || field->first != field_name) {
      throw Error("record has no field '" + field_name + "'");
    }
    Value selected = field->second;
    value = std::move(selected);
  }
  return value;
}

Value evaluate(const ExprPtr& expr, Environment& environment) {
  if (!expr) throw Error("missing expression");
  switch (expr->kind) {
    case Expr::Kind::Literal: return *expr->literal;
    case Expr::Kind::Name:
      if (active_relations != nullptr) {
        if (const auto relation = active_relations->find(expr->text);
            relation != active_relations->end()) {
          return materialize_relation(relation->second, environment);
        }
      }
      return resolve_name(expr->text, environment);
    case Expr::Kind::Unary: {
      const Value operand = evaluate(expr->left, environment);
      if (expr->text == "not") return Value(!operand.as_bool());
      if (expr->text == "-") {
        if (operand.kind() == Value::Kind::Int) return Value(-operand.as_exact_int());
        return Value(-operand.as_rational());
      }
      throw Error("unknown unary operator '" + expr->text + "'");
    }
    case Expr::Kind::Binary: {
      if (expr->text == "and") {
        const bool left = evaluate(expr->left, environment).as_bool();
        return Value(left && evaluate(expr->right, environment).as_bool());
      }
      if (expr->text == "or") {
        const bool left = evaluate(expr->left, environment).as_bool();
        return Value(left || evaluate(expr->right, environment).as_bool());
      }
      if (expr->text == "->") {
        const bool left = evaluate(expr->left, environment).as_bool();
        return Value(!left || evaluate(expr->right, environment).as_bool());
      }
      const Value left = evaluate(expr->left, environment);
      const Value right = evaluate(expr->right, environment);
      if (expr->text == "+" || expr->text == "-" || expr->text == "*" ||
          expr->text == "/") {
        if (expr->text != "/" && left.kind() == Value::Kind::Int &&
            right.kind() == Value::Kind::Int) {
          if (expr->text == "+") return Value(left.as_exact_int() + right.as_exact_int());
          if (expr->text == "-") return Value(left.as_exact_int() - right.as_exact_int());
          return Value(left.as_exact_int() * right.as_exact_int());
        }
        const Rational lhs = as_exact_rational(left);
        const Rational rhs = as_exact_rational(right);
        if (expr->text == "+") return Value(lhs + rhs);
        if (expr->text == "-") return Value(lhs - rhs);
        if (expr->text == "*") return Value(lhs * rhs);
        return Value(lhs / rhs);
      }
      throw Error("unknown binary operator '" + expr->text + "'");
    }
    case Expr::Kind::RelationMatch: {
      // This is the single executable path for typed relation predicates.
      // Runtime guards, invariants, functions and ClaimMonitor leaves all call
      // evaluate(), so none may implement equality/order/membership separately.
      const Value left = evaluate(expr->left, environment);
      if (expr->text == "~" && expr->right->kind == Expr::Kind::Name &&
          active_relations != nullptr) {
        if (const auto relation = active_relations->find(expr->right->text);
            relation != active_relations->end()) {
          return Value(relation_membership(relation->second, left, environment));
        }
      }
      if ((expr->text == "~" || expr->text == "in") &&
          expr->right->kind == Expr::Kind::Comprehension) {
        bool present = false;
        std::size_t work = 0;
        visit_collection_expression(
            expr->right, environment,
            [&](const Value& item) {
              present = equal_values(left, item);
              return present;
            }, work);
        return Value(present);
      }
      const Value right = evaluate(expr->right, environment);
      return evaluate_relation_match(*expr, left, right);
    }
    case Expr::Kind::Exists:
    case Expr::Kind::ForAll: {
      const auto previous = environment.locals.find(expr->text);
      const std::optional<Value> saved = previous == environment.locals.end()
                                             ? std::nullopt
                                             : std::optional<Value>(previous->second);
      const auto test_item = [&](const Value& item) {
        environment.locals.insert_or_assign(expr->text, item);
        return evaluate(expr->right, environment).as_bool();
      };
      const bool existential = expr->kind == Expr::Kind::Exists;
      bool result = !existential;
      std::size_t work = 0;
      const auto accept = [&](const Value& item) {
        if (++work > relation_work_limit) throw Error("quantifier exceeds work budget");
        const bool matches = test_item(item);
        if ((existential && matches) || (!existential && !matches)) {
          result = existential;
          return true;
        }
        return false;
      };
      std::size_t enumeration_work = 0;
      visit_collection_expression(expr->left, environment, accept, enumeration_work);
      if (saved) environment.locals.insert_or_assign(expr->text, *saved);
      else environment.locals.erase(expr->text);
      return Value(result);
    }
    case Expr::Kind::Select: {
      const auto previous = environment.locals.find(expr->text);
      const std::optional<Value> saved = previous == environment.locals.end()
                                             ? std::nullopt
                                             : std::optional<Value>(previous->second);
      std::optional<ValueTuple> selected;
      std::vector<Value> selected_score;
      bool tied = false;
      std::size_t work = 0;
      visit_collection_expression(expr->left, environment, [&](const Value& item) {
        const ValueTuple row = expr->direct_relation_binding
                                   ? ValueTuple{{item}}
                                   : item.as_tuple();
        environment.locals.insert_or_assign(expr->text, item);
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
      if (saved) environment.locals.insert_or_assign(expr->text, *saved);
      else environment.locals.erase(expr->text);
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
    case Expr::Kind::Count: {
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
    case Expr::Kind::Comprehension: {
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
    case Expr::Kind::SetInsert:
    case Expr::Kind::SetErase: {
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
    case Expr::Kind::RecordConstruct: {
      ValueRecord record{expr->text, {}};
      for (std::size_t index = 0; index < expr->names.size(); ++index) {
        record.fields.emplace_back(expr->names[index], evaluate(expr->children[index], environment));
      }
      return Value(std::move(record));
    }
    case Expr::Kind::OptionLiteral: {
      if (!expr->resolved_type) throw Error("unverified option literal");
      const std::string identity = type_identity(*expr->resolved_type);
      if (expr->children.empty()) return Value(ValueVariant{identity, "none", {}});
      return Value(ValueVariant{identity, "some",
                                {evaluate(expr->children.front(), environment)}});
    }
    case Expr::Kind::NameConstruct:
      if (!expr->resolved_type || expr->children.size() != 1U ||
          !expr->children.front()->literal) {
        throw Error("unverified name constructor");
      }
      return Value(ValueName{type_identity(*expr->resolved_type),
                             expr->children.front()->literal->as_string()});
    case Expr::Kind::Construct: {
      if (!expr->resolved_type) throw Error("unverified constructor expression");
      if (active_functions != nullptr) {
        const auto function = active_functions->find(expr->text);
        if (function != active_functions->end()) {
          static const std::map<std::string, Value, std::less<>> empty_state;
          Environment nested{empty_state, nullptr, {}, 0};
          for (std::size_t index = 0; index < expr->children.size(); ++index) {
            nested.locals.emplace(function->second.parameters[index].name,
                                  evaluate(expr->children[index], environment));
          }
          return evaluate(function->second.body, nested);
        }
      }
      if (expr->text == "tuple") {
        ValueTuple tuple;
        for (const ExprPtr& child : expr->children) {
          tuple.fields.push_back(evaluate(child, environment));
        }
        return Value(std::move(tuple));
      }
      const bool relation_operation =
          expr->text == "project" || expr->text == "join" ||
          expr->text == "compose" || expr->text == "inverse" ||
          expr->text == "closure" || expr->text == "union" ||
          expr->text == "intersection" || expr->text == "difference" ||
          expr->text == "domain" || expr->text == "range" ||
          expr->text == "product" || expr->text == "identity" ||
          expr->text == "image" || expr->text == "preimage" ||
          expr->text == "reflexive_closure";
      const bool relation_property =
          expr->text == "subset" || expr->text == "disjoint" ||
          expr->text == "functional" || expr->text == "injective" ||
          expr->text == "reflexive" || expr->text == "irreflexive" ||
          expr->text == "symmetric" || expr->text == "antisymmetric" ||
          expr->text == "transitive" || expr->text == "acyclic" ||
          expr->text == "equivalence" || expr->text == "partial_order" ||
          expr->text == "left_total" || expr->text == "surjective" ||
          expr->text == "bijective" || expr->text == "total_order";
      if (relation_property) {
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
      if (relation_operation) {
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
      const std::string identity = type_identity(*expr->resolved_type);
      if (expr->text == "none") return Value(ValueVariant{identity, "none", {}});
      if (expr->text == "some" || expr->text == "ok" || expr->text == "err") {
        return Value(ValueVariant{identity, expr->text,
                                  {evaluate(expr->children.front(), environment)}});
      }
      if (expr->text.find('.') == std::string::npos) {
        return Value(ValueNewtype{expr->text,
                                  {evaluate(expr->children.front(), environment)}});
      }
      const std::size_t dot = expr->text.rfind('.');
      ValueVariant variant{expr->text.substr(0, dot), expr->text.substr(dot + 1U), {}};
      if (!expr->children.empty()) {
        variant.payload.push_back(evaluate(expr->children.front(), environment));
      }
      return Value(std::move(variant));
    }
    case Expr::Kind::Match: {
      const Value scrutinee = evaluate(expr->left, environment);
      const ValueVariant& variant = scrutinee.as_variant();
      for (const MatchArm& arm : expr->arms) {
        const std::size_t dot = arm.constructor.rfind('.');
        const std::string constructor =
            dot == std::string::npos ? arm.constructor : arm.constructor.substr(dot + 1U);
        if (!arm.wildcard && constructor != variant.constructor) continue;
        std::optional<Value> previous;
        if (!arm.binding.empty()) {
          const auto found = environment.locals.find(arm.binding);
          if (found != environment.locals.end()) previous = found->second;
          environment.locals.insert_or_assign(arm.binding, variant.payload.front());
        }
        Value result = evaluate(arm.body, environment);
        if (!arm.binding.empty()) {
          if (previous) environment.locals.insert_or_assign(arm.binding, *previous);
          else environment.locals.erase(arm.binding);
        }
        return result;
      }
      throw Error("verified match had no runtime arm");
    }
  }
  throw Error("invalid expression");
}

std::map<std::string, Value, std::less<>> initial_values(const State& state) {
  std::map<std::string, Value, std::less<>> result;
  for (const Field& field : state.fields) result.emplace(field.name, field.initial);
  return result;
}

void verify_invariants(const State& state,
                       const std::map<std::string, Value, std::less<>>& values,
                       std::uint64_t round) {
  Environment environment{values, nullptr, {}, round};
  for (std::size_t index = 0; index < state.invariants.size(); ++index) {
    const PropertyDecision decision = evaluate_instant_property(
        state.invariants[index], environment,
        PropertyUse{state.name + ".invariant[" + std::to_string(index) + "]",
                    PropertyScope::State, PropertyTrigger::Successor,
                    PropertyFailure::Reject});
    if (decision.disposition == PropertyDisposition::Reject) {
      throw Error("invariant failed in state '" + state.name + "'");
    }
    if (decision.disposition != PropertyDisposition::Admit) {
      throw Error("invalid state invariant Property disposition");
    }
  }
}

std::string resolve_context(const std::string& context, const Environment& environment,
                            const State& state) {
  if (context.empty()) return state.context;
  if (context == state.context) return context;
  try {
    const Value value = resolve_name(context, environment);
    return value.as_string();
  } catch (const Error&) {
    return context;
  }
}

Fragment build_plan(const std::shared_ptr<ActionExpr>& action, Environment& environment,
                    const State& state, ActionPlan& plan,
                    std::unordered_set<std::string>& labels,
                    const DoRegistry& dos,
                    std::string label_prefix,
                    std::string inherited_context,
                    const DoDeclaration* active_do,
                    std::set<std::string, std::less<>> expansion) {
  if (action->kind == ActionExpr::Kind::DoCall) {
    const auto found = dos.find(action->function);
    if (found == dos.end()) {
      throw Error("action invokes unknown named do '" + action->function + "'");
    }
    const DoDeclaration& declaration = found->second;
    if (!expansion.insert(declaration.name).second) {
      throw Error("recursive named do cycle contains '" + declaration.name + "'");
    }
    if (declaration.parameters.size() != action->arguments.size()) {
      throw Error("arguments do not match named do '" + action->function + "'");
    }
    std::map<std::string, Value, std::less<>> locals;
    for (std::size_t index = 0; index < action->arguments.size(); ++index) {
      locals.emplace(declaration.parameters[index].name,
                     evaluate(action->arguments[index], environment));
    }
    Environment inner(environment.state, environment.event, std::move(locals),
                      environment.round, environment.before_state,
                      declaration.context);
    const std::string invocation = action->label.empty()
        ? declaration.name : action->label;
    const std::string prefix = label_prefix.empty()
        ? invocation : label_prefix + "." + invocation;
    return build_plan(declaration.body, inner, state, plan, labels, dos,
                      prefix, declaration.context, &declaration,
                      std::move(expansion));
  }
  if (action->kind == ActionExpr::Kind::Call) {
    const std::string label = label_prefix.empty()
        ? action->label : label_prefix + "." + action->label;
    if (!labels.insert(label).second) {
      throw Error("duplicate action label '" + label + "'");
    }
    ActionCall call;
    call.label = label;
    call.function = action->function;
    call.context = resolve_context(action->context.empty()
                                       ? inherited_context : action->context,
                                   environment, state);
    for (const ExprPtr& argument : action->arguments) {
      call.arguments.push_back(evaluate(argument, environment));
    }
    if (active_do != nullptr) {
      call.effect = active_do->name;
      call.contract.context = active_do->contract.context;
      call.contract.result = active_do->contract.result;
      call.contract.delivery = active_do->contract.delivery;
      call.contract.ordering = active_do->contract.ordering;
      call.contract.retry = active_do->contract.retry;
      call.contract.replay = active_do->contract.replay;
      if (active_do->contract.idempotency_key) {
        call.contract.idempotency_key =
            evaluate(active_do->contract.idempotency_key, environment);
      }
      if (active_do->contract.consistency_key) {
        call.contract.consistency_key =
            evaluate(active_do->contract.consistency_key, environment);
      }
      if (active_do->contract.ordering_key) {
        call.contract.ordering_key =
            evaluate(active_do->contract.ordering_key, environment);
      }
    }
    const std::size_t index = plan.calls.size();
    plan.calls.push_back(std::move(call));
    return {{index}, {index}};
  }

  if (action->children.empty()) return {};
  if (action->kind == ActionExpr::Kind::Parallel) {
    Fragment result;
    for (const auto& child : action->children) {
      Fragment fragment = build_plan(child, environment, state, plan, labels,
                                     dos, label_prefix, inherited_context,
                                     active_do, expansion);
      result.entries.insert(result.entries.end(), fragment.entries.begin(), fragment.entries.end());
      result.exits.insert(result.exits.end(), fragment.exits.begin(), fragment.exits.end());
    }
    return result;
  }

  Fragment result = build_plan(action->children.front(), environment, state,
                               plan, labels, dos, label_prefix,
                               inherited_context, active_do, expansion);
  for (std::size_t index = 1; index < action->children.size(); ++index) {
    Fragment next = build_plan(action->children[index], environment, state,
                               plan, labels, dos, label_prefix,
                               inherited_context, active_do, expansion);
    for (const std::size_t before : result.exits) {
      for (const std::size_t after : next.entries) {
        plan.dependencies.emplace_back(before, after);
      }
    }
    result.exits = std::move(next.exits);
  }
  return result;
}

void validate_event(const Transition& transition, const Event& event,
                    const TypeRegistry& types) {
  if (event.fields.size() != transition.parameters.size()) {
    throw Error("event '" + event.name + "' has the wrong number of fields");
  }
  for (const Parameter& parameter : transition.parameters) {
    const auto found = event.fields.find(parameter.name);
    if (found == event.fields.end()) {
      throw Error("event '" + event.name + "' is missing field '" + parameter.name + "'");
    }
    if (!value_matches_type(found->second, parameter.type, types)) {
      throw Error("event field '" + parameter.name + "' has the wrong type");
    }
  }
}

}  // namespace dtessl::internal
