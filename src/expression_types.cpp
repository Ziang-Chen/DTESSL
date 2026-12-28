#include "inference.hpp"
#include "verification.hpp"
#include <charconv>

namespace dtessl::internal {

namespace {

DataType value_type(const Value& value) {
  switch (value.kind()) {
    case Value::Kind::Bool:
      return bool_type();
    case Value::Kind::Int:
      return int_type();
    case Value::Kind::Rational:
      return rational_type();
    case Value::Kind::String:
      return string_type();
    case Value::Kind::StringSet:
      return DataType(DataType::Kind::Set, string_type());
    case Value::Kind::List:
      if (value.as_list().values.empty()) throw Error("cannot infer empty list type");
      return DataType(DataType::Kind::List, value_type(value.as_list().values.front()));
    case Value::Kind::Set:
      if (value.as_set().values.empty()) throw Error("cannot infer empty set type");
      return DataType(DataType::Kind::Set, value_type(value.as_set().values.front()));
    case Value::Kind::Map:
      if (value.as_map().entries.empty()) throw Error("cannot infer empty map type");
      return DataType(DataType::Kind::Map, value_type(value.as_map().entries.front().first),
                      value_type(value.as_map().entries.front().second));
    case Value::Kind::Bag:
      if (value.as_bag().entries.empty()) throw Error("cannot infer empty bag type");
      return DataType(DataType::Kind::Bag, value_type(value.as_bag().entries.front().first));
    case Value::Kind::Record:
      return DataType(DataType::Kind::Named, value.as_record().type_id);
    case Value::Kind::Variant:
      if (value.as_variant().type_id.starts_with("option<") ||
          value.as_variant().type_id.starts_with("result<")) {
        throw Error("structural variant type needs its declared context");
      }
      return DataType(DataType::Kind::Named, value.as_variant().type_id);
    case Value::Kind::Newtype:
      return DataType(DataType::Kind::Named, value.as_newtype().type_id);
    case Value::Kind::Name:
      return DataType(DataType::Kind::Named, value.as_name().type_id);
    case Value::Kind::Tuple: {
      std::vector<DataType> elements;
      elements.reserve(value.as_tuple().fields.size());
      for (const Value& field : value.as_tuple().fields) elements.push_back(value_type(field));
      return DataType(DataType::Kind::Tuple, std::move(elements));
    }
    case Value::Kind::Relation: {
      if (value.as_relation().rows.empty()) throw Error("cannot infer empty relation type");
      std::vector<DataType> elements;
      for (const Value& field : value.as_relation().rows.front().fields) {
        elements.push_back(value_type(field));
      }
      return DataType(DataType::Kind::Relation, std::move(elements));
    }
  }
  throw Error("invalid value kind");
}

}  // namespace

DataType infer_type(const ExprPtr& expr, const TypeEnvironment& state,
                    const TypeEnvironment& event, const TypeEnvironment& locals,
                    const TypeRegistry& types) {
  return Inference{state, event, locals, types}.infer(expr);
}

DataType Inference::infer(const ExprPtr& expr) const {
  try {
    return dispatch(expr);
  } catch (const Error& error) {
    if (error.line() == 0 && expr && expr->line != 0) {
      throw Error(error.what(), expr->line, expr->column);
    }
    throw;
  }
}

DataType Inference::dispatch(const ExprPtr& expr) const {
  if (!expr) throw Error("missing expression");
  const auto resolved = [&](DataType type) {
    expr->resolved_type = type;
    return type;
  };
  switch (expr->kind) {
    case Expr::Kind::Literal:
      return value_type(*expr->literal);
    case Expr::Kind::Name:
      return name_type(expr);
    case Expr::Kind::Unary: {
      const DataType operand = infer(expr->left);
      if (expr->text == "not") {
        if (operand.kind != DataType::Kind::Bool) throw Error("not requires bool");
        return bool_type();
      }
      if (operand.kind != DataType::Kind::Int && operand.kind != DataType::Kind::Rational) {
        throw Error("numeric negation requires int or rational");
      }
      return operand;
    }
    case Expr::Kind::Binary: {
      const DataType left = infer(expr->left);
      const DataType right = infer(expr->right);
      if (expr->text == "and" || expr->text == "or" || expr->text == "->") {
        if (left.kind != DataType::Kind::Bool || right.kind != DataType::Kind::Bool) {
          throw Error("logical operators need bool operands");
        }
        return bool_type();
      }
      if (expr->text == "+" || expr->text == "-" || expr->text == "*" || expr->text == "/") {
        const bool left_numeric =
            left.kind == DataType::Kind::Int || left.kind == DataType::Kind::Rational;
        const bool right_numeric =
            right.kind == DataType::Kind::Int || right.kind == DataType::Kind::Rational;
        if (!left_numeric || !right_numeric) {
          throw Error("arithmetic operators need exact numeric operands");
        }
        if (expr->text != "/" && left.kind == DataType::Kind::Int &&
            right.kind == DataType::Kind::Int)
          return int_type();
        return rational_type();
      }
      throw Error("unknown binary operator '" + expr->text + "'");
    }
    case Expr::Kind::RelationMatch: {
      const DataType left = infer(expr->left);
      const DataType right = infer(expr->right);
      return verify_relation_match(*expr, left, right);
    }
    case Expr::Kind::Exists:
    case Expr::Kind::ForAll:
      return binding_type(expr);
    case Expr::Kind::Select:
      return resolved(binding_type(expr));
    case Expr::Kind::Count:
      if (const DataType collection = infer(expr->left);
          collection.kind != DataType::Kind::List && collection.kind != DataType::Kind::Set &&
          collection.kind != DataType::Kind::Map && collection.kind != DataType::Kind::Bag &&
          collection.kind != DataType::Kind::Relation) {
        throw Error("count needs a finite collection");
      }
      return int_type();
    case Expr::Kind::SetInsert:
    case Expr::Kind::SetErase: {
      const DataType collection = infer(expr->left);
      if (collection.kind != DataType::Kind::Set || infer(expr->right) != *collection.first) {
        throw Error("insert/erase item type must match finite set element type");
      }
      return collection;
    }
    case Expr::Kind::OptionLiteral: {
      if (expr->children.empty()) {
        throw Error("empty option [] requires an expected [T] type");
      }
      if (expr->children.size() != 1U) throw Error("option literal has too many values");
      return resolved(DataType(DataType::Kind::Option, infer(expr->children.front())));
    }
    case Expr::Kind::NameConstruct:
      return resolved(logical_name_type(expr));
    case Expr::Kind::Comprehension:
      return resolved(comprehension_type(expr));
    case Expr::Kind::RecordConstruct:
      return resolved(record_type(expr));
    case Expr::Kind::Construct:
      return resolved(construct_type(expr));
    case Expr::Kind::Match:
      return resolved(match_type(expr));
  }
  throw Error("invalid expression");
}

DataType Inference::name_type(const ExprPtr& expr) const {
  if (expr->text == "round") return int_type();
  std::string path = expr->text;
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
  DataType current;
  bool found_root = false;
  root = next_component();
  if (!before) {
    if (const auto found = locals.find(root); found != locals.end()) {
      current = found->second;
      found_root = true;
    } else if (const auto found = event.find(root); found != event.end()) {
      current = found->second;
      found_root = true;
    }
  }
  if (!found_root) {
    // State keys may themselves be qualified (for example
    // scheduler.phase). Prefer the longest matching key before treating
    // the remaining components as record projections.
    cursor = 0;
    std::size_t matched = 0;
    for (const auto& [key, type] : state) {
      if (path == key ||
          (path.starts_with(key) && path.size() > key.size() && path[key.size()] == '.')) {
        if (key.size() > matched) {
          matched = key.size();
          root = key;
          current = type;
          found_root = true;
        }
      }
    }
    if (found_root) cursor = matched == path.size() ? path.size() : matched + 1U;
  }
  if (!found_root && !before && path == root && active_relations != nullptr) {
    if (const auto relation = active_relations->find(root);
        relation != active_relations->end()) {
      return relation->second.type;
    }
  }
  if (!found_root) throw Error("unknown value '" + root + "'");
  while (cursor < path.size()) {
    const std::string field_name = next_component();
    if (current.kind == DataType::Kind::Tuple) {
      std::size_t index = 0;
      const auto parsed =
          std::from_chars(field_name.data(), field_name.data() + field_name.size(), index);
      if (parsed.ec != std::errc{} || parsed.ptr != field_name.data() + field_name.size() ||
          index >= current.elements.size()) {
        throw Error("tuple index '" + field_name + "' is out of range");
      }
      // Copy out before replacing current: the selected element is owned
      // by current.elements and would otherwise be invalidated mid-copy.
      DataType selected = current.elements[index];
      current = std::move(selected);
      continue;
    }
    if (current.kind != DataType::Kind::Named) {
      throw Error("field access requires a record or tuple value");
    }
    const TypeDefinition& definition = types.at(current.name);
    if (definition.kind != TypeDefinition::Kind::Record) {
      throw Error("field access requires a record value");
    }
    const auto field =
        std::find_if(definition.fields.begin(), definition.fields.end(),
                     [&](const TypeField& item) { return item.name == field_name; });
    if (field == definition.fields.end()) {
      throw Error("record '" + definition.name + "' has no field '" + field_name + "'");
    }
    current = field->type;
  }
  return current;
}

TypeEnvironment lexical_context_types(const TypeEnvironment& state, std::string_view context,
                                      std::size_t line, std::size_t column) {
  TypeEnvironment result = state;
  if (context.empty()) return result;
  const std::string prefix = std::string(context) + ".";
  bool found_context = false;
  for (const auto& [key, type] : state) {
    if (!key.starts_with(prefix)) continue;
    found_context = true;
    const std::string local = key.substr(prefix.size());
    const auto [existing, inserted] = result.emplace(local, type);
    if (!inserted && existing->second != type) {
      throw Error("context @" + std::string(context) + " has ambiguous field '" + local + "'",
                  line, column);
    }
  }
  if (!found_context) {
    throw Error("unknown relation context @" + std::string(context), line, column);
  }
  return result;
}

void verify_temporal_expression(const TemporalExprPtr& expression, const TypeEnvironment& state,
                                const TypeRegistry& types) {
  if (!expression) throw Error("missing temporal expression");
  if (expression->kind == TemporalExpr::Kind::Atom) {
    if (!expression->atom ||
        infer_type(expression->atom, state, {}, {}, types).kind != DataType::Kind::Bool) {
      throw Error("temporal atom must be bool", expression->line, expression->column);
    }
    return;
  }
  if (!expression->left) {
    throw Error("temporal operator is missing an operand", expression->line,
                expression->column);
  }
  verify_temporal_expression(expression->left, state, types);
  if (expression->kind == TemporalExpr::Kind::TraceRelationMatch ||
      expression->kind == TemporalExpr::Kind::And ||
      expression->kind == TemporalExpr::Kind::Or ||
      expression->kind == TemporalExpr::Kind::Until ||
      expression->kind == TemporalExpr::Kind::Since) {
    if (!expression->right) {
      throw Error("binary temporal operator is missing an operand", expression->line,
                  expression->column);
    }
    verify_temporal_expression(expression->right, state, types);
  }
  if (expression->kind == TemporalExpr::Kind::TraceRelationMatch &&
      expression->relation != "happens_before") {
    throw Error("unknown trace relation '" + expression->relation + "'", expression->line,
                expression->column);
  }
}

}  // namespace dtessl::internal
