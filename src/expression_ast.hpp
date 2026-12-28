#pragma once

#include "type_model.hpp"

#include <cstdint>
#include <set>

namespace dtessl::internal {

struct Expr;
using ExprPtr = std::shared_ptr<Expr>;

struct ComprehensionClause {
  enum class Kind { Generator, Predicate };
  Kind kind{Kind::Predicate};
  std::string binding;
  ExprPtr expression;
  std::size_t line{0};
  std::size_t column{0};
};

struct MatchArm {
  std::string constructor;
  std::string binding;
  bool wildcard{false};
  ExprPtr body;
};

struct Expr {
  enum class Kind {
    Literal,
    Name,
    Unary,
    Binary,
    RelationMatch,
    Exists,
    Count,
    SetInsert,
    SetErase,
    ForAll,
    Select,
    OptionLiteral,
    NameConstruct,
    Construct,
    RecordConstruct,
    Match,
    Comprehension,
  };
  Kind kind{Kind::Literal};
  std::optional<Value> literal;
  std::string text;
  std::shared_ptr<Expr> left;
  std::shared_ptr<Expr> right;
  std::shared_ptr<Expr> third;
  std::vector<ExprPtr> children;
  std::vector<std::string> names;
  std::vector<MatchArm> arms;
  std::vector<ComprehensionClause> clauses;
  std::optional<DataType> type_argument;
  std::optional<DataType> resolved_type;
  std::size_t line{0};
  std::size_t column{0};
  bool direct_relation_binding{false};
  bool relation_expression{false};
};

ExprPtr make_expr(Expr::Kind kind, std::size_t line = 0, std::size_t column = 0);
ExprPtr make_literal(Value value, std::size_t line = 0, std::size_t column = 0);
ExprPtr make_name(std::string name, std::size_t line = 0, std::size_t column = 0);
ExprPtr make_unary(std::string op, ExprPtr operand);
ExprPtr make_binary(std::string op, ExprPtr left, ExprPtr right);
ExprPtr make_relation_match(std::string relation, ExprPtr left, ExprPtr right);

struct Parameter {
  std::string name;
  DataType type;
  std::size_t line{0};
  std::size_t column{0};
};

struct RelationPlanMemo;

struct RelationDeclaration {
  std::string name;
  std::string context;
  std::vector<Parameter> parameters;
  std::vector<ComprehensionClause> clauses;
  ExprPtr derived_expression;
  DataType type;
  bool enumerable{false};
  std::set<std::string, std::less<>> state_dependencies;
  std::shared_ptr<RelationPlanMemo> memo;
  std::size_t line{0};
  std::size_t column{0};

  void enable_memoization();
};

using RelationRegistry =
    std::map<std::string, RelationDeclaration, std::less<>>;

struct FunctionDeclaration {
  std::string name;
  std::vector<Parameter> parameters;
  DataType result;
  ExprPtr body;
  std::size_t line{0};
  std::size_t column{0};
};

using FunctionRegistry = std::map<std::string, FunctionDeclaration, std::less<>>;

struct ActionExpr {
  enum class Kind { Call, DoCall, Sequence, Parallel };
  Kind kind{Kind::Call};
  std::string label;
  std::string function;
  std::vector<ExprPtr> arguments;
  std::string context;
  std::vector<std::shared_ptr<ActionExpr>> children;
};

struct TemporalExpr {
  enum class Kind {
    Atom,
    TraceRelationMatch,
    Not,
    And,
    Or,
    Always,
    Eventually,
    Until,
    Within,
    Since
  };
  Kind kind{Kind::Atom};
  std::string relation;
  ExprPtr atom;
  std::shared_ptr<TemporalExpr> left;
  std::shared_ptr<TemporalExpr> right;
  std::uint64_t bound{0};
  std::size_t line{0};
  std::size_t column{0};
};

using TemporalExprPtr = std::shared_ptr<TemporalExpr>;

TemporalExprPtr make_temporal_atom(ExprPtr atom);
TemporalExprPtr make_temporal_unary(TemporalExpr::Kind kind, TemporalExprPtr operand);
TemporalExprPtr make_temporal_binary(TemporalExpr::Kind kind, TemporalExprPtr left,
                                     TemporalExprPtr right);
TemporalExprPtr make_trace_relation_match(std::string relation, TemporalExprPtr subject_left,
                                          TemporalExprPtr subject_right);

}  // namespace dtessl::internal
