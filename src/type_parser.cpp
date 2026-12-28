#include "type_parser.hpp"
#include "type_model.hpp"

#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace dtessl::internal {

const Token& TypeParser::peek(std::size_t offset) const {
  if (cursor_ + offset < tokens_.size()) return tokens_[cursor_ + offset];
  if (!tokens_.empty() && tokens_.back().kind == TokenKind::End) return tokens_.back();
  static const Token end{TokenKind::End, "<end>", 0, 0};
  return end;
}

Token TypeParser::take() {
  if (cursor_ >= tokens_.size()) fail(peek(), "unexpected end of expression");
  return tokens_[cursor_++];
}

bool TypeParser::match(std::string_view text) {
  if (!at(text) || at_end()) return false;
  ++cursor_;
  return true;
}

void TypeParser::expect(std::string_view text) {
  if (!match(text)) fail(peek(), "expected '" + std::string(text) + "'");
}

void TypeParser::expect(TokenKind kind, std::string_view description) {
  if (!at(kind)) fail(peek(), "expected " + std::string(description));
  ++cursor_;
}

Token TypeParser::identifier_token() {
  if (!at(TokenKind::Identifier)) fail(peek(), "expected identifier");
  return take();
}

TypeRef TypeParser::declared_type() { return type(); }

DataType TypeParser::type(TypeSite site, std::size_t depth) {
  const bool declaration = site == TypeSite::Declaration;
  if (!declaration && depth >= 64U) fail(peek(), "type exceeds recursion depth limit");
  const auto nested = [&] { return type(site, depth + 1U); };
  DataType result;
  if (declaration && match("typetrait")) {
    expect("<");
    const Token trait = take();
    if (trait.kind != TokenKind::Identifier) {
      fail(trait, "typetrait requires a finite specific type");
    }
    expect(">");
    if (trait.text == "bool") {
      result = bool_type();
    } else if (integer_trait_bounds(trait.text)) {
      result = int_type();
    } else {
      const auto definition = types_.find(trait.text);
      if (definition == types_.end() ||
          definition->second.kind != TypeDefinition::Kind::Variant ||
          std::any_of(definition->second.constructors.begin(),
                      definition->second.constructors.end(),
                      [](const VariantConstructor& constructor) {
                        return static_cast<bool>(constructor.payload);
                      })) {
        fail(trait, "typetrait requires bool, a fixed-width integer, or a payload-free enum");
      }
      result = DataType(DataType::Kind::Named, trait.text);
    }
    result.specific_trait = trait.text;
  } else if (match("bool")) {
    result = bool_type();
  } else if (match("int")) {
    result = int_type();
  } else if (declaration && at(TokenKind::Identifier) && integer_trait_bounds(peek().text)) {
    const std::string trait = take().text;
    result = int_type();
    result.specific_trait = trait;
  } else if (match("rational")) {
    result = rational_type();
  } else if (match("string")) {
    result = string_type();
  } else if (match("[")) {
    DataType item = nested();
    expect("]");
    result = DataType(DataType::Kind::Option, std::move(item));
  } else if (match("<")) {
    std::vector<DataType> elements;
    do elements.push_back(nested()); while (match(","));
    expect(">");
    if (elements.empty() || elements.size() > relation_arity_limit) {
      fail(peek(), "tuple type exceeds arity limit");
    }
    result = DataType(DataType::Kind::Tuple, std::move(elements));
  } else if (match("list") || match("set") || match("bag") || match("option")) {
    const auto& constructor = tokens_[cursor_ - 1].text;
    const auto kind = constructor == "list" ? DataType::Kind::List
                    : constructor == "set" ? DataType::Kind::Set
                    : constructor == "bag" ? DataType::Kind::Bag
                                           : DataType::Kind::Option;
    expect("<");
    result = DataType(kind, nested());
    expect(">");
  } else if (match("map") || match("result")) {
    const auto kind = tokens_[cursor_ - 1].text == "map" ? DataType::Kind::Map
                                                         : DataType::Kind::Result;
    expect("<");
    DataType first = nested();
    expect(",");
    result = DataType(kind, std::move(first), nested());
    expect(">");
  } else if (match("tuple")) {
    expect("<");
    std::vector<DataType> elements;
    do {
      elements.push_back(nested());
      if (elements.size() > relation_arity_limit) {
        fail(peek(), "tuple/relation type exceeds arity limit");
      }
    } while (match(","));
    expect(">");
    result = DataType(DataType::Kind::Tuple, std::move(elements));
  } else if (match("~") || match("relation")) {
    const bool shorthand = tokens_[cursor_ - 1].text == "~";
    // relation<T> retains the legacy one-column tuple row. In ~<T>,
    // the angle brackets belong to the item type itself.
    const bool product = !shorthand && match("<");
    const bool grouped = product || match("(");
    std::vector<DataType> elements;
    do {
      elements.push_back(nested());
      if (shorthand && declaration && elements.size() > relation_arity_limit) {
        fail(peek(), "relation type exceeds arity limit");
      }
    } while (grouped && match(","));
    if (grouped) expect(product ? ">" : ")");
    if (elements.size() > relation_arity_limit) fail(peek(), "relation type exceeds arity limit");
    result = DataType(DataType::Kind::Relation, std::move(elements));
    result.direct_relation_row = !product && result.elements.size() == 1U;
  } else if (at(TokenKind::Identifier)) {
    const Token name = take();
    if (!types_.contains(name.text)) fail(name, "unknown nominal type '" + name.text + "'");
    result = DataType(DataType::Kind::Named, name.text);
    if (match("<")) {
      do result.elements.push_back(nested()); while (match(","));
      expect(">");
      if (types_.at(result.name).kind != TypeDefinition::Kind::Name) {
        fail(name, "type arguments currently require a name/typed-class declaration");
      }
    }
  } else {
    if (!declaration) fail(peek(), "expected identifier");
    fail(peek(), "expected a primitive, collection, tuple, relation, option, result, nominal type, or finite type");
  }

  if (declaration) domain_suffix(result);
  return result;
}

void TypeParser::domain_suffix(DataType& result) {
  if (match("{")) {
    auto domain = std::make_shared<FiniteDomainSpec>();
    domain->kind = FiniteDomainSpec::Kind::Enumeration;
    DataType item_type = result;
    item_type.finite_domain.reset();
    if (!match("}")) {
      do {
        if (domain->values.size() == finite_domain_value_limit) {
          fail(peek(), "finite enumeration exceeds value limit");
        }
        domain->values.push_back(initial_value(item_type));
      } while (match(","));
      expect("}");
    }
    if (domain->values.empty()) fail(peek(), "finite enumeration cannot be empty");
    std::sort(domain->values.begin(), domain->values.end(),
              [](const Value& left, const Value& right) {
                return canonical_compare(left, right) < 0;
              });
    const auto duplicate = std::adjacent_find(domain->values.begin(),
                                              domain->values.end());
    if (duplicate != domain->values.end()) {
      fail(peek(), "finite enumeration repeats a value");
    }
    for (const Value& value : domain->values) {
      if (!finite_trait_accepts(value, item_type, types_)) {
        fail(peek(), "finite enumeration value violates its specific type trait");
      }
    }
    result.finite_domain = std::move(domain);
  } else if (match("[")) {
    if (result.kind != DataType::Kind::Int) {
      fail(peek(), "finite range requires an integer type");
    }
    const auto signed_integer = [&]() {
      const bool negative = match("-");
      if (!at(TokenKind::Integer)) fail(peek(), "finite range requires an integer bound");
      ExactInt value = ExactInt::parse(take().text);
      return negative ? -value : value;
    };
    auto domain = std::make_shared<FiniteDomainSpec>();
    domain->kind = FiniteDomainSpec::Kind::IntegerRange;
    domain->begin = signed_integer();
    expect(":");
    ExactInt middle = signed_integer();
    if (match(":")) {
      domain->stride = std::move(middle);
      domain->end = signed_integer();
    } else {
      domain->stride = ExactInt(1);
      domain->end = std::move(middle);
    }
    expect("]");
    if (domain->stride.is_zero()) fail(peek(), "finite range stride cannot be zero");
    if ((!domain->stride.is_negative() &&
         compare(domain->begin, domain->end) > 0) ||
        (domain->stride.is_negative() &&
         compare(domain->begin, domain->end) < 0)) {
      fail(peek(), "finite range stride points away from its end");
    }
    DataType trait_only = result;
    trait_only.finite_domain.reset();
    if (!finite_trait_accepts(Value(domain->begin), trait_only, types_) ||
        !finite_trait_accepts(Value(domain->end), trait_only, types_)) {
      fail(peek(), "finite range bound violates its specific type trait");
    }
    result.finite_domain = std::move(domain);
  }
}

Value TypeParser::initial_value(const DataType& expected_type) {
  if (expected_type.kind == DataType::Kind::Bool) {
    if (match("true")) return Value(true);
    if (match("false")) return Value(false);
    fail(peek(), "expected boolean literal");
  }
  if (expected_type.kind == DataType::Kind::Int) {
    bool negative = match("-");
    if (!at(TokenKind::Integer)) fail(peek(), "expected integer literal");
    const Token token = take();
    try {
      ExactInt value = ExactInt::parse(token.text);
      return Value(negative ? -value : value);
    } catch (const Error& error) {
      fail(token, error.what());
    }
  }
  if (expected_type.kind == DataType::Kind::Rational) {
    Value numerator = initial_value(int_type());
    expect("/");
    Value denominator = initial_value(int_type());
    return Value(Rational(numerator.as_exact_int(), denominator.as_exact_int()));
  }
  if (expected_type.kind == DataType::Kind::String) {
    if (!at(TokenKind::String)) fail(peek(), "expected string literal");
    return Value(take().text);
  }
  if (expected_type.kind == DataType::Kind::List) {
    match("list");
    expect("[");
    ValueList value;
    if (!match("]")) {
      do {
        value.values.push_back(initial_value(*expected_type.first));
      } while (match(","));
      expect("]");
    }
    return Value(std::move(value));
  }
  if (expected_type.kind == DataType::Kind::Set) {
    expect("{");
    if (expected_type.first->kind == DataType::Kind::String) {
      StringSet value;
      if (!match("}")) {
        do {
          Value item = initial_value(*expected_type.first);
          if (!value.values.insert(item.as_string()).second) {
            fail(tokens_[cursor_ - 1], "duplicate set element");
          }
        } while (match(","));
        expect("}");
      }
      return Value(std::move(value));
    }
    ValueSet value;
    if (!match("}")) {
      do {
        value.values.push_back(initial_value(*expected_type.first));
      } while (match(","));
      expect("}");
    }
    return Value(std::move(value));
  }
  if (expected_type.kind == DataType::Kind::Map) {
    expect("{");
    ValueMap value;
    if (!match("}")) {
      do {
        Value key = initial_value(*expected_type.first);
        expect(":");
        Value item = initial_value(*expected_type.second);
        value.entries.emplace_back(std::move(key), std::move(item));
      } while (match(","));
      expect("}");
    }
    return Value(std::move(value));
  }
  if (expected_type.kind == DataType::Kind::Tuple) {
    const bool canonical = match("<");
    if (!canonical) expect("(");
    ValueTuple tuple;
    for (std::size_t index = 0; index < expected_type.elements.size(); ++index) {
      if (index != 0) expect(",");
      tuple.fields.push_back(initial_value(expected_type.elements[index]));
    }
    expect(canonical ? ">" : ")");
    return Value(std::move(tuple));
  }
  if (expected_type.kind == DataType::Kind::Relation) {
    if (!at("{")) {
      if (!match("~")) expect("relation");
    }
    expect("{");
    ValueRelation relation{expected_type.elements.size(), {}};
    const DataType row_type(DataType::Kind::Tuple, expected_type.elements);
    if (!match("}")) {
      do {
        if (relation.rows.size() == relation_row_limit) {
          fail(peek(), "relation literal exceeds row budget");
        }
        if (expected_type.direct_relation_row) {
          ValueTuple row;
          row.fields.push_back(initial_value(expected_type.elements.front()));
          relation.rows.push_back(std::move(row));
        } else {
          relation.rows.push_back(initial_value(row_type).as_tuple());
        }
      } while (match(","));
      expect("}");
    }
    return Value(std::move(relation));
  }
  if (expected_type.kind == DataType::Kind::Named) {
    const TypeDefinition& definition = types_.at(expected_type.name);
    expect(definition.name);
    if (!expected_type.elements.empty()) {
      expect("<");
      for (std::size_t index = 0; index < expected_type.elements.size(); ++index) {
        if (index != 0U) expect(",");
        const DataType argument = type();
        if (argument != expected_type.elements[index]) {
          fail(peek(), "typed-class constructor type argument mismatch");
        }
      }
      expect(">");
    }
    if (definition.kind == TypeDefinition::Kind::Name) {
      expect("(");
      const std::string atom = identifier();
      expect(")");
      DataType runtime_type = expected_type;
      runtime_type.finite_domain.reset();
      runtime_type.specific_trait.clear();
      return Value(ValueName{type_identity(runtime_type), atom});
    }
    if (definition.kind == TypeDefinition::Kind::Newtype) {
      expect("(");
      Value item = initial_value(*definition.underlying);
      expect(")");
      return Value(ValueNewtype{definition.name, {std::move(item)}});
    }
    if (definition.kind == TypeDefinition::Kind::Record) {
      expect("{");
      ValueRecord record{definition.name, {}};
      std::map<std::string, const TypeField*, std::less<>> fields;
      for (const TypeField& field : definition.fields) fields.emplace(field.name, &field);
      std::unordered_set<std::string> seen;
      if (!match("}")) {
        do {
          const Token name = peek();
          const std::string field_name = identifier();
          const auto found = fields.find(field_name);
          if (found == fields.end()) fail(name, "unknown record field '" + field_name + "'");
          if (!seen.insert(field_name).second) fail(name, "duplicate record field");
          expect(":");
          record.fields.emplace_back(field_name, initial_value(*found->second->type));
        } while (match(","));
        expect("}");
      }
      if (seen.size() != definition.fields.size()) fail(peek(), "record literal is missing fields");
      return Value(std::move(record));
    }
    expect(".");
    const Token constructor_token = peek();
    const std::string constructor_name = identifier();
    const auto found = std::find_if(
        definition.constructors.begin(), definition.constructors.end(),
        [&](const VariantConstructor& item) { return item.name == constructor_name; });
    if (found == definition.constructors.end()) {
      fail(constructor_token, "unknown constructor '" + constructor_name + "'");
    }
    ValueVariant variant{definition.name, constructor_name, {}};
    if (found->payload) {
      expect("(");
      variant.payload.push_back(initial_value(*found->payload));
      expect(")");
    }
    return Value(std::move(variant));
  }
  if (expected_type.kind == DataType::Kind::Option) {
    if (match("[")) {
      if (match("]")) {
        return Value(ValueVariant{type_identity(expected_type), "none", {}});
      }
      Value item = initial_value(*expected_type.first);
      expect("]");
      return Value(ValueVariant{type_identity(expected_type), "some", {std::move(item)}});
    }
    if (match("none")) {
      return Value(ValueVariant{type_identity(expected_type), "none", {}});
    }
    expect("some");
    expect("(");
    Value item = initial_value(*expected_type.first);
    expect(")");
    return Value(ValueVariant{type_identity(expected_type), "some", {std::move(item)}});
  }
  if (expected_type.kind == DataType::Kind::Result) {
    const bool success = match("ok");
    if (!success) expect("err");
    expect("(");
    Value item = initial_value(success ? *expected_type.first : *expected_type.second);
    expect(")");
    return Value(ValueVariant{type_identity(expected_type), success ? "ok" : "err",
                              {std::move(item)}});
  }
  expect("bag");
  expect("{");
  ValueBag value;
  if (!match("}")) {
    do {
      Value item = initial_value(*expected_type.first);
      expect(":");
      if (!at(TokenKind::Integer)) fail(peek(), "bag multiplicity must be a positive integer");
      const Token token = take();
      std::uint64_t count = 0;
      const auto parsed = std::from_chars(token.text.data(), token.text.data() + token.text.size(),
                                          count);
      if (parsed.ec != std::errc{} || count == 0) fail(token, "invalid bag multiplicity");
      value.entries.emplace_back(std::move(item), count);
    } while (match(","));
    expect("}");
  }
  return Value(std::move(value));
}

}  // namespace dtessl::internal
