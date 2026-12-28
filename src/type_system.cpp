#include "type_model.hpp"

#include <algorithm>

namespace dtessl::internal {

TypeRef::TypeRef(DataType value) : value_(std::make_shared<const DataType>(std::move(value))) {}

bool operator==(const TypeRef& left, const TypeRef& right) {
  return left.value_ == right.value_ || (left && right && *left == *right);
}

// Keep recursive copies, destruction and structural equality in one translation unit.
DataType::DataType(const DataType&) = default;
DataType::DataType(DataType&&) noexcept = default;
DataType& DataType::operator=(const DataType&) = default;
DataType& DataType::operator=(DataType&&) noexcept = default;
DataType::~DataType() = default;

DataType::DataType(Kind value, DataType nested)
    : kind(value), first(std::make_shared<DataType>(std::move(nested))) {}
DataType::DataType(Kind value, DataType key, DataType item)
    : kind(value),
      first(std::make_shared<DataType>(std::move(key))),
      second(std::make_shared<DataType>(std::move(item))) {}
DataType::DataType(Kind value, std::string identity)
    : kind(value), name(std::move(identity)) {}
DataType::DataType(Kind value, std::vector<DataType> fields)
    : kind(value), elements(std::move(fields)) {}

bool operator==(const DataType& left, const DataType& right) {
  if (left.kind != right.kind || left.name != right.name ||
      left.specific_trait != right.specific_trait ||
      left.direct_relation_row != right.direct_relation_row ||
      left.elements != right.elements) {
    return false;
  }
  if (static_cast<bool>(left.first) != static_cast<bool>(right.first) ||
      static_cast<bool>(left.second) != static_cast<bool>(right.second)) {
    return false;
  }
  if ((left.first && *left.first != *right.first) ||
      (left.second && *left.second != *right.second)) {
    return false;
  }
  if (static_cast<bool>(left.finite_domain) !=
      static_cast<bool>(right.finite_domain)) {
    return false;
  }
  return !left.finite_domain || *left.finite_domain == *right.finite_domain;
}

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
                      return static_cast<bool>(constructor.payload);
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
              !value_matches_type(found->second, *field.type, types)) return false;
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

}  // namespace dtessl::internal
