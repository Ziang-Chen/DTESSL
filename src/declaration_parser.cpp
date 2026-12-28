#include "parser.hpp"
#include <charconv>

namespace dtessl::internal {

DataType Parser::type() {
  DataType result;
  if (match("typetrait")) {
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
      const auto definition = program_.types.find(trait.text);
      if (definition == program_.types.end() ||
          definition->second.kind != TypeDefinition::Kind::Variant ||
          std::any_of(definition->second.constructors.begin(),
                      definition->second.constructors.end(),
                      [](const VariantConstructor& constructor) {
                        return constructor.payload.has_value();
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
  } else if (at(TokenKind::Identifier) && integer_trait_bounds(peek().text)) {
    const std::string trait = take().text;
    result = int_type();
    result.specific_trait = trait;
  } else if (match("rational")) {
    result = rational_type();
  } else if (match("string")) {
    result = string_type();
  } else if (match("[")) {
    DataType item = type();
    expect("]");
    result = DataType(DataType::Kind::Option, std::move(item));
  } else if (match("<")) {
    std::vector<DataType> elements;
    do elements.push_back(type()); while (match(","));
    expect(">");
    if (elements.empty() || elements.size() > relation_arity_limit) {
      fail(peek(), "tuple type exceeds arity limit");
    }
    result = DataType(DataType::Kind::Tuple, std::move(elements));
  } else if (match("~")) {
    std::vector<DataType> elements;
    if (match("(")) {
      do {
        elements.push_back(type());
        if (elements.size() > relation_arity_limit) {
          fail(peek(), "relation type exceeds arity limit");
        }
      } while (match(","));
      expect(")");
    } else {
      elements.push_back(type());
    }
    const bool direct = elements.size() == 1U;
    result = DataType(DataType::Kind::Relation, std::move(elements));
    result.direct_relation_row = direct;
  } else if (match("list")) {
    expect("<");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::List, std::move(item));
  } else if (match("set")) {
    expect("<");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::Set, std::move(item));
  } else if (match("map")) {
    expect("<");
    DataType key = type();
    expect(",");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::Map, std::move(key), std::move(item));
  } else if (match("bag")) {
    expect("<");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::Bag, std::move(item));
  } else if (match("option")) {
    expect("<");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::Option, std::move(item));
  } else if (match("result")) {
    expect("<");
    DataType item = type();
    expect(",");
    DataType error = type();
    expect(">");
    result = DataType(DataType::Kind::Result, std::move(item), std::move(error));
  } else if (match("tuple")) {
    expect("<");
    std::vector<DataType> elements;
    do {
      elements.push_back(type());
      if (elements.size() > relation_arity_limit) {
        fail(peek(), "tuple/relation type exceeds arity limit");
      }
    } while (match(","));
    expect(">");
    result = DataType(DataType::Kind::Tuple, std::move(elements));
  } else if (match("relation")) {
    std::vector<DataType> elements;
    bool direct = true;
    if (match("<")) {
      direct = false;  // v0 tuple-row compatibility form
      do elements.push_back(type()); while (match(","));
      expect(">");
    } else if (match("(")) {
      do elements.push_back(type()); while (match(","));
      expect(")");
    } else {
      elements.push_back(type());
    }
    if (elements.empty() || elements.size() > relation_arity_limit) {
      fail(peek(), "relation type exceeds arity limit");
    }
    result = DataType(DataType::Kind::Relation, std::move(elements));
    result.direct_relation_row = direct && result.elements.size() == 1U;
  } else if (at(TokenKind::Identifier)) {
    const Token name = take();
    if (!program_.types.contains(name.text)) fail(name, "unknown nominal type '" + name.text + "'");
    result = DataType(DataType::Kind::Named, name.text);
    if (match("<")) {
      do result.elements.push_back(type()); while (match(","));
      expect(">");
      if (program_.types.at(result.name).kind != TypeDefinition::Kind::Name) {
        fail(name, "type arguments currently require a name/typed-class declaration");
      }
    }
  } else {
    fail(peek(), "expected a primitive, collection, tuple, relation, option, result, nominal type, or finite type");
  }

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
      if (!finite_trait_accepts(value, item_type, program_.types)) {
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
    if (!finite_trait_accepts(Value(domain->begin), trait_only, program_.types) ||
        !finite_trait_accepts(Value(domain->end), trait_only, program_.types)) {
      fail(peek(), "finite range bound violates its specific type trait");
    }
    result.finite_domain = std::move(domain);
  }
  return result;
}

TypeDefinition Parser::type_definition() {
  TypeDefinition result;
  if (match("name")) {
    result.kind = TypeDefinition::Kind::Name;
    result.name = identifier();
    newline();
    return result;
  }
  if (match("newtype")) {
    result.kind = TypeDefinition::Kind::Newtype;
    result.name = identifier();
    expect("=");
    result.underlying = type();
    newline();
    return result;
  }
  const bool record = match("record");
  const bool variant = !record && match("variant");
  const bool enumeration = !record && !variant && match("enum");
  if (!record && !variant && !enumeration) fail(peek(), "expected type declaration");
  result.kind = record ? TypeDefinition::Kind::Record : TypeDefinition::Kind::Variant;
  result.name = identifier();
  expect(":");
  newline();
  indent();
  std::unordered_set<std::string> members;
  while (!at(TokenKind::Dedent)) {
    if (record) {
      TypeField field;
      field.name = identifier();
      if (!members.insert(field.name).second) fail(peek(), "duplicate record field");
      expect(":");
      field.type = type();
      newline();
      result.fields.push_back(std::move(field));
    } else {
      VariantConstructor constructor;
      constructor.name = identifier();
      if (!members.insert(constructor.name).second) fail(peek(), "duplicate constructor");
      if (match("(")) {
        if (enumeration) fail(peek(), "enum constructors cannot carry payloads");
        constructor.payload = type();
        expect(")");
      }
      newline();
      result.constructors.push_back(std::move(constructor));
    }
  }
  dedent();
  if ((record && result.fields.empty()) || (!record && result.constructors.empty())) {
    fail(peek(), "type declaration must not be empty");
  }
  return result;
}

RelationDeclaration Parser::relation_declaration() {
  const Token start = peek();
  expect("relation");
  RelationDeclaration result;
  result.line = start.line;
  result.column = start.column;
  const bool tuple_first_compact = match("<");
  bool name_first_compact = false;

  if (!tuple_first_compact) {
    result.name = identifier();
    if (match("@")) result.context = identifier();
    name_first_compact = match("<");
    if (name_first_compact) {
      // `relation Name<a: A, b: B>:` is the name-first compact spelling.
      // The tuple-first `<...> ~ Name` form is an equal, permanent projection
      // of the same typed RelationDeclaration rather than a deprecated alias.
    } else if (match("(")) {
      // Long rule form continues below.
    } else {
      if (match("@")) {
        if (!result.context.empty()) fail(peek(), "relation repeats context");
        result.context = identifier();
      }
      if (!match(":")) fail(peek(), "expected '(', '<', or ':'");
      result.type = type();
      if (result.type.kind != DataType::Kind::Relation) {
        fail(start, "derived relation declaration requires a relation result type");
      }
      expect("=");
      std::vector<Token> expression_tokens;
      while (!at(TokenKind::Newline)) {
        if (at(TokenKind::End)) fail(peek(), "derived relation must end on one line");
        expression_tokens.push_back(take());
      }
      newline();
      if (expression_tokens.empty()) {
        fail(start, "derived relation declaration needs an algebra expression");
      }
      result.derived_expression = parse_expression(std::move(expression_tokens), program_.types);
      result.enumerable = true;
      return result;
    }
  }
  const bool compact = tuple_first_compact || name_first_compact;
  std::set<std::string, std::less<>> parameter_names;
  if ((compact && !at(">")) || (!compact && !at(")"))) {
    do {
      Parameter parameter;
      const Token parameter_start = peek();
      parameter.name = identifier();
      parameter.line = parameter_start.line;
      parameter.column = parameter_start.column;
      if (!parameter_names.insert(parameter.name).second) {
        fail(parameter_start, "duplicate relation parameter");
      }
      expect(":");
      parameter.type = type();
      result.parameters.push_back(std::move(parameter));
    } while (match(","));
  }
  expect(compact ? ">" : ")");
  if (result.parameters.empty()) {
    fail(start, "relation declaration needs at least one typed parameter");
  }
  if (result.parameters.size() > relation_arity_limit) {
    fail(start, "relation declaration exceeds arity limit");
  }
  if (tuple_first_compact) {
    expect("~");
    result.name = identifier();
  }
  if (match("@")) {
    if (!result.context.empty()) fail(peek(), "relation repeats context");
    result.context = identifier();
  }
  expect(":");

  std::vector<Token> body;
  if (compact) {
    while (!at(";")) {
      if (at(TokenKind::End) || at(TokenKind::Newline)) {
        fail(peek(), "compact relation must end with ';' on one line");
      }
      body.push_back(take());
    }
    expect(";");
    newline();
  } else {
    body = take_block_tokens();
  }
  if (body.empty()) fail(start, "relation declaration needs a rule body");
  result.clauses = parse_clauses(std::move(body), program_.types);

  std::vector<DataType> columns;
  columns.reserve(result.parameters.size());
  for (const Parameter& parameter : result.parameters) {
    columns.push_back(parameter.type);
  }
  result.type = DataType(DataType::Kind::Relation, std::move(columns));
  result.type.direct_relation_row = result.parameters.size() == 1U;

  std::set<std::string, std::less<>> generated;
  for (const ComprehensionClause& clause : result.clauses) {
    if (clause.kind == ComprehensionClause::Kind::Generator) {
      if (!parameter_names.contains(clause.binding)) {
        fail(start, "relation generator binds unknown parameter '" +
                        clause.binding + "'");
      }
      generated.insert(clause.binding);
    }
  }
  result.enumerable = std::all_of(
      result.parameters.begin(), result.parameters.end(),
      [&](const Parameter& parameter) {
        return generated.contains(parameter.name) ||
               generate_static_constraint_domain(parameter.type, program_.types).has_value();
      });
  return result;
}

ActionPortDeclaration Parser::action_port_declaration() {
  const Token start = peek();
  expect("port");
  ActionPortDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  while (match(".")) result.name += "." + identifier();
  expect("(");
  if (!match(")")) {
    do {
      result.parameters.push_back(type());
    } while (match(","));
    expect(")");
  }
  newline();
  return result;
}

DoDeclaration Parser::do_declaration() {
  const Token start = peek();
  expect("do");
  DoDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  expect("(");
  if (!match(")")) {
    do {
      Parameter parameter;
      const Token parameter_start = peek();
      parameter.line = parameter_start.line;
      parameter.column = parameter_start.column;
      parameter.name = identifier();
      expect(":");
      parameter.type = type();
      result.parameters.push_back(std::move(parameter));
    } while (match(","));
    expect(")");
  }
  if (match("@")) {
    result.context = identifier();
    while (match(".")) result.context += "." + identifier();
  }

  const auto contract_expression = [&](const Token& key) {
    return parse_expression(parenthesized_tokens(key, "do contract expression"), program_.types);
  };

  std::set<std::string, std::less<>> seen;
  if (match("[")) {
    bool first = true;
    while (!at("]")) {
      if (!first) expect(",");
      first = false;
      const Token key_token = peek();
      const std::string key = identifier();
      if (!seen.insert(key).second) {
        fail(key_token, "do contract repeats '" + key + "'");
      }
      expect("=");
      if (key == "context") {
        const std::string value = identifier();
        if (value == "fixed") result.contract.context = EffectContextPolicy::Fixed;
        else if (value == "inherited") {
          result.contract.context = EffectContextPolicy::Inherited;
        } else fail(key_token, "context must be fixed or inherited");
      } else if (key == "idempotent_by") {
        result.contract.idempotency_key = contract_expression(key_token);
      } else if (key == "result") {
        const std::string value = identifier();
        if (value == "opaque") {
          result.contract.result = EffectResultPolicy::Opaque;
        } else if (value == "nondeterministic") {
          result.contract.result = EffectResultPolicy::Nondeterministic;
        } else if (value == "consistent_by") {
          result.contract.result = EffectResultPolicy::Consistent;
          result.contract.consistency_key = contract_expression(key_token);
        } else {
          fail(key_token,
               "result must be opaque, nondeterministic, or consistent_by(...)");
        }
      } else if (key == "delivery") {
        const std::string value = identifier();
        if (value == "at_most_once") {
          result.contract.delivery = EffectDeliveryPolicy::AtMostOnce;
        } else if (value == "at_least_once") {
          result.contract.delivery = EffectDeliveryPolicy::AtLeastOnce;
        } else fail(key_token, "delivery must be at_most_once or at_least_once");
      } else if (key == "ordering") {
        const std::string value = identifier();
        if (value == "unordered") {
          result.contract.ordering = EffectOrderingPolicy::Unordered;
        } else if (value == "ordered_by") {
          result.contract.ordering = EffectOrderingPolicy::Ordered;
          result.contract.ordering_key = contract_expression(key_token);
        } else fail(key_token, "ordering must be unordered or ordered_by(...)");
      } else if (key == "retry") {
        const std::string value = identifier();
        if (value == "forbidden") result.contract.retry = EffectRetryPolicy::Forbidden;
        else if (value == "safe") result.contract.retry = EffectRetryPolicy::Safe;
        else if (value == "reconcile") {
          result.contract.retry = EffectRetryPolicy::Reconcile;
        } else fail(key_token, "retry must be forbidden, safe, or reconcile");
      } else if (key == "replay") {
        const std::string value = identifier();
        if (value == "suppress") result.contract.replay = EffectReplayPolicy::Suppress;
        else if (value == "reinject") {
          result.contract.replay = EffectReplayPolicy::Reinject;
        } else fail(key_token, "replay must be suppress or reinject");
      } else {
        fail(key_token, "unknown do contract property '" + key + "'");
      }
    }
    expect("]");
    if (first) fail(start, "do contract cannot be empty");
  }
  expect(":");
  result.body = block_action();
  return result;
}

FunctionDeclaration Parser::function_declaration() {
  const Token start = peek();
  expect("function");
  FunctionDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  expect("(");
  if (!match(")")) {
    do {
      Parameter parameter;
      const Token parameter_start = peek();
      parameter.name = identifier();
      parameter.line = parameter_start.line;
      parameter.column = parameter_start.column;
      expect(":");
      parameter.type = type();
      result.parameters.push_back(std::move(parameter));
    } while (match(","));
    expect(")");
  }
  expect("->");
  result.result = type();
  expect(":");
  result.body = block_expression();
  return result;
}

Value Parser::initial_value(DataType expected_type) {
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
    const TypeDefinition& definition = program_.types.at(expected_type.name);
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
          record.fields.emplace_back(field_name, initial_value(found->second->type));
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
