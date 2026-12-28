#include "internal_ast.hpp"

#include <charconv>
#include <iterator>

// Shared by parse and language analysis, including all initial-state checks.
namespace dtessl::internal {

std::optional<std::pair<ExactInt, ExactInt>> integer_trait_bounds(
    std::string_view trait) {
  const auto bounds = [&](std::string_view minimum,
                          std::string_view maximum) {
    return std::optional<std::pair<ExactInt, ExactInt>>{
        std::pair{ExactInt::parse(minimum), ExactInt::parse(maximum)}};
  };
  if (trait == "int8") return bounds("-128", "127");
  if (trait == "uint8") return bounds("0", "255");
  if (trait == "int16") return bounds("-32768", "32767");
  if (trait == "uint16") return bounds("0", "65535");
  if (trait == "int32") return bounds("-2147483648", "2147483647");
  if (trait == "uint32") return bounds("0", "4294967295");
  if (trait == "int64") {
    return bounds("-9223372036854775808", "9223372036854775807");
  }
  if (trait == "uint64") return bounds("0", "18446744073709551615");
  return std::nullopt;
}

bool same_base_type(const DataType& left, const DataType& right) {
  if (left.kind != right.kind || left.name != right.name ||
      left.direct_relation_row != right.direct_relation_row ||
      left.elements.size() != right.elements.size()) {
    return false;
  }
  if (static_cast<bool>(left.first) != static_cast<bool>(right.first) ||
      static_cast<bool>(left.second) != static_cast<bool>(right.second)) {
    return false;
  }
  if (left.first && !same_base_type(*left.first, *right.first)) return false;
  if (left.second && !same_base_type(*left.second, *right.second)) return false;
  for (std::size_t index = 0; index < left.elements.size(); ++index) {
    if (!same_base_type(left.elements[index], right.elements[index])) return false;
  }
  return true;
}

bool finite_trait_accepts(const Value& value, const DataType& type,
                          const TypeRegistry& types) {
  if (type.specific_trait.empty()) return true;
  if (const auto bounds = integer_trait_bounds(type.specific_trait)) {
    return value.kind() == Value::Kind::Int &&
        compare(value.as_exact_int(), bounds->first) >= 0 &&
        compare(value.as_exact_int(), bounds->second) <= 0;
  }
  if (type.specific_trait == "bool") {
    return value.kind() == Value::Kind::Bool;
  }
  const auto definition = types.find(type.specific_trait);
  if (definition == types.end() || type.kind != DataType::Kind::Named ||
      type.name != type.specific_trait ||
      value.kind() != Value::Kind::Variant ||
      value.as_variant().type_id != type.name) {
    return false;
  }
  return std::any_of(
      definition->second.constructors.begin(),
      definition->second.constructors.end(),
      [&](const VariantConstructor& constructor) {
        return !constructor.payload &&
            constructor.name == value.as_variant().constructor &&
            value.as_variant().payload.empty();
      });
}

// Executable static-constraint admission shared by declarations, runtime
// rewrites, and Solver candidate generation. A finite domain is the enumerable
// fragment of the same constraint profile; invariants/where clauses further
// filter candidates through the ordinary predicate evaluator.
bool static_type_constraint_accepts(const Value& value, const DataType& type,
                                    const TypeRegistry& types) {
  if (!finite_trait_accepts(value, type, types)) return false;
  if (!type.finite_domain) return true;
  if (type.finite_domain->kind == FiniteDomainSpec::Kind::Enumeration) {
    return std::binary_search(
        type.finite_domain->values.begin(), type.finite_domain->values.end(), value,
        [](const Value& left, const Value& right) {
          return canonical_compare(left, right) < 0;
        });
  }
  if (value.kind() != Value::Kind::Int) return false;
  const ExactInt& item = value.as_exact_int();
  const ExactInt& begin = type.finite_domain->begin;
  const ExactInt& stride = type.finite_domain->stride;
  const ExactInt& end = type.finite_domain->end;
  if (stride.is_zero()) return false;
  if (!stride.is_negative()) {
    if (compare(item, begin) < 0 || compare(item, end) > 0) return false;
  } else if (compare(item, begin) > 0 || compare(item, end) < 0) {
    return false;
  }
  return ((item - begin) % stride).is_zero();
}

std::optional<std::vector<Value>> generate_static_constraint_domain(
    const DataType& type, const TypeRegistry& types) {
  if (type.finite_domain &&
      type.finite_domain->kind == FiniteDomainSpec::Kind::Enumeration) {
    return type.finite_domain->values;
  }
  if (type.finite_domain &&
      type.finite_domain->kind == FiniteDomainSpec::Kind::IntegerRange) {
    std::vector<Value> result;
    ExactInt value = type.finite_domain->begin;
    const auto within = [&]() {
      return type.finite_domain->stride.is_negative()
                 ? compare(value, type.finite_domain->end) >= 0
                 : compare(value, type.finite_domain->end) <= 0;
    };
    while (within()) {
      if (result.size() == finite_domain_value_limit) return std::nullopt;
      result.emplace_back(value);
      value = value + type.finite_domain->stride;
    }
    return result;
  }
  // Both bool and typetrait<bool> are finite. Explicit subsets above win.
  if (type.kind == DataType::Kind::Bool) {
    return std::vector<Value>{Value(false), Value(true)};
  }
  if (const auto bounds = integer_trait_bounds(type.specific_trait)) {
    const ExactInt count = bounds->second - bounds->first + ExactInt(1);
    if (!count.fits_int64() || count.to_int64() < 0 ||
        static_cast<std::uint64_t>(count.to_int64()) >
            finite_domain_value_limit) {
      return std::nullopt;
    }
    std::vector<Value> result;
    for (ExactInt value = bounds->first;
         compare(value, bounds->second) <= 0;
         value = value + ExactInt(1)) {
      result.emplace_back(value);
    }
    return result;
  }
  if (!type.specific_trait.empty() && type.kind == DataType::Kind::Named) {
    const auto definition = types.find(type.name);
    if (definition == types.end() ||
        definition->second.constructors.size() > finite_domain_value_limit ||
        std::any_of(definition->second.constructors.begin(),
                    definition->second.constructors.end(),
                    [](const VariantConstructor& constructor) {
                      return constructor.payload.has_value();
                    })) {
      return std::nullopt;
    }
    std::vector<Value> result;
    for (const VariantConstructor& constructor :
         definition->second.constructors) {
      result.emplace_back(ValueVariant{type.name, constructor.name, {}});
    }
    return result;
  }
  return std::nullopt;
}

std::string type_identity(const DataType& type) {
  const auto variadic_identity = [&](std::string_view constructor) {
    std::string result(constructor);
    result += "<";
    for (std::size_t index = 0; index < type.elements.size(); ++index) {
      if (index != 0) result += ",";
      result += type_identity(type.elements[index]);
    }
    return result + ">";
  };
  std::string result;
  switch (type.kind) {
    case DataType::Kind::Bool: result = "bool"; break;
    case DataType::Kind::Int: result = "int"; break;
    case DataType::Kind::Rational: result = "rational"; break;
    case DataType::Kind::String: result = "string"; break;
    case DataType::Kind::Named:
      result = type.name;
      if (!type.elements.empty()) {
        result += "<";
        for (std::size_t index = 0; index < type.elements.size(); ++index) {
          if (index != 0U) result += ",";
          result += type_identity(type.elements[index]);
        }
        result += ">";
      }
      break;
    case DataType::Kind::List:
      result = "list<" + type_identity(*type.first) + ">";
      break;
    case DataType::Kind::Set:
      result = "set<" + type_identity(*type.first) + ">";
      break;
    case DataType::Kind::Bag:
      result = "bag<" + type_identity(*type.first) + ">";
      break;
    case DataType::Kind::Option:
      result = "option<" + type_identity(*type.first) + ">";
      break;
    case DataType::Kind::Tuple:
      result = "<";
      for (std::size_t index = 0; index < type.elements.size(); ++index) {
        if (index != 0U) result += ",";
        result += type_identity(type.elements[index]);
      }
      result += ">";
      break;
    case DataType::Kind::Relation: result = variadic_identity("relation"); break;
    case DataType::Kind::Map:
      result = "map<" + type_identity(*type.first) + "," +
          type_identity(*type.second) + ">";
      break;
    case DataType::Kind::Result:
      result = "result<" + type_identity(*type.first) + "," +
          type_identity(*type.second) + ">";
      break;
  }
  if (!type.specific_trait.empty()) {
    result = "typetrait<" + type.specific_trait + ">";
  }
  if (type.finite_domain) {
    if (type.finite_domain->kind == FiniteDomainSpec::Kind::Enumeration) {
      result += "{";
      for (std::size_t index = 0; index < type.finite_domain->values.size(); ++index) {
        if (index != 0U) result += ",";
        result += value_text(type.finite_domain->values[index]);
      }
      result += "}";
    } else {
      result += "[" + type.finite_domain->begin.text() + ":" +
          type.finite_domain->stride.text() + ":" +
          type.finite_domain->end.text() + "]";
    }
  }
  return result;
}

const State& find_state(const Program::Impl& program, std::string_view name) {
  if (!program.state_index.empty()) {
    if (const auto indexed = program.state_index.find(name);
        indexed != program.state_index.end()) {
      return program.states.at(program.state_positions_by_id.at(indexed->second));
    }
    if (const auto alias = program.state_alias_index.find(name);
        alias != program.state_alias_index.end()) {
      return program.states.at(program.state_positions_by_id.at(alias->second));
    }
    throw Error("unknown state '" + std::string(name) + "'");
  }
  const auto found = std::find_if(program.states.begin(), program.states.end(),
                                  [&](const State& state) { return state.name == name; });
  if (found == program.states.end()) {
    throw Error("unknown state '" + std::string(name) + "'");
  }
  return *found;
}

const State& find_state(const Program::Impl& program, StateId state_id) {
  if (state_id >= program.state_positions_by_id.size()) {
    throw Error("invalid encoded StateId");
  }
  return program.states.at(program.state_positions_by_id[state_id]);
}

DataType value_type(const Value& value) {
  switch (value.kind()) {
    case Value::Kind::Bool: return bool_type();
    case Value::Kind::Int: return int_type();
    case Value::Kind::Rational: return rational_type();
    case Value::Kind::String: return string_type();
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

bool value_matches_type(const Value& value, const DataType& type,
                        const TypeRegistry& types);

bool value_matches_base_type(const Value& value, const DataType& type,
                             const TypeRegistry& types) {
  switch (type.kind) {
    case DataType::Kind::Bool: return value.kind() == Value::Kind::Bool;
    case DataType::Kind::Int: return value.kind() == Value::Kind::Int;
    case DataType::Kind::Rational: return value.kind() == Value::Kind::Rational;
    case DataType::Kind::String: return value.kind() == Value::Kind::String;
    case DataType::Kind::List:
      if (value.kind() != Value::Kind::List) return false;
      return std::all_of(value.as_list().values.begin(), value.as_list().values.end(),
                         [&](const Value& item) { return value_matches_type(item, *type.first, types); });
    case DataType::Kind::Set:
      if (value.kind() == Value::Kind::StringSet) {
        return type.first->kind == DataType::Kind::String;
      }
      if (value.kind() != Value::Kind::Set) return false;
      return std::all_of(value.as_set().values.begin(), value.as_set().values.end(),
                         [&](const Value& item) { return value_matches_type(item, *type.first, types); });
    case DataType::Kind::Map:
      if (value.kind() != Value::Kind::Map) return false;
      return std::all_of(value.as_map().entries.begin(), value.as_map().entries.end(),
                         [&](const auto& entry) {
                           return value_matches_type(entry.first, *type.first, types) &&
                                  value_matches_type(entry.second, *type.second, types);
                         });
    case DataType::Kind::Bag:
      if (value.kind() != Value::Kind::Bag) return false;
      return std::all_of(value.as_bag().entries.begin(), value.as_bag().entries.end(),
                         [&](const auto& entry) {
                           return value_matches_type(entry.first, *type.first, types);
                         });
    case DataType::Kind::Named: {
      const auto definition = types.find(type.name);
      if (definition == types.end()) return false;
      if (definition->second.kind == TypeDefinition::Kind::Record) {
        if (value.kind() != Value::Kind::Record || value.as_record().type_id != type.name ||
            value.as_record().fields.size() != definition->second.fields.size()) return false;
        for (const TypeField& field : definition->second.fields) {
          const auto found = std::lower_bound(
              value.as_record().fields.begin(), value.as_record().fields.end(), field.name,
              [](const auto& item, const std::string& name) { return item.first < name; });
          if (found == value.as_record().fields.end() || found->first != field.name ||
              !value_matches_type(found->second, field.type, types)) return false;
        }
        return true;
      }
      if (definition->second.kind == TypeDefinition::Kind::Newtype) {
        return value.kind() == Value::Kind::Newtype &&
               value.as_newtype().type_id == type.name &&
               value_matches_type(value.as_newtype().payload.front(),
                                  *definition->second.underlying, types);
      }
      if (definition->second.kind == TypeDefinition::Kind::Name) {
        DataType runtime_type = type;
        runtime_type.finite_domain.reset();
        runtime_type.specific_trait.clear();
        return value.kind() == Value::Kind::Name &&
               value.as_name().type_id == type_identity(runtime_type);
      }
      if (value.kind() != Value::Kind::Variant || value.as_variant().type_id != type.name) {
        return false;
      }
      const auto constructor = std::find_if(
          definition->second.constructors.begin(), definition->second.constructors.end(),
          [&](const VariantConstructor& item) {
            return item.name == value.as_variant().constructor;
          });
      if (constructor == definition->second.constructors.end()) return false;
      if (!constructor->payload) return value.as_variant().payload.empty();
      return value.as_variant().payload.size() == 1U &&
             value_matches_type(value.as_variant().payload.front(), *constructor->payload, types);
    }
    case DataType::Kind::Option:
      if (value.kind() != Value::Kind::Variant ||
          value.as_variant().type_id != type_identity(type)) return false;
      if (value.as_variant().constructor == "none") return value.as_variant().payload.empty();
      return value.as_variant().constructor == "some" && value.as_variant().payload.size() == 1U &&
             value_matches_type(value.as_variant().payload.front(), *type.first, types);
    case DataType::Kind::Result:
      if (value.kind() != Value::Kind::Variant ||
          value.as_variant().type_id != type_identity(type) ||
          value.as_variant().payload.size() != 1U) return false;
      if (value.as_variant().constructor == "ok") {
        return value_matches_type(value.as_variant().payload.front(), *type.first, types);
      }
      return value.as_variant().constructor == "err" &&
             value_matches_type(value.as_variant().payload.front(), *type.second, types);
    case DataType::Kind::Tuple:
      if (value.kind() != Value::Kind::Tuple ||
          value.as_tuple().fields.size() != type.elements.size()) return false;
      for (std::size_t index = 0; index < type.elements.size(); ++index) {
        if (!value_matches_type(value.as_tuple().fields[index], type.elements[index], types)) {
          return false;
        }
      }
      return true;
    case DataType::Kind::Relation:
      if (value.kind() != Value::Kind::Relation ||
          value.as_relation().arity != type.elements.size()) return false;
      for (const ValueTuple& row : value.as_relation().rows) {
        if (!value_matches_type(Value(row),
                                DataType(DataType::Kind::Tuple, type.elements), types)) {
          return false;
        }
      }
      return true;
  }
  return false;
}

bool value_matches_type(const Value& value, const DataType& type,
                        const TypeRegistry& types) {
  return value_matches_base_type(value, type, types) &&
      static_type_constraint_accepts(value, type, types);
}

const Field& find_field(const State& state, std::string_view name) {
  const auto found = std::find_if(state.fields.begin(), state.fields.end(),
                                  [&](const Field& field) { return field.name == name; });
  if (found == state.fields.end()) {
    throw Error("state '" + state.name + "' has no field '" + std::string(name) + "'");
  }
  return *found;
}

DataType infer_type(const ExprPtr& expr, const TypeEnvironment& state,
                    const TypeEnvironment& event, TypeEnvironment locals,
                    const TypeRegistry& types);

DataType infer_type_impl(const ExprPtr& expr, const TypeEnvironment& state,
                         const TypeEnvironment& event, TypeEnvironment locals,
                         const TypeRegistry& types) {
  if (!expr) throw Error("missing expression");
  switch (expr->kind) {
    case Expr::Kind::Literal: return value_type(*expr->literal);
    case Expr::Kind::Name: {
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
          if (path == key || (path.starts_with(key) && path.size() > key.size() &&
                              path[key.size()] == '.')) {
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
          const auto parsed = std::from_chars(field_name.data(),
                                              field_name.data() + field_name.size(), index);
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
        const auto field = std::find_if(definition.fields.begin(), definition.fields.end(),
                                        [&](const TypeField& item) {
                                          return item.name == field_name;
                                        });
        if (field == definition.fields.end()) {
          throw Error("record '" + definition.name + "' has no field '" + field_name + "'");
        }
        current = field->type;
      }
      return current;
    }
    case Expr::Kind::Unary: {
      const DataType operand = infer_type(expr->left, state, event, std::move(locals), types);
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
      const DataType left = infer_type(expr->left, state, event, locals, types);
      const DataType right = infer_type(expr->right, state, event, std::move(locals), types);
      if (expr->text == "and" || expr->text == "or" || expr->text == "->") {
        if (left.kind != DataType::Kind::Bool || right.kind != DataType::Kind::Bool) {
          throw Error("logical operators need bool operands");
        }
        return bool_type();
      }
      if (expr->text == "+" || expr->text == "-" || expr->text == "*" ||
          expr->text == "/") {
        const bool left_numeric = left.kind == DataType::Kind::Int ||
                                  left.kind == DataType::Kind::Rational;
        const bool right_numeric = right.kind == DataType::Kind::Int ||
                                   right.kind == DataType::Kind::Rational;
        if (!left_numeric || !right_numeric) {
          throw Error("arithmetic operators need exact numeric operands");
        }
        if (expr->text != "/" && left.kind == DataType::Kind::Int &&
            right.kind == DataType::Kind::Int) return int_type();
        return rational_type();
      }
      throw Error("unknown binary operator '" + expr->text + "'");
    }
    case Expr::Kind::RelationMatch: {
      const DataType left = infer_type(expr->left, state, event, locals, types);
      const DataType right = infer_type(expr->right, state, event, std::move(locals), types);
      return verify_relation_match(*expr, left, right);
    }
    case Expr::Kind::Exists:
    case Expr::Kind::ForAll: {
      if (expr->left->kind == Expr::Kind::Name && active_relations != nullptr) {
        if (const auto relation = active_relations->find(expr->left->text);
            relation != active_relations->end() && !relation->second.enumerable) {
          throw Error("quantifier needs an enumerable relation; add finite generators");
        }
      }
      const DataType domain = infer_type(expr->left, state, event, locals, types);
      if (domain.kind == DataType::Kind::Set) {
        locals.insert_or_assign(expr->text, *domain.first);
      } else if (domain.kind == DataType::Kind::Relation) {
        expr->direct_relation_binding = domain.direct_relation_row;
        locals.insert_or_assign(
            expr->text, domain.direct_relation_row
                            ? domain.elements.front()
                            : DataType(DataType::Kind::Tuple, domain.elements));
      } else {
        throw Error("quantifier needs a finite set or relation domain");
      }
      if (infer_type(expr->right, state, event, std::move(locals), types).kind !=
          DataType::Kind::Bool) {
        throw Error("quantifier predicate must be bool");
      }
      return bool_type();
    }
    case Expr::Kind::Count:
      if (const DataType collection = infer_type(expr->left, state, event, std::move(locals), types);
          collection.kind != DataType::Kind::List && collection.kind != DataType::Kind::Set &&
          collection.kind != DataType::Kind::Map && collection.kind != DataType::Kind::Bag &&
          collection.kind != DataType::Kind::Relation) {
        throw Error("count needs a finite collection");
      }
      return int_type();
    case Expr::Kind::Select: {
      if (expr->left->kind == Expr::Kind::Name && active_relations != nullptr) {
        if (const auto relation = active_relations->find(expr->left->text);
            relation != active_relations->end() && !relation->second.enumerable) {
          throw Error("select needs an enumerable relation; add finite generators");
        }
      }
      const DataType domain = infer_type(expr->left, state, event, locals, types);
      if (domain.kind != DataType::Kind::Relation) {
        throw Error("select needs a finite relation domain");
      }
      expr->direct_relation_binding = domain.direct_relation_row;
      const DataType row_type = domain.direct_relation_row
                                    ? domain.elements.front()
                                    : DataType(DataType::Kind::Tuple, domain.elements);
      locals.insert_or_assign(expr->text, row_type);
      if (infer_type(expr->right, state, event, locals, types).kind !=
          DataType::Kind::Bool) {
        throw Error("select predicate must be bool");
      }
      if (expr->children.empty()) throw Error("select requires a lexicographic score");
      for (const ExprPtr& score : expr->children) {
        const DataType score_type = infer_type(score, state, event, locals, types);
        const bool logical_name = score_type.kind == DataType::Kind::Named &&
            types.at(score_type.name).kind == TypeDefinition::Kind::Name;
        if (score_type.kind != DataType::Kind::Bool &&
            score_type.kind != DataType::Kind::Int &&
            score_type.kind != DataType::Kind::Rational &&
            score_type.kind != DataType::Kind::String && !logical_name) {
          throw Error("select lex score must be bool, exact numeric, string, or name");
        }
      }
      DataType result(DataType::Kind::Option, row_type);
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::OptionLiteral: {
      if (expr->children.empty()) {
        throw Error("empty option [] requires an expected [T] type");
      }
      if (expr->children.size() != 1U) throw Error("option literal has too many values");
      DataType result(DataType::Kind::Option,
                      infer_type(expr->children.front(), state, event, locals, types));
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::NameConstruct: {
      if (expr->children.size() != 1U ||
          expr->children.front()->kind != Expr::Kind::Literal ||
          !expr->children.front()->literal ||
          expr->children.front()->literal->kind() != Value::Kind::String) {
        throw Error("name constructor '" + expr->text + "' requires one static atom");
      }
      const auto definition = types.find(expr->text);
      if (definition == types.end() || definition->second.kind != TypeDefinition::Kind::Name) {
        throw Error("unknown name type '" + expr->text + "'");
      }
      DataType result(DataType::Kind::Named, expr->text);
      if (expr->type_argument) {
        result.elements = expr->type_argument->kind == DataType::Kind::Tuple
                              ? expr->type_argument->elements
                              : std::vector<DataType>{*expr->type_argument};
      }
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::SetInsert:
    case Expr::Kind::SetErase: {
      const DataType collection = infer_type(expr->left, state, event, locals, types);
      if (collection.kind != DataType::Kind::Set ||
          infer_type(expr->right, state, event, std::move(locals), types) != *collection.first) {
        throw Error("insert/erase item type must match finite set element type");
      }
      return collection;
    }
    case Expr::Kind::Comprehension: {
      if (expr->text == "set_union") {
        if (expr->children.empty()) throw Error("set union comprehension has no branches");
        std::optional<DataType> result;
        for (const ExprPtr& branch : expr->children) {
          const DataType branch_type = infer_type(branch, state, event, locals, types);
          if (branch_type.kind != DataType::Kind::Set) {
            throw Error("set union comprehension branch is not a set");
          }
          if (!result) result = branch_type;
          else if (*result != branch_type) {
            throw Error("set union comprehension branches have different element types");
          }
        }
        expr->resolved_type = *result;
        return *result;
      }
      TypeEnvironment scope = std::move(locals);
      for (const ComprehensionClause& clause : expr->clauses) {
        if (clause.kind == ComprehensionClause::Kind::Generator) {
          const DataType domain = infer_type(clause.expression, state, event, scope, types);
          DataType item;
          if (domain.kind == DataType::Kind::Set) {
            item = *domain.first;
          } else if (domain.kind == DataType::Kind::Relation) {
            item = domain.direct_relation_row
                       ? domain.elements.front()
                       : DataType(DataType::Kind::Tuple, domain.elements);
          } else {
            throw Error("comprehension generator needs a finite set or relation",
                        clause.line, clause.column);
          }
          scope.insert_or_assign(clause.binding, std::move(item));
        } else if (infer_type(clause.expression, state, event, scope, types).kind !=
                   DataType::Kind::Bool) {
          throw Error("comprehension filter must be bool", clause.line, clause.column);
        }
      }
      const DataType projection = infer_type(expr->left, state, event, scope, types);
      DataType result;
      if (expr->text == "set") {
        result = DataType(DataType::Kind::Set, projection);
      } else {
        std::vector<DataType> columns = projection.kind == DataType::Kind::Tuple
                                            ? projection.elements
                                            : std::vector<DataType>{projection};
        result = DataType(DataType::Kind::Relation, std::move(columns));
        result.direct_relation_row = projection.kind != DataType::Kind::Tuple;
      }
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::RecordConstruct: {
      const auto definition = types.find(expr->text);
      if (definition == types.end() || definition->second.kind != TypeDefinition::Kind::Record) {
        throw Error("unknown record constructor '" + expr->text + "'");
      }
      if (expr->names.size() != definition->second.fields.size()) {
        throw Error("record constructor '" + expr->text + "' has missing fields");
      }
      std::unordered_set<std::string> seen;
      for (std::size_t index = 0; index < expr->names.size(); ++index) {
        if (!seen.insert(expr->names[index]).second) throw Error("duplicate record field");
        const auto field = std::find_if(
            definition->second.fields.begin(), definition->second.fields.end(),
            [&](const TypeField& item) { return item.name == expr->names[index]; });
        if (field == definition->second.fields.end()) {
          throw Error("unknown field '" + expr->names[index] + "' in record '" + expr->text + "'");
        }
        if (expr->children[index]->kind == Expr::Kind::OptionLiteral &&
            expr->children[index]->children.empty()) {
          if (field->type.kind != DataType::Kind::Option) {
            throw Error("empty option [] requires an expected [T] type");
          }
          expr->children[index]->resolved_type = field->type;
        } else if (infer_type(expr->children[index], state, event, locals, types) != field->type) {
          throw Error("wrong value type for record field '" + field->name + "'");
        }
      }
      DataType result(DataType::Kind::Named, expr->text);
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::Construct: {
      if (active_functions != nullptr) {
        const auto function = active_functions->find(expr->text);
        if (function != active_functions->end()) {
          if (expr->type_argument || expr->children.size() != function->second.parameters.size()) {
            throw Error("function '" + expr->text + "' has the wrong arguments");
          }
          for (std::size_t index = 0; index < expr->children.size(); ++index) {
            if (infer_type(expr->children[index], state, event, locals, types) !=
                function->second.parameters[index].type) {
              throw Error("function '" + expr->text + "' argument has the wrong type");
            }
          }
          expr->resolved_type = function->second.result;
          return function->second.result;
        }
      }
      if (expr->text == "tuple") {
        if (expr->children.empty() || expr->type_argument) {
          throw Error("tuple(...) requires at least one value and no type argument");
        }
        std::vector<DataType> elements;
        elements.reserve(expr->children.size());
        for (const ExprPtr& child : expr->children) {
          elements.push_back(infer_type(child, state, event, locals, types));
        }
        DataType result(DataType::Kind::Tuple, std::move(elements));
        expr->resolved_type = result;
        return result;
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
      if (relation_operation || relation_property) {
        if (expr->type_argument) throw Error("relation operation cannot take a type argument");
        const auto argument_type = [&](std::size_t index) {
          if (index >= expr->children.size()) throw Error("relation operation has too few arguments");
          if (expr->children[index]->kind == Expr::Kind::Name &&
              active_relations != nullptr) {
            if (const auto relation = active_relations->find(expr->children[index]->text);
                relation != active_relations->end() && !relation->second.enumerable) {
              throw Error("relation algebra needs an enumerable relation; add finite generators");
            }
          }
          return infer_type(expr->children[index], state, event, locals, types);
        };
        const auto literal_index = [&](std::size_t index) {
          if (index >= expr->children.size() ||
              expr->children[index]->kind != Expr::Kind::Literal ||
              !expr->children[index]->literal ||
              expr->children[index]->literal->kind() != Value::Kind::Int ||
              expr->children[index]->literal->as_exact_int().is_negative() ||
              !expr->children[index]->literal->as_exact_int().fits_int64()) {
            throw Error("relation column index must be a non-negative int literal");
          }
          return static_cast<std::size_t>(expr->children[index]->literal->as_int());
        };
        const auto unary_domain_item = [&](std::size_t index) {
          const DataType domain = argument_type(index);
          if (domain.kind == DataType::Kind::Set) return *domain.first;
          if (domain.kind == DataType::Kind::Relation &&
              domain.elements.size() == 1U) {
            return domain.elements.front();
          }
          throw Error("relation domain must be a finite set or unary relation");
        };
        if (relation_property) {
          const DataType relation = argument_type(0);
          if (relation.kind != DataType::Kind::Relation) {
            throw Error(expr->text + " requires a relation");
          }
          const bool pair_property =
              expr->text == "subset" || expr->text == "disjoint";
          const bool domain_property =
              expr->text == "reflexive" || expr->text == "equivalence" ||
              expr->text == "partial_order" || expr->text == "total_order";
          const bool mapping_property =
              expr->text == "functional" || expr->text == "injective" ||
              expr->text == "left_total" || expr->text == "surjective" ||
              expr->text == "bijective";
          if (pair_property) {
            if (expr->children.size() != 2U || argument_type(1) != relation) {
              throw Error(expr->text + " requires two relations of the same type");
            }
          } else {
            if (relation.elements.size() != 2U ||
                (!mapping_property &&
                 relation.elements[0] != relation.elements[1])) {
              throw Error(expr->text + " requires a homogeneous binary relation");
            }
            if (expr->text == "left_total" || expr->text == "surjective") {
              const std::size_t column = expr->text == "left_total" ? 0U : 1U;
              if (expr->children.size() != 2U ||
                  unary_domain_item(1) != relation.elements[column]) {
                throw Error(expr->text +
                            " requires a matching finite carrier domain");
              }
            } else if (expr->text == "bijective") {
              if (expr->children.size() != 3U ||
                  unary_domain_item(1) != relation.elements[0] ||
                  unary_domain_item(2) != relation.elements[1]) {
                throw Error("bijective requires matching domain and codomain carriers");
              }
            } else if (domain_property) {
              if (expr->children.size() != 2U ||
                  unary_domain_item(1) != relation.elements[0]) {
                throw Error(expr->text +
                            " requires a matching finite carrier domain");
              }
            } else if (expr->children.size() != 1U) {
              throw Error(expr->text + " requires one relation argument");
            }
          }
          expr->resolved_type = bool_type();
          return bool_type();
        }
        DataType result;
        if (expr->text == "project") {
          const DataType relation = argument_type(0);
          if (relation.kind != DataType::Kind::Relation || expr->children.size() < 2U) {
            throw Error("project(relation, column...) requires a relation and columns");
          }
          std::set<std::size_t> seen;
          std::vector<DataType> projected;
          for (std::size_t index = 1; index < expr->children.size(); ++index) {
            const std::size_t column = literal_index(index);
            if (column >= relation.elements.size()) throw Error("project column is out of range");
            if (!seen.insert(column).second) throw Error("project repeats a column");
            projected.push_back(relation.elements[column]);
          }
          result = DataType(DataType::Kind::Relation, std::move(projected));
        } else if (expr->text == "domain" || expr->text == "range") {
          const DataType relation = argument_type(0);
          if (expr->children.size() != 1U ||
              relation.kind != DataType::Kind::Relation ||
              relation.elements.size() != 2U) {
            throw Error(expr->text + " requires one binary relation");
          }
          const std::size_t column = expr->text == "domain" ? 0U : 1U;
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{relation.elements[column]});
          result.direct_relation_row = true;
        } else if (expr->text == "identity") {
          if (expr->children.size() != 1U) {
            throw Error("identity requires one finite carrier domain");
          }
          const DataType item = unary_domain_item(0);
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{item, item});
        } else if (expr->text == "product") {
          const DataType left = argument_type(0);
          const DataType right = argument_type(1);
          if (expr->children.size() != 2U ||
              left.kind != DataType::Kind::Relation ||
              right.kind != DataType::Kind::Relation) {
            throw Error("product requires two relations");
          }
          std::vector<DataType> columns = left.elements;
          columns.insert(columns.end(), right.elements.begin(),
                         right.elements.end());
          if (columns.size() > relation_arity_limit) {
            throw Error("relation product exceeds arity limit");
          }
          result = DataType(DataType::Kind::Relation, std::move(columns));
        } else if (expr->text == "image" || expr->text == "preimage") {
          const DataType relation = argument_type(0);
          if (expr->children.size() != 2U ||
              relation.kind != DataType::Kind::Relation ||
              relation.elements.size() != 2U) {
            throw Error(expr->text + " requires a binary relation and domain");
          }
          const std::size_t input = expr->text == "image" ? 0U : 1U;
          const std::size_t output = expr->text == "image" ? 1U : 0U;
          if (unary_domain_item(1) != relation.elements[input]) {
            throw Error(expr->text + " domain has the wrong element type");
          }
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{relation.elements[output]});
          result.direct_relation_row = true;
        } else if (expr->text == "inverse") {
          const DataType relation = argument_type(0);
          if (expr->children.size() != 1U || relation.kind != DataType::Kind::Relation ||
              relation.elements.size() != 2U) {
            throw Error("inverse requires one binary relation");
          }
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{relation.elements[1], relation.elements[0]});
        } else if (expr->text == "closure" ||
                   expr->text == "reflexive_closure") {
          const DataType relation = argument_type(0);
          if (expr->children.size() != 1U || relation.kind != DataType::Kind::Relation ||
              relation.elements.size() != 2U ||
              relation.elements[0] != relation.elements[1]) {
            throw Error(expr->text +
                        " requires one homogeneous binary relation");
          }
          result = relation;
        } else if (expr->text == "compose") {
          const DataType left = argument_type(0);
          const DataType right = argument_type(1);
          if (expr->children.size() != 2U || left.kind != DataType::Kind::Relation ||
              right.kind != DataType::Kind::Relation || left.elements.size() != 2U ||
              right.elements.size() != 2U || left.elements[1] != right.elements[0]) {
            throw Error("compose requires compatible binary relations");
          }
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{left.elements[0], right.elements[1]});
        } else if (expr->text == "join") {
          if (expr->children.size() != 4U) {
            throw Error("join(left, leftColumn, right, rightColumn) needs four arguments");
          }
          const DataType left = argument_type(0);
          const std::size_t left_column = literal_index(1);
          const DataType right = argument_type(2);
          const std::size_t right_column = literal_index(3);
          if (left.kind != DataType::Kind::Relation || right.kind != DataType::Kind::Relation ||
              left_column >= left.elements.size() || right_column >= right.elements.size() ||
              left.elements[left_column] != right.elements[right_column]) {
            throw Error("join columns are out of range or have different types");
          }
          std::vector<DataType> joined = left.elements;
          joined.insert(joined.end(), right.elements.begin(), right.elements.end());
          result = DataType(DataType::Kind::Relation, std::move(joined));
        } else {
          const DataType left = argument_type(0);
          const DataType right = argument_type(1);
          if (expr->children.size() != 2U || left.kind != DataType::Kind::Relation ||
              left != right) {
            throw Error(expr->text + " requires two relations of the same type");
          }
          result = left;
        }
        expr->resolved_type = result;
        return result;
      }
      if (expr->text == "none") {
        if (!expr->children.empty() || !expr->type_argument) {
          throw Error("none<T>() requires one type argument and no value");
        }
        DataType result(DataType::Kind::Option, *expr->type_argument);
        expr->resolved_type = result;
        return result;
      }
      if (expr->text == "some") {
        if (expr->children.size() != 1U || expr->type_argument) {
          throw Error("some(value) takes exactly one value");
        }
        DataType result(DataType::Kind::Option,
                        infer_type(expr->children.front(), state, event, locals, types));
        expr->resolved_type = result;
        return result;
      }
      if (expr->text == "ok" || expr->text == "err") {
        if (expr->children.size() != 1U || !expr->type_argument) {
          throw Error(expr->text + "<T>(value) requires the opposite result type");
        }
        const DataType payload = infer_type(expr->children.front(), state, event, locals, types);
        DataType result = expr->text == "ok"
                              ? DataType(DataType::Kind::Result, payload, *expr->type_argument)
                              : DataType(DataType::Kind::Result, *expr->type_argument, payload);
        expr->resolved_type = result;
        return result;
      }
      if (const auto definition = types.find(expr->text);
          definition != types.end() && definition->second.kind == TypeDefinition::Kind::Newtype) {
        if (expr->children.size() != 1U || expr->type_argument ||
            infer_type(expr->children.front(), state, event, locals, types) !=
                *definition->second.underlying) {
          throw Error("newtype constructor '" + expr->text + "' has the wrong payload");
        }
        DataType result(DataType::Kind::Named, expr->text);
        expr->resolved_type = result;
        return result;
      }
      const std::size_t dot = expr->text.rfind('.');
      if (dot == std::string::npos) throw Error("unknown constructor '" + expr->text + "'");
      const std::string type_name = expr->text.substr(0, dot);
      const std::string constructor_name = expr->text.substr(dot + 1U);
      const auto definition = types.find(type_name);
      if (definition == types.end() || definition->second.kind != TypeDefinition::Kind::Variant) {
        throw Error("unknown variant type '" + type_name + "'");
      }
      const auto constructor = std::find_if(
          definition->second.constructors.begin(), definition->second.constructors.end(),
          [&](const VariantConstructor& item) { return item.name == constructor_name; });
      if (constructor == definition->second.constructors.end()) {
        throw Error("unknown constructor '" + expr->text + "'");
      }
      if (static_cast<bool>(constructor->payload) != (expr->children.size() == 1U) ||
          expr->children.size() > 1U || expr->type_argument) {
        throw Error("constructor '" + expr->text + "' has the wrong arity");
      }
      if (constructor->payload &&
          infer_type(expr->children.front(), state, event, locals, types) !=
              *constructor->payload) {
        throw Error("constructor '" + expr->text + "' has the wrong payload type");
      }
      DataType result(DataType::Kind::Named, type_name);
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::Match: {
      const DataType scrutinee = infer_type(expr->left, state, event, locals, types);
      std::map<std::string, std::optional<DataType>, std::less<>> constructors;
      if (scrutinee.kind == DataType::Kind::Option) {
        constructors.emplace("none", std::nullopt);
        constructors.emplace("some", *scrutinee.first);
      } else if (scrutinee.kind == DataType::Kind::Result) {
        constructors.emplace("ok", *scrutinee.first);
        constructors.emplace("err", *scrutinee.second);
      } else if (scrutinee.kind == DataType::Kind::Named) {
        const TypeDefinition& definition = types.at(scrutinee.name);
        if (definition.kind != TypeDefinition::Kind::Variant) {
          throw Error("match requires a variant, enum, option, or result");
        }
        for (const VariantConstructor& constructor : definition.constructors) {
          constructors.emplace(constructor.name, constructor.payload);
        }
      } else {
        throw Error("match requires a variant, enum, option, or result");
      }
      std::set<std::string, std::less<>> covered;
      bool wildcard = false;
      std::optional<DataType> result_type;
      for (std::size_t index = 0; index < expr->arms.size(); ++index) {
        const MatchArm& arm = expr->arms[index];
        TypeEnvironment arm_locals = locals;
        if (arm.wildcard) {
          if (wildcard || index + 1U != expr->arms.size()) {
            throw Error("match wildcard must be the unique final arm");
          }
          wildcard = true;
        } else {
          const std::size_t dot = arm.constructor.rfind('.');
          const std::string constructor_name =
              dot == std::string::npos ? arm.constructor : arm.constructor.substr(dot + 1U);
          if (dot != std::string::npos && scrutinee.kind == DataType::Kind::Named &&
              arm.constructor.substr(0, dot) != scrutinee.name) {
            throw Error("pattern constructor belongs to a different variant");
          }
          const auto constructor = constructors.find(constructor_name);
          if (constructor == constructors.end()) {
            throw Error("unknown pattern constructor '" + arm.constructor + "'");
          }
          if (!covered.insert(constructor_name).second) {
            throw Error("duplicate pattern constructor '" + constructor_name + "'");
          }
          if (constructor->second) {
            if (arm.binding.empty()) throw Error("payload pattern requires a binding");
            arm_locals.insert_or_assign(arm.binding, *constructor->second);
          } else if (!arm.binding.empty()) {
            throw Error("payload-free constructor cannot bind a value");
          }
        }
        const DataType arm_type = infer_type(arm.body, state, event, std::move(arm_locals), types);
        if (!result_type) result_type = arm_type;
        else if (*result_type != arm_type) throw Error("match arms have different result types");
      }
      if (!result_type) throw Error("match requires at least one arm");
      if (!wildcard && covered.size() != constructors.size()) {
        throw Error("non-exhaustive match expression");
      }
      expr->resolved_type = *result_type;
      return *result_type;
    }
  }
  throw Error("invalid expression");
}

DataType infer_type(const ExprPtr& expr, const TypeEnvironment& state,
                    const TypeEnvironment& event, TypeEnvironment locals,
                    const TypeRegistry& types) {
  try {
    return infer_type_impl(expr, state, event, std::move(locals), types);
  } catch (const Error& error) {
    if (error.line() == 0 && expr && expr->line != 0) {
      throw Error(error.what(), expr->line, expr->column);
    }
    throw;
  }
}

void verify_action(const std::shared_ptr<ActionExpr>& action,
                   const TypeEnvironment& state,
                   const TypeEnvironment& event,
                   const TypeEnvironment& locals,
                   std::unordered_set<std::string>& labels,
                   const TypeRegistry& types,
                   const ActionPortRegistry& ports,
                   const DoRegistry& dos,
                   std::string label_prefix = {},
                   std::string inherited_context = {},
                   bool fixed_context = false,
                   std::set<std::string, std::less<>> expansion = {}) {
  if (!action) return;
  if (action->kind == ActionExpr::Kind::DoCall) {
    const auto found = dos.find(action->function);
    if (found == dos.end()) {
      throw Error("action invokes unknown named do '" + action->function + "'");
    }
    const DoDeclaration& declaration = found->second;
    if (declaration.parameters.size() != action->arguments.size()) {
      throw Error("arguments do not match named do '" + action->function + "'");
    }
    for (std::size_t index = 0; index < action->arguments.size(); ++index) {
      if (infer_type(action->arguments[index], state, event, locals, types) !=
          declaration.parameters[index].type) {
        throw Error("arguments do not match named do '" + action->function + "'");
      }
    }
    if (!expansion.insert(declaration.name).second) {
      throw Error("recursive named do cycle contains '" + declaration.name + "'");
    }
    TypeEnvironment parameters;
    for (const Parameter& parameter : declaration.parameters) {
      parameters.emplace(parameter.name, parameter.type);
    }
    const std::string invocation = action->label.empty()
        ? declaration.name : action->label;
    const std::string prefix = label_prefix.empty()
        ? invocation : label_prefix + "." + invocation;
    verify_action(declaration.body, {}, {}, parameters, labels, types, ports, dos,
                  prefix, declaration.context,
                  declaration.contract.context == EffectContextPolicy::Fixed,
                  std::move(expansion));
    return;
  }
  if (action->kind != ActionExpr::Kind::Call) {
    for (const auto& child : action->children) {
      verify_action(child, state, event, locals, labels, types, ports, dos,
                    label_prefix, inherited_context, fixed_context, expansion);
    }
    return;
  }
  const std::string label = label_prefix.empty()
      ? action->label : label_prefix + "." + action->label;
  if (!labels.insert(label).second) {
    throw Error("duplicate action label '" + label + "'");
  }
  if (!ports.empty()) {
    const auto found = ports.find(action->function);
    if (found == ports.end()) {
      throw Error("action calls undeclared typed port '" + action->function + "'");
    }
    if (found->second.size() != action->arguments.size()) {
      throw Error("action arguments do not match typed port '" + action->function + "'");
    }
    for (std::size_t index = 0; index < action->arguments.size(); ++index) {
      const ExprPtr& argument = action->arguments[index];
      const DataType& expected = found->second[index];
      if (argument->kind == Expr::Kind::OptionLiteral && argument->children.empty()) {
        if (expected.kind != DataType::Kind::Option) {
          throw Error("empty option [] requires an expected [T] type");
        }
        argument->resolved_type = expected;
      } else if (infer_type(argument, state, event, locals, types) != expected) {
        throw Error("action arguments do not match typed port '" + action->function + "'");
      }
    }
  } else {
    for (const ExprPtr& argument : action->arguments) {
      (void)infer_type(argument, state, event, locals, types);
    }
  }
  const std::string& context = action->context.empty()
      ? inherited_context : action->context;
  if (fixed_context && !action->context.empty() &&
      action->context != inherited_context) {
    throw Error("fixed named do context cannot be overridden by a port call");
  }
  if (const auto parameter = event.find(context);
      parameter != event.end() && parameter->second.kind != DataType::Kind::String) {
    throw Error("action context event field must be string");
  }
  if (const auto parameter = locals.find(context);
      parameter != locals.end() && parameter->second.kind != DataType::Kind::String) {
    throw Error("action context parameter must be string");
  }
  if (context.starts_with("before.")) {
    const std::string field = context.substr(context.find('.') + 1);
    const auto found = state.find(field);
    if (found == state.end()) throw Error("unknown context field '" + field + "'");
    if (found->second.kind != DataType::Kind::String) {
      throw Error("action context field must be string");
    }
  }
}

TypeEnvironment lexical_context_types(const TypeEnvironment& state,
                                      std::string_view context,
                                      std::size_t line,
                                      std::size_t column);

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

TypeEnvironment lexical_context_types(const TypeEnvironment& state,
                                      std::string_view context,
                                      std::size_t line,
                                      std::size_t column) {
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
      throw Error("context @" + std::string(context) +
                      " has ambiguous field '" + local + "'",
                  line, column);
    }
  }
  if (!found_context) {
    throw Error("unknown relation context @" + std::string(context), line, column);
  }
  return result;
}

void verify_temporal_expression(const TemporalExprPtr& expression,
                                const TypeEnvironment& state,
                                const TypeRegistry& types) {
  if (!expression) throw Error("missing temporal expression");
  if (expression->kind == TemporalExpr::Kind::Atom) {
    if (!expression->atom ||
        infer_type(expression->atom, state, {}, {}, types).kind !=
            DataType::Kind::Bool) {
      throw Error("temporal atom must be bool", expression->line,
                  expression->column);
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
      throw Error("binary temporal operator is missing an operand",
                  expression->line, expression->column);
    }
    verify_temporal_expression(expression->right, state, types);
  }
  if (expression->kind == TemporalExpr::Kind::TraceRelationMatch &&
      expression->relation != "happens_before") {
    throw Error("unknown trace relation '" + expression->relation + "'",
                expression->line, expression->column);
  }
}

std::string state_key(std::string_view context, std::string_view field) {
  return context.empty() ? std::string(field)
                         : std::string(context) + "." + std::string(field);
}

std::map<std::string, Value, std::less<>> local_state_values(
    const std::map<std::string, Value, std::less<>>& values,
    std::string_view context, const State& state) {
  std::map<std::string, Value, std::less<>> result;
  for (const Field& field : state.fields) {
    auto found = values.find(state_key(context, field.name));
    if (found == values.end()) found = values.find(field.name);
    if (found == values.end()) {
      throw Error("missing field '" + state_key(context, field.name) + "'");
    }
    result.emplace(field.name, found->second);
  }
  return result;
}

std::string binding_set_text(const std::vector<StateBinding>& bindings) {
  std::string result = "{";
  for (std::size_t index = 0; index < bindings.size(); ++index) {
    if (index != 0) result += ", ";
    result += bindings[index].state;
    if (!bindings[index].context.empty()) result += "@" + bindings[index].context;
  }
  result += "}";
  return result;
}

std::string target_set_text(const std::vector<TransitionTarget>& targets) {
  std::vector<StateBinding> bindings;
  bindings.reserve(targets.size());
  for (const TransitionTarget& target : targets) bindings.push_back(target.binding);
  return binding_set_text(bindings);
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

void inspect_function_body(const ExprPtr& expr, const FunctionRegistry& functions,
                           const RelationRegistry& relations,
                           std::set<std::string, std::less<>>& calls) {
  if (!expr) return;
  if (expr->kind == Expr::Kind::Name &&
      (expr->text == "round" || expr->text.starts_with("before."))) {
    throw Error("pure function cannot observe automaton state or logical round",
                expr->line, expr->column);
  }
  if (expr->kind == Expr::Kind::Construct && functions.contains(expr->text)) {
    calls.insert(expr->text);
  }
  if (expr->kind == Expr::Kind::Name && relations.contains(expr->text)) {
    throw Error("pure function cannot capture named RelationPlan '" + expr->text +
                    "'; pass a finite RelationValue parameter",
                expr->line, expr->column);
  }
  inspect_function_body(expr->left, functions, relations, calls);
  inspect_function_body(expr->right, functions, relations, calls);
  inspect_function_body(expr->third, functions, relations, calls);
  for (const ExprPtr& child : expr->children) {
    inspect_function_body(child, functions, relations, calls);
  }
  for (const MatchArm& arm : expr->arms) {
    inspect_function_body(arm.body, functions, relations, calls);
  }
  for (const ComprehensionClause& clause : expr->clauses) {
    inspect_function_body(clause.expression, functions, relations, calls);
  }
}

void verify_program(Program::Impl& program) {
  if (program.states.empty()) throw Error("program must define at least one state");
  FunctionScope function_scope(program.functions, &program.relations, &program.types);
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
  const std::function<void(const ExprPtr&, std::set<std::string, std::less<>>&)> collect_relations =
      [&](const ExprPtr& expression, std::set<std::string, std::less<>>& found) {
        if (!expression) return;
        if (expression->kind == Expr::Kind::Name &&
            program.relations.contains(expression->text)) {
          found.insert(expression->text);
        }
        collect_relations(expression->left, found);
        collect_relations(expression->right, found);
        collect_relations(expression->third, found);
        for (const ExprPtr& child : expression->children) collect_relations(child, found);
        for (const MatchArm& arm : expression->arms) collect_relations(arm.body, found);
        for (const ComprehensionClause& clause : expression->clauses) {
          collect_relations(clause.expression, found);
        }
      };
  for (const auto& [name, relation] : program.relations) {
    if (program.types.contains(name) || reserved_functions.contains(name) ||
        program.functions.contains(name)) {
      throw Error("relation name '" + name + "' conflicts with a type, function, or builtin",
                  relation.line, relation.column);
    }
    const TypeEnvironment scoped_relation_state = lexical_context_types(
        relation_state_types, relation.context, relation.line, relation.column);
    if (relation.derived_expression) {
      collect_relations(relation.derived_expression, relation_graph[name]);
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
      collect_relations(clause.expression, relation_graph[name]);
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
  std::function<void(const std::string&)> reject_relation_cycle =
      [&](const std::string& name) {
        if (relation_visiting.contains(name)) {
          throw Error("recursive relation rule cycle contains '" + name +
                      "'; use closure/compose for finite recursion");
        }
        if (relation_visited.contains(name)) return;
        relation_visiting.insert(name);
        for (const std::string& dependency : relation_graph[name]) {
          reject_relation_cycle(dependency);
        }
        relation_visiting.erase(name);
        relation_visited.insert(name);
      };
  for (const auto& [name, relation] : program.relations) {
    static_cast<void>(relation);
    reject_relation_cycle(name);
  }
  {
    FunctionScope relation_dep_scope(program.functions, &program.relations,
                                     &program.types);
    const auto expr_uses_round_or_before = [&](const auto& self,
                                               const ExprPtr& expr) -> bool {
      if (!expr) return false;
      if (expr->kind == Expr::Kind::Name &&
          (expr->text == "round" || expr->text.starts_with("before."))) {
        return true;
      }
      if (self(self, expr->left) || self(self, expr->right) ||
          self(self, expr->third)) {
        return true;
      }
      for (const ExprPtr& child : expr->children) {
        if (self(self, child)) return true;
      }
      for (const MatchArm& arm : expr->arms) {
        if (self(self, arm.body)) return true;
      }
      for (const ComprehensionClause& clause : expr->clauses) {
        if (self(self, clause.expression)) return true;
      }
      return false;
    };
    std::set<std::string, std::less<>> uncacheable_relations;
    for (const auto& [name, relation] : program.relations) {
      bool uses_temporal_env = false;
      if (relation.derived_expression) {
        uses_temporal_env =
            expr_uses_round_or_before(expr_uses_round_or_before,
                                      relation.derived_expression);
      } else {
        for (const ComprehensionClause& clause : relation.clauses) {
          if (expr_uses_round_or_before(expr_uses_round_or_before,
                                        clause.expression)) {
            uses_temporal_env = true;
            break;
          }
        }
      }
      if (uses_temporal_env) uncacheable_relations.insert(name);
    }
    bool propagated = true;
    while (propagated) {
      propagated = false;
      for (const auto& [name, deps] : relation_graph) {
        if (uncacheable_relations.contains(name)) continue;
        for (const std::string& dep : deps) {
          if (uncacheable_relations.contains(dep)) {
            uncacheable_relations.insert(name);
            propagated = true;
            break;
          }
        }
      }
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
    inspect_function_body(function.body, program.functions, program.relations,
                          call_graph[name]);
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
  std::unordered_set<std::string> names;
  ActionPortRegistry action_ports;
  for (const ActionPortDeclaration& port : program.action_ports) {
    if (!action_ports.emplace(port.name, port.parameters).second) {
      throw Error("duplicate typed action port '" + port.name + "'", port.line, port.column);
    }
  }
  for (const auto& [name, declaration] : program.dos) {
    if (program.types.contains(name) || program.functions.contains(name) ||
        program.relations.contains(name) || action_ports.contains(name)) {
      throw Error("do name '" + name + "' conflicts with another declaration",
                  declaration.line, declaration.column);
    }
    TypeEnvironment parameters;
    for (const Parameter& parameter : declaration.parameters) {
      if (!parameters.emplace(parameter.name, parameter.type).second) {
        throw Error("duplicate do parameter '" + parameter.name + "'",
                    parameter.line, parameter.column);
      }
    }
    std::function<void(const std::shared_ptr<ActionExpr>&)> reject_nested_do =
        [&](const std::shared_ptr<ActionExpr>& action) {
          if (!action) return;
          if (action->kind == ActionExpr::Kind::DoCall) {
            throw Error("named do body cannot invoke another named do; compose "
                        "them at the transition boundary",
                        declaration.line, declaration.column);
          }
          for (const ExprPtr& argument : action->arguments) {
            std::set<std::string, std::less<>> calls;
            inspect_function_body(argument, program.functions,
                                  program.relations, calls);
          }
          for (const auto& child : action->children) reject_nested_do(child);
        };
    reject_nested_do(declaration.body);
    if (declaration.contract.context == EffectContextPolicy::Fixed &&
        declaration.context.empty()) {
      throw Error("fixed do contract requires an explicit @ context",
                  declaration.line, declaration.column);
    }
    if (declaration.contract.result == EffectResultPolicy::Nondeterministic &&
        declaration.contract.replay != EffectReplayPolicy::Reinject) {
      throw Error("nondeterministic do result requires replay=reinject",
                  declaration.line, declaration.column);
    }
    if (declaration.contract.replay == EffectReplayPolicy::Reinject &&
        declaration.contract.result != EffectResultPolicy::Nondeterministic) {
      throw Error("replay=reinject is reserved for nondeterministic typed results",
                  declaration.line, declaration.column);
    }
    if ((declaration.contract.retry == EffectRetryPolicy::Safe ||
         declaration.contract.delivery == EffectDeliveryPolicy::AtLeastOnce) &&
        !declaration.contract.idempotency_key) {
      throw Error("retry=safe and delivery=at_least_once require idempotent_by",
                  declaration.line, declaration.column);
    }
    const auto verify_key = [&](const ExprPtr& key) {
      if (!key) return;
      std::set<std::string, std::less<>> calls;
      inspect_function_body(key, program.functions, program.relations, calls);
      (void)infer_type(key, {}, {}, parameters, program.types);
    };
    verify_key(declaration.contract.idempotency_key);
    verify_key(declaration.contract.consistency_key);
    verify_key(declaration.contract.ordering_key);
    std::unordered_set<std::string> labels;
    verify_action(declaration.body, {}, {}, parameters, labels, program.types,
                  action_ports, program.dos, declaration.name,
                  declaration.context,
                  declaration.contract.context == EffectContextPolicy::Fixed,
                  {declaration.name});
  }
  std::map<std::string, std::size_t, std::less<>> states_per_context;
  std::map<std::string, std::size_t, std::less<>> initials_per_context;
  for (const State& state : program.states) {
    if (!names.insert(state.name).second) {
      throw Error("duplicate state '" + state.name + "'", state.line, state.column);
    }
    ++states_per_context[state.context];
    initials_per_context[state.context] += state.initial ? 1U : 0U;
    std::unordered_set<std::string> fields;
    for (const Field& field : state.fields) {
      if (!fields.insert(field.name).second) {
        throw Error("duplicate field '" + field.name + "' in state '" + state.name + "'",
                    field.line, field.column);
      }
    }
  }
  for (const auto& [context, count] : states_per_context) {
    static_cast<void>(count);
    if (initials_per_context[context] != 1U) {
      throw Error("context '" + context + "' must have exactly one initial state",
                  program.states.front().line, program.states.front().column);
    }
  }
  program.context_index.clear();
  program.context_names.clear();
  for (const auto& [context, count] : states_per_context) {
    static_cast<void>(count);
    const ContextId id = program.context_names.size();
    program.context_index.emplace(context, id);
    program.context_names.push_back(context);
  }
  program.state_index.clear();
  program.state_positions_by_id.clear();
  for (const State& state : program.states) {
    program.state_index.emplace(state.name, invalid_dense_id);
  }
  StateId next_state_id = 0;
  for (auto& [name, id] : program.state_index) {
    static_cast<void>(name);
    id = next_state_id++;
  }
  program.state_positions_by_id.resize(program.states.size());
  for (std::size_t position = 0; position < program.states.size(); ++position) {
    State& state = program.states[position];
    state.context_id = program.context_index.at(state.context);
    state.state_id = program.state_index.at(state.name);
    program.state_positions_by_id[state.state_id] = position;
  }
  program.state_alias_index.clear();
  for (const State& state : program.states) {
    for (const std::string& alias : state.aliases) {
      if (program.state_index.contains(alias) ||
          !program.state_alias_index.emplace(alias, state.state_id).second) {
        throw Error("structural state alias is duplicated: '" + alias + "'",
                    state.line, state.column);
      }
    }
  }
  program.raw_key_map = RawKeyMap{};
  for (const std::string& context : program.context_names) {
    static_cast<void>(program.raw_key_map.add(RawSlotKind::Control, context));
  }
  std::set<std::string, std::less<>> raw_value_paths;
  for (const State& state : program.states) {
    for (const Field& field : state.fields) {
      raw_value_paths.insert(state_key(state.context, field.name));
    }
  }
  for (const std::string& path : raw_value_paths) {
    static_cast<void>(program.raw_key_map.add(RawSlotKind::Value, path));
  }
  for (auto& [name, procedure] : program.procedures) {
    static_cast<void>(name);
    std::set<std::string, std::less<>> contexts;
    for (StateBinding& binding : procedure.initial_states) {
      const State& state = find_state(program, binding.state);
      if (binding.context.empty()) binding.context = state.context;
      binding.context_id = state.context_id;
      binding.state_id = state.state_id;
      if (binding.context != state.context) {
        throw Error("procedure initial state '" + state.name + "' belongs to @" +
                        state.context + ", not @" + binding.context,
                    binding.line, binding.column);
      }
      if (!contexts.insert(binding.context).second) {
        throw Error("procedure initial combination repeats @" + binding.context,
                    binding.line, binding.column);
      }
    }
  }

  for (auto& [name, relation] : program.state_relation_templates) {
    if (program.types.contains(name) || program.functions.contains(name) ||
        program.relations.contains(name)) {
      throw Error("state relation name '" + name +
                      "' conflicts with a type, function, or value relation",
                  relation.line, relation.column);
    }
    if (!relation.context.empty() &&
        !program.context_index.contains(relation.context)) {
      throw Error("unknown relation context @" + relation.context,
                  relation.line, relation.column);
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
          throw Error("state '" + source.name + "' belongs to @" +
                          source.context + ", not @" + binding.context,
                      binding.line, binding.column);
        }
        if (!source_contexts.insert(binding.context).second) {
          throw Error("state relation source repeats context @" + binding.context,
                      binding.line, binding.column);
        }
        for (const Field& field : source.fields) {
          source_types.emplace(state_key(binding.context, field.name), field.type);
          if (route.pattern.size() == 1U) {
            source_types.emplace(field.name, field.type);
          }
        }
      }
      const TypeEnvironment scoped = lexical_context_types(
          source_types, route.lexical_context, relation.line, relation.column);
      if (infer_type(route.condition, scoped, {}, {}, program.types).kind !=
          DataType::Kind::Bool) {
        throw Error("where clause in state relation '" + name + "' must be bool",
                    relation.line, relation.column);
      }
    }
  }

  names.clear();
  std::map<std::string, std::vector<Parameter>, std::less<>> event_schemas;
  for (Transition& transition : program.transitions) {
    if (!names.insert(transition.name).second) {
      throw Error("duplicate transition '" + transition.name + "'", transition.line,
                  transition.column);
    }
    if (transition.from.empty() || transition.to.empty()) {
      throw Error("transition '" + transition.name + "' needs from and to", transition.line,
                  transition.column);
    }
    // Expand source-side wildcard patterns to a finite, statically known set
    // of executable alternatives. Target patterns remain forbidden.
    std::vector<TransitionAlternative> raw_routes;
    raw_routes.push_back(TransitionAlternative{transition.case_name,
                                               transition.from, transition.to,
                                               transition.condition, transition.action,
                                               transition.obligation, {}, {},
                                               transition.route_context,
                                               transition.relation_constraints});
    raw_routes.insert(raw_routes.end(), transition.alternatives.begin(),
                      transition.alternatives.end());
    std::map<std::string, std::pair<std::size_t, std::size_t>, std::less<>> case_names;
    for (const TransitionAlternative& route : raw_routes) {
      if (!route.name.empty()) {
        const auto location = std::pair{route.from.front().line, route.from.front().column};
        const auto [found, inserted] = case_names.emplace(route.name, location);
        if (!inserted && found->second != location) {
          throw Error("duplicate case name '" + transition.name + "." + route.name + "'",
                      transition.line, transition.column);
        }
      }
    }
    std::vector<TransitionAlternative> expanded_routes;
    for (const TransitionAlternative& raw : raw_routes) {
      TransitionAlternative recursive = raw;
      const auto normalize_structural_aliases =
          [&](std::vector<StateBinding>& bindings) {
            std::vector<StateBinding> normalized;
            for (StateBinding binding : bindings) {
              if (binding.state != "_") {
                binding.state = find_state(program, binding.state).name;
              }
              if (std::none_of(normalized.begin(), normalized.end(),
                               [&](const StateBinding& item) {
                                 return item.state == binding.state &&
                                     item.context == binding.context;
                               })) {
                normalized.push_back(std::move(binding));
              }
            }
            bindings = std::move(normalized);
          };
      normalize_structural_aliases(recursive.from);
      {
        std::vector<TransitionTarget> normalized;
        for (TransitionTarget target : recursive.to) {
          target.binding.state =
              find_state(program, target.binding.state).name;
          const auto existing = std::find_if(
              normalized.begin(), normalized.end(),
              [&](const TransitionTarget& item) {
                return item.binding.state == target.binding.state &&
                    item.binding.context == target.binding.context;
              });
          if (existing == normalized.end()) {
            normalized.push_back(std::move(target));
          } else {
            existing->assignments.insert(
                existing->assignments.end(),
                std::make_move_iterator(target.assignments.begin()),
                std::make_move_iterator(target.assignments.end()));
          }
        }
        recursive.to = std::move(normalized);
      }
      const auto expand_source_ancestors = [&](std::vector<StateBinding>& bindings) {
        std::vector<StateBinding> expanded;
        for (const StateBinding& binding : bindings) {
          if (binding.state != "_") {
            const State& state = find_state(program, binding.state);
            for (const std::string& ancestor : state.ancestors) {
              if (std::none_of(bindings.begin(), bindings.end(),
                               [&](const StateBinding& item) {
                                 return item.state == ancestor;
                               }) &&
                  std::none_of(expanded.begin(), expanded.end(),
                               [&](const StateBinding& item) {
                                 return item.state == ancestor;
                               })) {
                expanded.push_back(StateBinding{ancestor, {}, binding.line, binding.column});
              }
            }
          }
          expanded.push_back(binding);
        }
        bindings = std::move(expanded);
      };
      expand_source_ancestors(recursive.from);
      std::vector<TransitionTarget> recursive_targets;
      for (const TransitionTarget& target : recursive.to) {
        const State& state = find_state(program, target.binding.state);
        for (const std::string& ancestor : state.ancestors) {
          if (std::none_of(recursive.to.begin(), recursive.to.end(),
                           [&](const TransitionTarget& item) {
                             return item.binding.state == ancestor;
                           }) &&
              std::none_of(recursive_targets.begin(), recursive_targets.end(),
                           [&](const TransitionTarget& item) {
                             return item.binding.state == ancestor;
                           })) {
            recursive_targets.push_back(TransitionTarget{
                StateBinding{ancestor, {}, target.binding.line,
                             target.binding.column}, {}});
          }
        }
        recursive_targets.push_back(target);
      }
      recursive.to = std::move(recursive_targets);
      std::vector<std::vector<StateBinding>> sources(1);
      for (const StateBinding& binding : recursive.from) {
        std::vector<StateBinding> choices;
        if (binding.state != "_") {
          choices.push_back(binding);
        } else {
          if (binding.context.empty()) {
            throw Error("wildcard state pattern requires an explicit @ context",
                        binding.line, binding.column);
          }
          for (const State& state : program.states) {
            if (state.context == binding.context) {
              choices.push_back(StateBinding{state.name, binding.context,
                                             binding.line, binding.column});
            }
          }
        }
        std::vector<std::vector<StateBinding>> next;
        for (const auto& source : sources) {
          for (const StateBinding& choice : choices) {
            auto item = source;
            item.push_back(choice);
            next.push_back(std::move(item));
          }
        }
        sources = std::move(next);
      }
      for (auto& source : sources) {
        expanded_routes.push_back(TransitionAlternative{
            recursive.name, std::move(source), recursive.to,
            recursive.condition, recursive.action,
            recursive.obligation, {}, {}, recursive.lexical_context,
            recursive.relation_constraints});
      }
    }
    transition.from = std::move(expanded_routes.front().from);
    transition.to = std::move(expanded_routes.front().to);
    transition.case_name = std::move(expanded_routes.front().name);
    transition.condition = std::move(expanded_routes.front().condition);
    transition.action = std::move(expanded_routes.front().action);
    transition.obligation = std::move(expanded_routes.front().obligation);
    transition.route_context = std::move(expanded_routes.front().lexical_context);
    transition.relation_constraints =
        std::move(expanded_routes.front().relation_constraints);
    transition.alternatives.assign(
        std::make_move_iterator(expanded_routes.begin() + 1),
        std::make_move_iterator(expanded_routes.end()));
    struct RouteRef {
      std::vector<StateBinding>* sources;
      std::vector<TransitionTarget>* targets;
      ExprPtr* condition;
      std::shared_ptr<ActionExpr>* action;
      TemporalExprPtr* obligation;
      std::set<std::string, std::less<>>* reads;
      std::set<std::string, std::less<>>* writes;
      std::string* lexical_context;
      std::vector<RelationConstraint>* relation_constraints;
    };
    std::vector<RouteRef> routes;
    routes.push_back(RouteRef{&transition.from, &transition.to,
                              &transition.condition, &transition.action,
                              &transition.obligation,
                              &transition.reads, &transition.writes,
                              &transition.route_context,
                              &transition.relation_constraints});
    for (TransitionAlternative& alternative : transition.alternatives) {
      routes.push_back(RouteRef{&alternative.from, &alternative.to,
                                &alternative.condition, &alternative.action,
                                &alternative.obligation,
                                &alternative.reads, &alternative.writes,
                                &alternative.lexical_context,
                                &alternative.relation_constraints});
    }
    const bool legacy_single = std::all_of(
        routes.begin(), routes.end(), [&](const auto& route) {
          return route.sources->size() == 1U && route.targets->size() == 1U;
        });
    TypeEnvironment state_types;
    for (RouteRef& route : routes) {
      auto* sources = route.sources;
      auto* targets = route.targets;
      std::set<std::string, std::less<>> source_contexts;
      for (StateBinding& binding : *sources) {
        const State& source = find_state(program, binding.state);
        if (binding.context.empty()) binding.context = source.context;
        binding.context_id = source.context_id;
        binding.state_id = source.state_id;
        if (binding.context != source.context) {
          throw Error("state '" + source.name + "' belongs to @" + source.context +
                          ", not @" + binding.context,
                      binding.line, binding.column);
        }
        if (!source_contexts.insert(binding.context).second) {
          throw Error("transition source repeats context @" + binding.context,
                      binding.line, binding.column);
        }
        for (const Field& field : source.fields) {
          const std::string key = state_key(binding.context, field.name);
          const auto [found, inserted] = state_types.emplace(key, field.type);
          if (!inserted && found->second != field.type) {
            throw Error("alternative states disagree on field type '" + key + "'");
          }
          if (legacy_single) state_types.emplace(field.name, field.type);
        }
      }
      std::set<std::string, std::less<>> target_contexts;
      for (TransitionTarget& target : *targets) {
        const State& state = find_state(program, target.binding.state);
        if (target.binding.context.empty()) target.binding.context = state.context;
        target.binding.context_id = state.context_id;
        target.binding.state_id = state.state_id;
        if (target.binding.context != state.context) {
          throw Error("state '" + state.name + "' belongs to @" + state.context +
                          ", not @" + target.binding.context,
                      target.binding.line, target.binding.column);
        }
        if (!target_contexts.insert(target.binding.context).second) {
          throw Error("transition target repeats context @" + target.binding.context,
                      target.binding.line, target.binding.column);
        }
      }
    }
    std::unordered_set<std::string> parameters;
    TypeEnvironment event_types;
    for (const Parameter& parameter : transition.parameters) {
      if (!parameters.insert(parameter.name).second) {
        throw Error("duplicate event parameter '" + parameter.name + "'", parameter.line,
                    parameter.column);
      }
      event_types.emplace(parameter.name, parameter.type);
    }
    const auto [schema, inserted] = event_schemas.emplace(transition.event, transition.parameters);
    if (!inserted) {
      const auto& previous = schema->second;
      if (previous.size() != transition.parameters.size()) {
        throw Error("event '" + transition.event + "' has inconsistent schemas",
                    transition.line, transition.column);
      }
      for (std::size_t index = 0; index < previous.size(); ++index) {
        if (previous[index].name != transition.parameters[index].name ||
            previous[index].type != transition.parameters[index].type) {
          throw Error("event '" + transition.event + "' has inconsistent schemas",
                      transition.line, transition.column);
        }
      }
    }
    const auto route_state_types = [&](const RouteRef& route) {
      TypeEnvironment result;
      for (const StateBinding& binding : *route.sources) {
        const State& source = find_state(program, binding.state);
        for (const Field& field : source.fields) {
          result.emplace(state_key(binding.context, field.name), field.type);
          if (legacy_single) result.emplace(field.name, field.type);
        }
      }
      return lexical_context_types(result, *route.lexical_context,
                                   transition.line, transition.column);
    };
    for (RouteRef& route : routes) {
      for (RelationConstraint& constraint : *route.relation_constraints) {
        TypeEnvironment constraint_types;
        for (StateBinding& binding : constraint.pattern) {
          const State& source = find_state(program, binding.state);
          if (binding.context.empty()) binding.context = source.context;
          binding.context_id = source.context_id;
          binding.state_id = source.state_id;
          for (const Field& field : source.fields) {
            constraint_types.emplace(state_key(binding.context, field.name),
                                     field.type);
            if (constraint.pattern.size() == 1U) {
              constraint_types.emplace(field.name, field.type);
            }
          }
        }
        const TypeEnvironment scoped = lexical_context_types(
            constraint_types, constraint.lexical_context, transition.line,
            transition.column);
        if (infer_type(constraint.condition, scoped, event_types, {},
                       program.types).kind != DataType::Kind::Bool) {
          throw Error("relation template predicate must be bool",
                      transition.line, transition.column);
        }
        collect_reads(constraint.condition, scoped, {}, constraint.reads);
        if (!constraint.lexical_context.empty()) {
          std::set<std::string, std::less<>> qualified;
          for (const std::string& read : constraint.reads) {
            const std::string scoped_name =
                state_key(constraint.lexical_context, read);
            qualified.insert(scoped.contains(scoped_name) ? scoped_name : read);
          }
          constraint.reads = std::move(qualified);
        }
        route.reads->insert(constraint.reads.begin(), constraint.reads.end());
      }
    }
    TypeEnvironment optimization_types;
    if (transition.optimized_score) {
      bool scope_found = false;
      for (const State& state : program.states) {
        if (state.context != transition.optimization_scope) continue;
        scope_found = true;
        for (const Field& field : state.fields) {
          const std::string qualified =
              state_key(transition.optimization_scope, field.name);
          const auto [qualified_type, inserted] =
              optimization_types.emplace(qualified, field.type);
          if (!inserted && qualified_type->second != field.type) {
            throw Error("states in optimization scope @" +
                            transition.optimization_scope +
                            " disagree on field type '" + field.name + "'",
                        transition.line, transition.column);
          }
          const auto [local_type, local_inserted] =
              optimization_types.emplace(field.name, field.type);
          if (!local_inserted && local_type->second != field.type) {
            throw Error("states in optimization scope @" +
                            transition.optimization_scope +
                            " disagree on field type '" + field.name + "'",
                        transition.line, transition.column);
          }
        }
      }
      if (!scope_found) {
        throw Error("transition optimization references unknown scope @" +
                        transition.optimization_scope,
                    transition.line, transition.column);
      }
      const DataType score_type = infer_type(
          transition.optimized_score, optimization_types, event_types, {}, program.types);
      if (score_type.kind != DataType::Kind::Int &&
          score_type.kind != DataType::Kind::Rational) {
        throw Error("optimized_score in transition '" + transition.name +
                        "' must be int or rational",
                    transition.optimized_score->line,
                    transition.optimized_score->column);
      }
    } else if (!transition.optimization_scope.empty()) {
      throw Error("transition @ scope requires optimized_score",
                  transition.line, transition.column);
    }
    for (const RouteRef& route : routes) {
      const TypeEnvironment local_types = route_state_types(route);
      if (infer_type(*route.condition, local_types, event_types, {}, program.types).kind !=
          DataType::Kind::Bool) {
        throw Error("where clause in transition '" + transition.name + "' must be bool",
                    (*route.condition)->line, (*route.condition)->column);
      }
      if (*route.obligation) {
        TypeEnvironment obligation_types = local_types;
        for (const TransitionTarget& target : *route.targets) {
          const State& target_state = find_state(program, target.binding.state);
          for (const Field& field : target_state.fields) {
            const std::string qualified =
                state_key(target.binding.context, field.name);
            const auto [found, inserted] =
                obligation_types.emplace(qualified, field.type);
            if (!inserted && found->second != field.type) {
              throw Error("transition ensure sees incompatible field type '" +
                              qualified + "'",
                          transition.line, transition.column);
            }
            if (legacy_single) obligation_types.emplace(field.name, field.type);
          }
        }
        verify_temporal_expression(*route.obligation, obligation_types,
                                   program.types);
      }
    }
    for (const RouteRef& route : routes) {
      const TypeEnvironment local_types = route_state_types(route);
      for (const TransitionTarget& target : *route.targets) {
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
          if (field.type.kind != DataType::Kind::Option) {
            throw Error("empty option [] requires an expected [T] type",
                        assignment.line, assignment.column);
          }
          assignment.value->resolved_type = field.type;
        } else if (!same_base_type(
                       infer_type(assignment.value, local_types, event_types, {},
                                  program.types),
                       field.type)) {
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
      for (const RouteRef& route : routes) require_context(*route.action);
    }
    for (const RouteRef& route : routes) {
      const TypeEnvironment local_types = route_state_types(route);
      std::unordered_set<std::string> labels;
      try {
        verify_action(*route.action, local_types, event_types, {}, labels,
                      program.types, action_ports, program.dos);
      } catch (const Error& error) {
        if (error.line() != 0) throw;
        throw Error(error.what(), transition.line, transition.column);
      }
    }

    std::set<std::string, std::less<>> shadowed;
    for (const Parameter& parameter : transition.parameters) shadowed.insert(parameter.name);
    for (const RouteRef& route : routes) {
     const TypeEnvironment local_types = route_state_types(route);
     collect_reads(*route.condition, local_types, shadowed, *route.reads);
     for (const TransitionTarget& target : *route.targets) {
      const State& target_state = find_state(program, target.binding.state);
      for (const Assignment& assignment : target.assignments) {
        route.writes->insert(legacy_single
                                 ? assignment.field
                                 : state_key(target.binding.context, assignment.field));
        collect_reads(assignment.value, local_types, shadowed, *route.reads);
      }
      const auto matching_source = std::find_if(
          route.sources->begin(), route.sources->end(), [&](const StateBinding& source) {
            return source.context == target.binding.context &&
                   source.state == target.binding.state;
          });
      if (matching_source == route.sources->end()) {
        for (const Field& field : target_state.fields) {
          route.writes->insert(legacy_single
                                   ? field.name
                                   : state_key(target.binding.context, field.name));
        }
      }
     }
     collect_action_reads(*route.action, local_types, shadowed, *route.reads);
     if (transition.optimized_score) {
       collect_reads(transition.optimized_score, optimization_types, shadowed,
                     *route.reads);
     }
     if (!route.lexical_context->empty()) {
       std::set<std::string, std::less<>> qualified;
       for (const std::string& read : *route.reads) {
         const std::string scoped = state_key(*route.lexical_context, read);
         qualified.insert(local_types.contains(scoped) ? scoped : read);
       }
       *route.reads = std::move(qualified);
     }
    }
  }
  program.transition_index.clear();
  program.event_index.clear();
  program.route_state_index.clear();
  program.dense_route_state_index.clear();
  program.dense_route_state_index.resize(program.transitions.size());
  for (std::size_t index = 0; index < program.transitions.size(); ++index) {
    const Transition& transition = program.transitions[index];
    program.transition_index.emplace(transition.name, index);
    program.event_index[transition.event].push_back(index);
    std::vector<const std::vector<StateBinding>*> sources{&transition.from};
    for (const TransitionAlternative& alternative : transition.alternatives) {
      sources.push_back(&alternative.from);
    }
    for (std::size_t route_index = 0; route_index < sources.size(); ++route_index) {
      std::vector<std::pair<std::string, std::string>> signature;
      for (const StateBinding& binding : *sources[route_index]) {
        signature.emplace_back(binding.context, binding.state);
      }
      std::sort(signature.begin(), signature.end());
      std::vector<std::string> contexts;
      std::vector<std::string> states;
      for (const auto& [context, state] : signature) {
        contexts.push_back(context);
        states.push_back(state);
      }
      auto& buckets = program.route_state_index[transition.name];
      auto bucket = std::find_if(
          buckets.begin(), buckets.end(), [&](const RouteStateIndexBucket& item) {
            return item.contexts == contexts;
          });
      if (bucket == buckets.end()) {
        buckets.push_back(RouteStateIndexBucket{std::move(contexts), {}});
        bucket = std::prev(buckets.end());
      }
      bucket->routes[states].push_back(route_index);

      std::vector<std::pair<ContextId, StateId>> dense_signature;
      for (const StateBinding& binding : *sources[route_index]) {
        dense_signature.emplace_back(binding.context_id, binding.state_id);
      }
      std::sort(dense_signature.begin(), dense_signature.end());
      std::vector<ContextId> dense_contexts;
      std::vector<StateId> dense_states;
      for (const auto& [context_id, state_id] : dense_signature) {
        dense_contexts.push_back(context_id);
        dense_states.push_back(state_id);
      }
      auto& dense_buckets = program.dense_route_state_index[index];
      auto dense_bucket = std::find_if(
          dense_buckets.begin(), dense_buckets.end(),
          [&](const DenseRouteStateIndexBucket& item) {
            return item.contexts == dense_contexts;
          });
      if (dense_bucket == dense_buckets.end()) {
        dense_buckets.push_back(
            DenseRouteStateIndexBucket{std::move(dense_contexts), {}});
        dense_bucket = std::prev(dense_buckets.end());
      }
      dense_bucket->routes[dense_states].push_back(route_index);
    }
  }
  for (const State& state : program.states) {
    TypeEnvironment state_types;
    for (const Field& field : state.fields) state_types.emplace(field.name, field.type);
    for (const ExprPtr& invariant : state.invariants) {
      if (infer_type(invariant, state_types, {}, {}, program.types).kind != DataType::Kind::Bool) {
        throw Error("invariant in state '" + state.name + "' must be bool", invariant->line,
                    invariant->column);
      }
    }
  }

  names.clear();
  std::set<std::string, std::less<>> qualified_paths;
  for (const Transition& transition : program.transitions) {
    if (!transition.case_name.empty()) {
      qualified_paths.insert(transition.name + "." + transition.case_name);
    }
    for (const TransitionAlternative& alternative : transition.alternatives) {
      if (!alternative.name.empty()) {
        qualified_paths.insert(transition.name + "." + alternative.name);
      }
    }
  }
  for (TraceDeclaration& trace : program.traces) {
    if (!names.insert(trace.name).second) {
      throw Error("duplicate trace '" + trace.name + "'", trace.line, trace.column);
    }
    for (StateBinding& binding : trace.capture) {
      const State& state = find_state(program, binding.state);
      if (binding.context != state.context) {
        throw Error("trace capture '" + binding.state + "' belongs to @" + state.context,
                    binding.line, binding.column);
      }
    }
    for (const std::string& path : trace.paths) {
      const bool base_transition = std::any_of(
          program.transitions.begin(), program.transitions.end(),
          [&](const Transition& transition) { return transition.name == path; });
      if (!base_transition && !qualified_paths.contains(path)) {
        throw Error("trace captures unknown transition path '" + path + "'",
                    trace.line, trace.column);
      }
    }
    for (const std::string& procedure : trace.captured_procedures) {
      if (!program.procedures.contains(procedure)) {
        throw Error("capture filter references unknown procedure '" + procedure + "'",
                    trace.line, trace.column);
      }
    }
    if (trace.temporal_rule) {
      if (trace.capture.empty() && trace.paths.empty() &&
          trace.captured_procedures.empty()) {
        throw Error("eventually capture requires a state, transition, or procedure seed",
                    trace.line, trace.column);
      }
      if (trace.temporal_rule->target_kind ==
          CaptureTemporalTargetKind::State) {
        const State& target = find_state(program, trace.temporal_rule->target);
        if (target.context != trace.temporal_rule->context) {
          throw Error("eventually target '" + trace.temporal_rule->target +
                          "' belongs to @" + target.context,
                      trace.line, trace.column);
        }
      } else {
        const std::string& target = trace.temporal_rule->target;
        const bool base_transition = std::any_of(
            program.transitions.begin(), program.transitions.end(),
            [&](const Transition& transition) {
              return transition.name == target;
            });
        if (!base_transition && !qualified_paths.contains(target)) {
          throw Error("eventually captures unknown transition path '" + target + "'",
                      trace.line, trace.column);
        }
      }
    }
    for (const auto& round : trace.replay) {
      for (const ReplayInjection& injection : round) {
        const std::string& procedure = injection.procedure;
        if (!program.procedures.contains(procedure)) {
          throw Error("replay references unknown procedure '" + procedure + "'",
                      trace.line, trace.column);
        }
      }
    }
  }
  names.clear();
  TypeEnvironment claim_types;
  const bool single_context = states_per_context.size() == 1U;
  for (const State& state : program.states) {
    for (const Field& field : state.fields) {
      const std::string key = state_key(state.context, field.name);
      const auto [found, inserted] = claim_types.emplace(key, field.type);
      if (!inserted && found->second != field.type) {
        throw Error("states in context @" + state.context +
                    " disagree on claim field type '" + field.name + "'");
      }
      if (single_context) claim_types.emplace(field.name, field.type);
    }
  }
  for (const auto& [procedure, declaration] : program.procedures) {
    static_cast<void>(declaration);
    for (const State& state : program.states) {
      for (const Field& field : state.fields) {
        claim_types.emplace(procedure + "." + state_key(state.context, field.name),
                            field.type);
        if (single_context) {
          claim_types.emplace(procedure + "." + field.name, field.type);
        }
      }
    }
  }
  for (ClaimDeclaration& claim : program.claims) {
    if (!names.insert(claim.name).second) {
      throw Error("duplicate Claim '" + claim.name + "'", claim.line, claim.column);
    }
    const State* claimed_state = nullptr;
    if (claim.target_kind == ClaimDeclaration::TargetKind::Trace) {
      if (std::none_of(program.traces.begin(), program.traces.end(),
                       [&](const TraceDeclaration& trace) {
                         return trace.name == claim.target;
                       })) {
        throw Error("Claim references unknown trace '" + claim.target + "'",
                    claim.line, claim.column);
      }
    } else if (claim.target_kind == ClaimDeclaration::TargetKind::State) {
      claimed_state = &find_state(program, claim.target);
    } else if (claim.target_kind == ClaimDeclaration::TargetKind::Relation) {
      if (!program.relations.contains(claim.target)) {
        throw Error("Claim references unknown relation '" + claim.target + "'",
                    claim.line, claim.column);
      }
    } else if (!program.procedures.contains(claim.target)) {
      throw Error("Claim references unknown procedure '" + claim.target + "'",
                  claim.line, claim.column);
    }
    std::set<std::string, std::less<>> selected_contexts;
    for (const std::string& context : claim.contexts) {
      if (!program.context_index.contains(context)) {
        throw Error("Claim selects unknown context @" + context,
                    claim.line, claim.column);
      }
      if (!selected_contexts.insert(context).second) {
        throw Error("Claim selects context @" + context + " more than once",
                    claim.line, claim.column);
      }
    }
    if (claimed_state != nullptr && !claim.contexts.empty() &&
        !selected_contexts.contains(claimed_state->context)) {
      throw Error("state Claim scope omits @" + claimed_state->context,
                  claim.line, claim.column);
    }
    if (claim.target_kind == ClaimDeclaration::TargetKind::Procedure &&
        !claim.contexts.empty()) {
      std::set<std::string, std::less<>> procedure_contexts;
      for (const StateBinding& binding :
           program.procedures.at(claim.target).initial_states) {
        procedure_contexts.insert(binding.context);
      }
      for (const std::string& context : claim.contexts) {
        if (!procedure_contexts.contains(context)) {
          throw Error("procedure Claim scope @" + context +
                          " is not in its initial state combination",
                      claim.line, claim.column);
        }
      }
    }
    if (claim.count_at_most) {
      if (claim.target_kind == ClaimDeclaration::TargetKind::Relation) {
        throw Error("relation Claim requires a typed relation property, not transition count",
                    claim.line, claim.column);
      }
      const bool base_transition = std::any_of(
          program.transitions.begin(), program.transitions.end(),
          [&](const Transition& transition) { return transition.name == claim.transition; });
      if (!base_transition && !qualified_paths.contains(claim.transition)) {
        throw Error("Claim references unknown transition '" + claim.transition + "'",
                    claim.line, claim.column);
      }
    } else verify_temporal_expression(claim.property, claim_types, program.types);
  }
  for (const State& state : program.states) {
    if (state.initial) verify_invariants(state, initial_values(state), 0);
  }
}

}  // namespace dtessl::internal
