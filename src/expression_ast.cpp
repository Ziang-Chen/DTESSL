#include "expression_ast.hpp"

namespace dtessl::internal {

ExprPtr make_expr(Expr::Kind kind, std::size_t line, std::size_t column) {
  auto expr = std::make_shared<Expr>();
  expr->kind = kind;
  expr->line = line;
  expr->column = column;
  return expr;
}

ExprPtr make_literal(Value value, std::size_t line, std::size_t column) {
  auto expr = make_expr(Expr::Kind::Literal, line, column);
  expr->literal = std::move(value);
  return expr;
}

ExprPtr make_name(std::string name, std::size_t line, std::size_t column) {
  auto expr = make_expr(Expr::Kind::Name, line, column);
  expr->text = std::move(name);
  return expr;
}

namespace {

ExprPtr make_operator(Expr::Kind kind, std::string op, ExprPtr left, ExprPtr right) {
  auto expr = make_expr(kind, left ? left->line : 0, left ? left->column : 0);
  expr->text = std::move(op);
  expr->left = std::move(left);
  expr->right = std::move(right);
  return expr;
}

}  // namespace

ExprPtr make_unary(std::string op, ExprPtr operand) {
  return make_operator(Expr::Kind::Unary, std::move(op), std::move(operand), nullptr);
}

ExprPtr make_binary(std::string op, ExprPtr left, ExprPtr right) {
  return make_operator(Expr::Kind::Binary, std::move(op), std::move(left), std::move(right));
}

ExprPtr make_relation_match(std::string relation, ExprPtr left, ExprPtr right) {
  return make_operator(Expr::Kind::RelationMatch, std::move(relation), std::move(left),
                       std::move(right));
}

TemporalExprPtr make_temporal_atom(ExprPtr atom) {
  auto result = std::make_shared<TemporalExpr>();
  result->kind = TemporalExpr::Kind::Atom;
  result->line = atom ? atom->line : 0;
  result->column = atom ? atom->column : 0;
  result->atom = std::move(atom);
  return result;
}

TemporalExprPtr make_temporal_unary(TemporalExpr::Kind kind, TemporalExprPtr operand) {
  return make_temporal_binary(kind, std::move(operand), nullptr);
}

TemporalExprPtr make_temporal_binary(TemporalExpr::Kind kind, TemporalExprPtr left,
                                     TemporalExprPtr right) {
  auto result = std::make_shared<TemporalExpr>();
  result->kind = kind;
  result->line = left ? left->line : 0;
  result->column = left ? left->column : 0;
  result->left = std::move(left);
  result->right = std::move(right);
  return result;
}

TemporalExprPtr make_trace_relation_match(std::string relation, TemporalExprPtr subject_left,
                                          TemporalExprPtr subject_right) {
  auto result = make_temporal_binary(TemporalExpr::Kind::TraceRelationMatch,
                                     std::move(subject_left), std::move(subject_right));
  result->relation = std::move(relation);
  return result;
}

}  // namespace dtessl::internal
