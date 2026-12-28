#include "inference.hpp"

#include <algorithm>
#include <unordered_set>

namespace dtessl::internal {

DataType Inference::logical_name_type(const ExprPtr& expr) const {
  if (expr->children.size() != 1U || expr->children.front()->kind != Expr::Kind::Literal ||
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
  return result;
}

DataType Inference::record_type(const ExprPtr& expr) const {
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
    const auto field =
        std::find_if(definition->second.fields.begin(), definition->second.fields.end(),
                     [&](const TypeField& item) { return item.name == expr->names[index]; });
    if (field == definition->second.fields.end()) {
      throw Error("unknown field '" + expr->names[index] + "' in record '" + expr->text + "'");
    }
    if (expr->children[index]->kind == Expr::Kind::OptionLiteral &&
        expr->children[index]->children.empty()) {
      if (field->type->kind != DataType::Kind::Option) {
        throw Error("empty option [] requires an expected [T] type");
      }
      expr->children[index]->resolved_type = field->type;
    } else if (infer(expr->children[index]) != *field->type) {
      throw Error("wrong value type for record field '" + field->name + "'");
    }
  }
  return DataType(DataType::Kind::Named, expr->text);
}

DataType Inference::construct_type(const ExprPtr& expr) const {
  if (active_functions != nullptr) {
    const auto function = active_functions->find(expr->text);
    if (function != active_functions->end()) {
      if (expr->type_argument || expr->children.size() != function->second.parameters.size()) {
        throw Error("function '" + expr->text + "' has the wrong arguments");
      }
      for (std::size_t index = 0; index < expr->children.size(); ++index) {
        if (infer(expr->children[index]) != *function->second.parameters[index].type) {
          throw Error("function '" + expr->text + "' argument has the wrong type");
        }
      }
      return *function->second.result;
    }
  }
  if (expr->text == "tuple") {
    if (expr->children.empty() || expr->type_argument) {
      throw Error("tuple(...) requires at least one value and no type argument");
    }
    std::vector<DataType> elements;
    elements.reserve(expr->children.size());
    for (const ExprPtr& child : expr->children) {
      elements.push_back(infer(child));
    }
    return DataType(DataType::Kind::Tuple, std::move(elements));
  }
  if (const auto builtin = relation_builtin(expr->text); builtin != RelationBuiltin::None) {
    return relation_type(expr, builtin);
  }
  if (expr->text == "none") {
    if (!expr->children.empty() || !expr->type_argument) {
      throw Error("none<T>() requires one type argument and no value");
    }
    return DataType(DataType::Kind::Option, *expr->type_argument);
  }
  if (expr->text == "some") {
    if (expr->children.size() != 1U || expr->type_argument) {
      throw Error("some(value) takes exactly one value");
    }
    return DataType(DataType::Kind::Option, infer(expr->children.front()));
  }
  if (expr->text == "ok" || expr->text == "err") {
    if (expr->children.size() != 1U || !expr->type_argument) {
      throw Error(expr->text + "<T>(value) requires the opposite result type");
    }
    const DataType payload = infer(expr->children.front());
    DataType result = expr->text == "ok"
                          ? DataType(DataType::Kind::Result, payload, *expr->type_argument)
                          : DataType(DataType::Kind::Result, *expr->type_argument, payload);
    return result;
  }
  if (const auto definition = types.find(expr->text);
      definition != types.end() && definition->second.kind == TypeDefinition::Kind::Newtype) {
    if (expr->children.size() != 1U || expr->type_argument ||
        infer(expr->children.front()) != *definition->second.underlying) {
      throw Error("newtype constructor '" + expr->text + "' has the wrong payload");
    }
    return DataType(DataType::Kind::Named, expr->text);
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
  if (constructor->payload && infer(expr->children.front()) != *constructor->payload) {
    throw Error("constructor '" + expr->text + "' has the wrong payload type");
  }
  return DataType(DataType::Kind::Named, type_name);
}

DataType Inference::match_type(const ExprPtr& expr) const {
  const DataType scrutinee = infer(expr->left);
  std::map<std::string, const DataType*, std::less<>> constructors;
  if (scrutinee.kind == DataType::Kind::Option) {
    constructors.emplace("none", nullptr);
    constructors.emplace("some", scrutinee.first.get());
  } else if (scrutinee.kind == DataType::Kind::Result) {
    constructors.emplace("ok", scrutinee.first.get());
    constructors.emplace("err", scrutinee.second.get());
  } else if (scrutinee.kind == DataType::Kind::Named) {
    const TypeDefinition& definition = types.at(scrutinee.name);
    if (definition.kind != TypeDefinition::Kind::Variant) {
      throw Error("match requires a variant, enum, option, or result");
    }
    for (const VariantConstructor& constructor : definition.constructors) {
      constructors.emplace(constructor.name, constructor.payload.get());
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
    const DataType arm_type = infer(arm.body, arm_locals);
    if (!result_type)
      result_type = arm_type;
    else if (*result_type != arm_type)
      throw Error("match arms have different result types");
  }
  if (!result_type) throw Error("match requires at least one arm");
  if (!wildcard && covered.size() != constructors.size()) {
    throw Error("non-exhaustive match expression");
  }
  return *result_type;
}

}  // namespace dtessl::internal
