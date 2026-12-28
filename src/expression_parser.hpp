#pragma once

#include "expression_ast.hpp"
#include "lexer.hpp"

namespace dtessl::internal {

// Each parser consumes the entire token sequence for its construct.
ExprPtr parse_expression(std::vector<Token> tokens, const TypeRegistry& types);
TemporalExprPtr parse_temporal(std::vector<Token> tokens, const TypeRegistry& types);
std::shared_ptr<ActionExpr> parse_action(std::vector<Token> tokens, const TypeRegistry& types);
std::vector<ComprehensionClause> parse_clauses(std::vector<Token> tokens,
                                              const TypeRegistry& types);

}  // namespace dtessl::internal
