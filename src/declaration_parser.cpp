#include "parser.hpp"
#include "type_model.hpp"

#include <algorithm>
#include <unordered_set>

namespace dtessl::internal {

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
    result.underlying = declared_type();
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
      field.type = declared_type();
      newline();
      result.fields.push_back(std::move(field));
    } else {
      VariantConstructor constructor;
      constructor.name = identifier();
      if (!members.insert(constructor.name).second) fail(peek(), "duplicate constructor");
      if (match("(")) {
        if (enumeration) fail(peek(), "enum constructors cannot carry payloads");
        constructor.payload = declared_type();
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
      result.type = declared_type();
      if (result.type->kind != DataType::Kind::Relation) {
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
      result.derived_expression = parse_expression(std::move(expression_tokens), types_);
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
      parameter.type = declared_type();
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
  result.clauses = parse_clauses(std::move(body), types_);

  std::vector<DataType> columns;
  columns.reserve(result.parameters.size());
  for (const Parameter& parameter : result.parameters) {
    columns.push_back(*parameter.type);
  }
  DataType relation(DataType::Kind::Relation, std::move(columns));
  relation.direct_relation_row = result.parameters.size() == 1U;
  result.type = std::move(relation);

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
               generate_static_constraint_domain(*parameter.type, types_).has_value();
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
      result.parameters.push_back(declared_type());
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
      parameter.type = declared_type();
      result.parameters.push_back(std::move(parameter));
    } while (match(","));
    expect(")");
  }
  if (match("@")) {
    result.context = identifier();
    while (match(".")) result.context += "." + identifier();
  }

  const auto contract_expression = [&](const Token& key) {
    return parse_expression(parenthesized_tokens(key, "do contract expression"), types_);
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
      parameter.type = declared_type();
      result.parameters.push_back(std::move(parameter));
    } while (match(","));
    expect(")");
  }
  expect("->");
  result.result = declared_type();
  expect(":");
  result.body = block_expression();
  return result;
}

}  // namespace dtessl::internal
