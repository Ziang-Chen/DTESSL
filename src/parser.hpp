#pragma once

#include "type_parser.hpp"
#include "lowering.hpp"

namespace dtessl::internal {

// Each parser consumes the entire token sequence for its construct.
ExprPtr parse_expression(std::vector<Token> tokens, const TypeRegistry& types);
TemporalExprPtr parse_temporal(std::vector<Token> tokens, const TypeRegistry& types);
std::shared_ptr<ActionExpr> parse_action(std::vector<Token> tokens, const TypeRegistry& types);
std::vector<ComprehensionClause> parse_clauses(std::vector<Token> tokens,
                                              const TypeRegistry& types);

class Parser : private TypeParser {
 public:
  Parser(std::vector<Token> tokens, Program::Impl& program)
      : TypeParser(std::move(tokens), program.types), program_(program) {}

  void parse_declarations();

 private:
  void newline() { expect(TokenKind::Newline, "end of line"); }
  void indent() { expect(TokenKind::Indent, "an indented block"); }
  void dedent() { expect(TokenKind::Dedent, "end of indented block"); }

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

  Program::Impl& program_;
};

}  // namespace dtessl::internal
