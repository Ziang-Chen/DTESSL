#pragma once

#include "internal_ast.hpp"

namespace dtessl::internal {

// Parser-only declarations. They are consumed during lowering and never
// become members of the verified program.
struct CompactStateDeclaration {
  std::vector<std::string> names;
  std::size_t line{0};
  std::size_t column{0};
};

struct CompactTransitionDeclaration {
  struct Update {
    std::string state;
    std::string field;
    ExprPtr value;
    std::size_t line{0};
    std::size_t column{0};
  };
  std::string family;
  std::vector<std::string> from_states;
  std::vector<std::string> to_states;
  bool unordered_from{false};
  bool unordered_to{false};
  std::vector<Update> updates;
  ExprPtr condition{make_literal(Value(true))};
  std::size_t line{0};
  std::size_t column{0};
};

struct CompactFieldInitialization {
  std::string state;
  std::string field;
  DataType type;
  Value value;
  std::size_t line{0};
  std::size_t column{0};
};

struct CompactProcedureDeclaration {
  std::string name;
  std::vector<std::string> active_states;
  std::vector<CompactFieldInitialization> fields;
  std::string injection;
  std::size_t line{0};
  std::size_t column{0};
};

struct CompactTraceDeclaration {
  std::string procedure;
  std::size_t line{0};
  std::size_t column{0};
};

struct CompactDeclarations {
  std::vector<CompactStateDeclaration> states;
  std::vector<CompactTransitionDeclaration> transitions;
  std::vector<CompactProcedureDeclaration> procedures;
  std::vector<CompactTraceDeclaration> traces;
};

struct RelationMatcher {
  std::vector<StateBinding> sources;
  std::vector<RelationConstraint> constraints;
};
using RelationAlternatives = std::vector<RelationMatcher>;

void lower_state(Program::Impl& program, StateSchema schema);
StateRelationTemplate lower_state_relation(Transition parsed);
RelationAlternatives relation_alternatives(const StateRelationTemplate& plan);
RelationAlternatives conjoin(const RelationAlternatives& left, const RelationAlternatives& right,
                             std::size_t line, std::size_t column);
void lower_relation_routes(Transition& transition, RelationAlternatives alternatives,
                           const TransitionRoute& branch);
void append_route(Transition& transition, TransitionRoute route);
void lower_compact(Program::Impl& program, CompactDeclarations& declarations);
void aggregate_distributed_captures(Program::Impl& program);

}  // namespace dtessl::internal
