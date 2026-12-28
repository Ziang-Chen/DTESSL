#include "parser.hpp"
#include "internal_ast.hpp"

namespace dtessl::internal {

Parser::Parser(std::vector<Token> tokens, Program::Impl& program)
    : TypeParser(std::move(tokens), program.types), program_(program) {}

std::vector<Token> Parser::take_block_tokens() {
  newline();
  indent();
  std::vector<Token> result;
  int nested = 0;
  while (!(at(TokenKind::Dedent) && nested == 0)) {
    if (at(TokenKind::End)) fail(peek(), "unterminated block");
    Token token = take();
    if (token.kind == TokenKind::Indent) {
      ++nested;
    } else if (token.kind == TokenKind::Dedent) {
      --nested;
    } else if (token.kind != TokenKind::Newline) {
      result.push_back(std::move(token));
    }
  }
  dedent();
  return result;
}

std::vector<Token> Parser::take_line_tokens(const char* error) {
  std::vector<Token> flat;
  while (!at(TokenKind::Newline)) {
    if (at(TokenKind::End)) fail(peek(), error);
    flat.push_back(take());
  }
  newline();
  return flat;
}

std::vector<Token> Parser::parenthesized_tokens(const Token& key, const char* description) {
  expect("(");
  std::vector<Token> tokens;
  std::size_t depth = 1U;
  while (depth != 0U) {
    if (at(TokenKind::End) || at(TokenKind::Newline)) {
      fail(key, std::string("unterminated ") + description);
    }
    Token token = take();
    if (token.text == "(") ++depth;
    else if (token.text == ")") --depth;
    if (depth != 0U) tokens.push_back(std::move(token));
  }
  if (tokens.empty()) fail(key, std::string(description) + " cannot be empty");
  return tokens;
}

ExprPtr Parser::line_expression() {
  return parse_expression(take_line_tokens("expected end of line"), types_);
}

TemporalExprPtr Parser::line_temporal_expression() {
  return parse_temporal(take_line_tokens("expected end of temporal expression"), types_);
}

TemporalExprPtr Parser::block_temporal_expression() {
  return parse_temporal(take_block_tokens(), types_);
}

ExprPtr Parser::block_expression() {
  return parse_expression(take_block_tokens(), types_);
}

std::shared_ptr<ActionExpr> Parser::block_action() {
  return parse_action(take_block_tokens(), types_);
}

Parser::DeclarationExtensions Parser::declaration_extensions(
    bool allow_optimizer) {
  DeclarationExtensions result;
  expect("[");
  bool first = true;
  while (!at("]")) {
    if (!first) expect(",");
    first = false;
    const Token key_token = peek();
    const std::string key = identifier();
    expect("=");
    if (key == "capture") {
      do {
        CaptureBinding binding;
        binding.trace = identifier();
        if (match("/")) binding.session = identifier();
        if (!result.captures.insert(binding).second) {
          fail(key_token, "capture extension repeats Trace/Session target");
        }
      } while (match("|"));
      continue;
    }
    if (key == "optimized_score") {
      if (!allow_optimizer) {
        fail(key_token, "optimized_score is valid only on a transition");
      }
      if (result.optimized_score) {
        fail(key_token, "extension repeats optimized_score");
      }
      std::vector<Token> expression_tokens;
      std::size_t depth = 0U;
      while (!(depth == 0U && (at(",") || at("]")))) {
        if (at(TokenKind::End) || at(TokenKind::Newline)) {
          fail(key_token, "unterminated optimized_score extension");
        }
        Token token = take();
        if (token.text == "(" || token.text == "[" || token.text == "{") {
          ++depth;
        } else if (token.text == ")" || token.text == "]" || token.text == "}") {
          if (depth == 0U) fail(token, "unbalanced optimized_score extension");
          --depth;
        }
        expression_tokens.push_back(std::move(token));
      }
      if (expression_tokens.empty()) {
        fail(key_token, "optimized_score needs an expression");
      }
      result.optimized_score = parse_expression(std::move(expression_tokens), types_);
      continue;
    }
    fail(key_token, "unknown declaration extension '" + key + "'");
  }
  expect("]");
  if (first) fail(peek(), "declaration extension cannot be empty");
  return result;
}

void Parser::parse_declarations() {
  CompactDeclarations compact;
  while (!at(TokenKind::End)) {
    if (at(TokenKind::Newline)) {
      take();
    } else if (at("record") || at("variant") || at("enum") || at("newtype") ||
               at("name")) {
      TypeDefinition definition = type_definition();
      if (program_.types.contains(definition.name)) {
        fail(peek(), "duplicate type '" + definition.name + "'");
      }
      program_.types.emplace(definition.name, std::move(definition));
    } else if (at("port")) {
      program_.action_ports.push_back(action_port_declaration());
    } else if (at("do")) {
      DoDeclaration declaration = do_declaration();
      if (!program_.dos.emplace(declaration.name, std::move(declaration)).second) {
        fail(peek(), "duplicate do declaration");
      }
    } else if (at("function")) {
      FunctionDeclaration function = function_declaration();
      if (!program_.functions.emplace(function.name, std::move(function)).second) {
        fail(peek(), "duplicate function declaration");
      }
    } else if (at("relation")) {
      std::size_t lookahead = 1U;
      const bool has_name = peek(lookahead).kind == TokenKind::Identifier;
      if (has_name) ++lookahead;
      if (peek(lookahead).text == "@") lookahead += 2U;
      const bool state_relation = has_name && peek(lookahead).text == ":" &&
          peek(lookahead + 1U).kind == TokenKind::Newline;
      if (state_relation) {
        auto relation = lower_state_relation(transition(true));
        if (program_.relations.contains(relation.name) ||
            program_.state_relation_templates.contains(relation.name)) {
          fail(peek(), "duplicate relation declaration");
        }
        program_.state_relation_templates.emplace(relation.name, std::move(relation));
      } else {
        RelationDeclaration relation = relation_declaration();
        if (program_.state_relation_templates.contains(relation.name) ||
            !program_.relations.emplace(relation.name, std::move(relation)).second) {
          fail(peek(), "duplicate relation declaration");
        }
      }
    } else if (at("state")) {
      if (peek(2).text == "," || peek(2).text == ";") {
        compact.states.push_back(compact_state());
      } else {
        lower_state(program_, state());
      }
    } else if (at("trans")) {
      compact.transitions.push_back(compact_transition());
    } else if (at("transition")) {
      program_.transitions.push_back(transition());
    } else if (at("procedure")) {
      if (peek(2).text != "@") {
        compact.procedures.push_back(compact_procedure());
      } else {
        ProcedureDeclaration declaration = procedure();
        if (!program_.procedures.emplace(declaration.name, std::move(declaration)).second) {
          fail(peek(), "duplicate procedure declaration");
        }
      }
    } else if (at("trace")) {
      if (peek(1).text == "@") {
        compact.traces.push_back(compact_trace());
      } else {
        program_.traces.push_back(trace(program_.transitions));
      }
    } else if (at("Claim")) {
      program_.claims.push_back(claim());
    } else {
      fail(peek(), "expected type, name, relation, port, do, function, state, trans, transition, procedure, trace, or Claim declaration");
    }
  }
  lower_compact(program_, compact);
  aggregate_distributed_captures(program_);
}

}  // namespace dtessl::internal
