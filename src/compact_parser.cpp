#include "parser.hpp"
#include "type_model.hpp"

#include <algorithm>

namespace dtessl::internal {

CompactStateDeclaration Parser::compact_state() {
  const Token start = peek();
  expect("state");
  CompactStateDeclaration result;
  result.line = start.line;
  result.column = start.column;
  do {
    if (at(TokenKind::Newline) || at(TokenKind::End)) {
      fail(peek(), "compact state declaration must end with ';' on the same line");
    }
    result.names.push_back(identifier());
  } while (match(","));
  expect(";");
  newline();
  return result;
}

CompactTransitionDeclaration Parser::compact_transition() {
  const Token start = peek();
  expect("trans");
  CompactTransitionDeclaration result;
  result.line = start.line;
  result.column = start.column;
  std::string first = identifier();
  if (match(":")) {
    result.family = std::move(first);
    if (!at("<") && !at("{")) first = identifier();
  }
  if (at("<") || at("{")) {
    const auto element_tokens = [&](std::string_view close) {
      std::vector<Token> tokens;
      std::size_t nested = 0;
      while (!(at(",") && nested == 0U) && !(at(close) && nested == 0U)) {
        if (at(TokenKind::End) || at(TokenKind::Newline)) {
          fail(peek(), "compact pattern container must stay on one line");
        }
        Token token = take();
        if (token.text == "(" || token.text == "[" || token.text == "{" ||
            token.text == "<") {
          ++nested;
        } else if (token.text == ")" || token.text == "]" || token.text == "}" ||
                   token.text == ">") {
          if (nested == 0U) fail(token, "unbalanced compact pattern element");
          --nested;
        }
        tokens.push_back(std::move(token));
      }
      return tokens;
    };

    const auto add_pattern = [&](std::vector<Token> tokens) {
      if (tokens.empty() || tokens.front().kind != TokenKind::Identifier) {
        fail(peek(), "compact transition pattern needs a leading state name");
      }
      const std::string state = tokens.front().text;
      if (std::find(result.from_states.begin(), result.from_states.end(), state) ==
          result.from_states.end()) {
        result.from_states.push_back(state);
      }
      ExprPtr predicate = parse_expression(std::move(tokens), types_);
      result.condition = result.from_states.size() == 1U &&
                                 result.condition->kind == Expr::Kind::Literal &&
                                 result.condition->literal->as_bool()
                             ? predicate
                             : make_binary("and", std::move(result.condition),
                                           predicate);
    };
    // Walk both sides in source order. Lowering sorts only unordered axes.
    const auto group = [&](const auto& self, const auto& add) -> void {
      const std::string_view close = take().text == "<" ? ">" : "}";
      if (match(close)) return;
      do {
        if (at("<") || at("{")) self(self, add);
        else add(element_tokens(close));
      } while (match(","));
      expect(close);
    };
    result.unordered_from = at("{");
    group(group, add_pattern);
    if (result.from_states.empty()) fail(start, "compact pattern cannot be empty");
    expect("->");
    if (!at("<") && !at("{")) {
      fail(peek(), "compact pattern transition needs a target container");
    }
    const auto add_update = [&](std::vector<Token> tokens) {
      if (tokens.empty()) fail(start, "compact update needs a value expression");
      std::size_t local_cursor = 0;
      const auto local_take = [&]() -> const Token& {
        if (local_cursor >= tokens.size()) fail(start, "incomplete compact update");
        return tokens[local_cursor++];
      };
      CompactTransitionDeclaration::Update update;
      const Token item = local_take();
      if (item.kind != TokenKind::Identifier) {
        fail(item, "compact update needs a leading state name");
      }
      update.line = item.line;
      update.column = item.column;
      update.state = item.text;
      if (local_take().text != ".") fail(item, "compact update needs 'state.field'");
      const Token field = local_take();
      if (field.kind != TokenKind::Identifier) fail(field, "compact update needs a field name");
      update.field = field.text;
      if (local_take().text != "=") fail(item, "compact update needs '='");
      std::vector<Token> value_tokens;
      while (local_cursor < tokens.size()) {
        value_tokens.push_back(std::move(tokens[local_cursor++]));
      }
      if (value_tokens.empty()) fail(item, "compact update needs a value expression");
      update.value = parse_expression(std::move(value_tokens), types_);
      if (std::find(result.to_states.begin(), result.to_states.end(), update.state) ==
          result.to_states.end()) {
        result.to_states.push_back(update.state);
      }
      result.updates.push_back(std::move(update));
    };
    result.unordered_to = at("{");
    group(group, add_update);
    if (result.to_states.empty()) fail(start, "compact update container cannot be empty");
  } else {
    result.from_states.push_back(std::move(first));
    expect("->");
    result.to_states.push_back(identifier());
  }
  if (match("when")) {
    std::vector<Token> expression_tokens;
    std::size_t depth = 0;
    while (!at(";")) {
      if (at(TokenKind::Newline) || at(TokenKind::End)) {
        fail(peek(), "compact trans declaration must end with ';' on the same line");
      }
      Token token = take();
      if (token.text == "(" || token.text == "[" || token.text == "{") {
        ++depth;
      } else if (token.text == ")" || token.text == "]" || token.text == "}") {
        if (depth != 0) --depth;
      } else if (token.text == "," && depth == 0) {
        token.kind = TokenKind::Identifier;
        token.text = "and";
      }
      expression_tokens.push_back(std::move(token));
    }
    if (expression_tokens.empty()) fail(start, "compact trans when clause is empty");
    ExprPtr condition = parse_expression(std::move(expression_tokens), types_);
    result.condition = make_binary("and", std::move(result.condition),
                                   std::move(condition));
  }
  expect(";");
  newline();
  return result;
}

CompactProcedureDeclaration Parser::compact_procedure() {
  const Token start = peek();
  expect("procedure");
  CompactProcedureDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();

  const auto compact_literal = [&]() -> std::pair<DataType, Value> {
    if (match("true")) return {bool_type(), Value(true)};
    if (match("false")) return {bool_type(), Value(false)};
    if (at(TokenKind::String)) return {string_type(), Value(take().text)};
    const bool negative = match("-");
    if (!at(TokenKind::Integer)) {
      fail(peek(), "compact procedure field requires a bool, integer, rational, or string literal");
    }
    const Token numerator_token = take();
    ExactInt numerator;
    try {
      numerator = ExactInt::parse(numerator_token.text);
    } catch (const Error& error) {
      fail(numerator_token, error.what());
    }
    if (negative) numerator = -numerator;
    if (!match("/")) return {int_type(), Value(std::move(numerator))};
    const bool denominator_negative = match("-");
    if (!at(TokenKind::Integer)) fail(peek(), "expected rational denominator");
    const Token denominator_token = take();
    ExactInt denominator;
    try {
      denominator = ExactInt::parse(denominator_token.text);
    } catch (const Error& error) {
      fail(denominator_token, error.what());
    }
    if (denominator_negative) denominator = -denominator;
    try {
      return {rational_type(),
              Value(Rational(std::move(numerator), std::move(denominator)))};
    } catch (const Error& error) {
      fail(denominator_token, error.what());
    }
  };

  bool need_item = true;
  while (!at("&") && !at(";")) {
    if (at(TokenKind::Newline) || at(TokenKind::End)) {
      fail(peek(), "compact procedure declaration must end with ';' on the same line");
    }
    if (!need_item) expect(",");
    const Token item_start = peek();
    const std::string state_name = identifier();
    if (match(".")) {
      const std::string field_name = identifier();
      expect("=");
      auto [type, value] = compact_literal();
      result.fields.push_back(CompactFieldInitialization{
          state_name, field_name, std::move(type), std::move(value),
          item_start.line, item_start.column});
    } else {
      result.active_states.push_back(state_name);
    }
    need_item = false;
  }
  if (result.active_states.empty()) {
    fail(start, "compact procedure requires at least one initial state");
  }
  if (match("&")) {
    expect("inject");
    result.injection = identifier();
  }
  expect(";");
  newline();
  return result;
}

CompactTraceDeclaration Parser::compact_trace() {
  const Token start = peek();
  expect("trace");
  expect("@");
  CompactTraceDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.procedure = identifier();
  expect(";");
  newline();
  return result;
}

}  // namespace dtessl::internal
