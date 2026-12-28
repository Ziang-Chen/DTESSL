#pragma once

#include "lexer.hpp"
#include "lowering.hpp"

namespace dtessl::internal {

// Each parser consumes the entire token sequence for its construct.
ExprPtr parse_expression(std::vector<Token> tokens, const TypeRegistry& types);
TemporalExprPtr parse_temporal(std::vector<Token> tokens, const TypeRegistry& types);
std::shared_ptr<ActionExpr> parse_action(std::vector<Token> tokens, const TypeRegistry& types);
std::vector<ComprehensionClause> parse_clauses(std::vector<Token> tokens,
                                              const TypeRegistry& types);

class Parser {
 public:
  Parser(std::vector<Token> tokens, Program::Impl& program)
      : tokens_(std::move(tokens)), program_(program) {}

  void parse_declarations();

 private:
  const Token& peek() const { return tokens_[cursor_]; }
  const Token& peek(std::size_t offset) const {
    return tokens_[std::min(cursor_ + offset, tokens_.size() - 1U)];
  }
  bool at(TokenKind kind) const { return peek().kind == kind; }
  bool at(std::string_view text) const { return peek().text == text; }

  Token take() { return tokens_[cursor_++]; }
  bool match(std::string_view text) {
    if (at(text)) {
      ++cursor_;
      return true;
    }
    return false;
  }
  void expect(std::string_view text) {
    if (!match(text)) {
      fail(peek(), "expected '" + std::string(text) + "'");
    }
  }
  void expect(TokenKind kind, std::string_view description) {
    if (!at(kind)) {
      fail(peek(), "expected " + std::string(description));
    }
    ++cursor_;
  }
  std::string identifier() {
    if (!at(TokenKind::Identifier)) {
      fail(peek(), "expected identifier");
    }
    return take().text;
  }
  void newline() { expect(TokenKind::Newline, "end of line"); }
  void indent() { expect(TokenKind::Indent, "an indented block"); }
  void dedent() { expect(TokenKind::Dedent, "end of indented block"); }

  DataType type();
  Value initial_value(DataType type);
  TypeDefinition type_definition();
  RelationDeclaration relation_declaration();
  FunctionDeclaration function_declaration();
  ActionPortDeclaration action_port_declaration();
  DoDeclaration do_declaration();
  StateSchema state();
  Transition transition(bool relation_plan = false);
  TraceDeclaration trace(const std::vector<Transition>& transitions);
  ClaimDeclaration claim();
  ProcedureDeclaration procedure();
  Transition anonymous_transition(std::string_view procedure,
                                  std::size_t ordinal);
  CompactStateDeclaration compact_state();
  CompactTransitionDeclaration compact_transition();
  CompactProcedureDeclaration compact_procedure();
  CompactTraceDeclaration compact_trace();
  RelationAlternatives relation_union();
  RelationAlternatives relation_conjunction();
  RelationAlternatives relation_factor();
  ExprPtr line_expression();
  TemporalExprPtr line_temporal_expression();
  TemporalExprPtr block_temporal_expression();
  ExprPtr block_expression();
  std::shared_ptr<ActionExpr> block_action();
  std::vector<Token> take_block_tokens();
  std::vector<Token> take_line_tokens(const char* error);
  std::vector<Token> parenthesized_tokens(const Token& key, const char* description);

  struct DeclarationExtensions {
    CaptureBindings captures;
    ExprPtr optimized_score;
  };
  DeclarationExtensions declaration_extensions(bool allow_optimizer);

  std::vector<Token> tokens_;
  std::size_t cursor_{0};
  Program::Impl& program_;
};

}  // namespace dtessl::internal
