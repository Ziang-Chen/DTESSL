#pragma once

#include "expression_ast.hpp"

#include <limits>
#include <tuple>

namespace dtessl::internal {

using ActionPortRegistry =
    std::map<std::string, std::vector<DataType>, std::less<>>;

struct ActionPortDeclaration {
  std::string name;
  std::vector<DataType> parameters;
  std::size_t line{0};
  std::size_t column{0};
};

struct EffectContractExpr {
  EffectContextPolicy context{EffectContextPolicy::Inherited};
  EffectResultPolicy result{EffectResultPolicy::Opaque};
  EffectDeliveryPolicy delivery{EffectDeliveryPolicy::Unspecified};
  EffectOrderingPolicy ordering{EffectOrderingPolicy::Unspecified};
  EffectRetryPolicy retry{EffectRetryPolicy::Unspecified};
  EffectReplayPolicy replay{EffectReplayPolicy::Suppress};
  ExprPtr idempotency_key;
  ExprPtr consistency_key;
  ExprPtr ordering_key;
};

struct DoDeclaration {
  std::string name;
  std::vector<Parameter> parameters;
  std::string context;
  EffectContractExpr contract;
  std::shared_ptr<ActionExpr> body;
  std::size_t line{0};
  std::size_t column{0};
};

using DoRegistry = std::map<std::string, DoDeclaration, std::less<>>;

struct Field {
  enum class Merge { Reject, Equal, Union };
  std::string name;
  DataType type;
  Value initial;
  Merge merge{Merge::Reject};
  std::size_t line{0};
  std::size_t column{0};
};

using ContextId = std::size_t;
using StateId = std::size_t;
using TransitionId = std::size_t;
using RouteId = std::size_t;
inline constexpr std::size_t invalid_dense_id =
    std::numeric_limits<std::size_t>::max();

struct CaptureBinding {
  std::string trace;
  std::string session{"default"};

  friend bool operator<(const CaptureBinding& left,
                        const CaptureBinding& right) {
    return std::tie(left.trace, left.session) <
           std::tie(right.trace, right.session);
  }
};

using CaptureBindings = std::set<CaptureBinding>;

struct State {
  std::string name;
  std::string context;
  ContextId context_id{invalid_dense_id};
  StateId state_id{invalid_dense_id};
  bool initial{false};
  std::vector<std::string> ancestors;
  std::vector<std::string> aliases;
  std::vector<Field> fields;
  std::vector<ExprPtr> invariants;
  CaptureBindings captures;
  std::size_t line{0};
  std::size_t column{0};
};

struct StateSchemaNode {
  enum class Kind { Product, Choice, Control, Value };
  Kind kind{Kind::Product};
  std::string name;
  std::string canonical_path;
  std::vector<StateSchemaNode> children;
  std::optional<Field> value;
  std::vector<ExprPtr> invariants;
  bool product_branch{false};
  std::size_t line{0};
  std::size_t column{0};
};

struct StateSchema {
  std::string name;
  std::string context;
  bool initial{false};
  StateSchemaNode root;
  std::vector<ExprPtr> invariants;
  CaptureBindings captures;
  std::size_t line{0};
  std::size_t column{0};
};

struct Assignment {
  std::string field;
  ExprPtr value;
  std::size_t line{0};
  std::size_t column{0};
};

struct StateBinding {
  std::string state;
  std::string context;
  std::size_t line{0};
  std::size_t column{0};
  ContextId context_id{invalid_dense_id};
  StateId state_id{invalid_dense_id};
};

struct TransitionTarget {
  StateBinding binding;
  std::vector<Assignment> assignments;
};

struct RelationConstraint {
  std::string name;
  std::vector<StateBinding> pattern;
  ExprPtr condition{make_literal(Value(true))};
  std::string lexical_context;
  std::set<std::string, std::less<>> reads;
};

struct StateRelationRoute {
  std::string name;
  std::vector<StateBinding> pattern;
  ExprPtr condition{make_literal(Value(true))};
  std::string lexical_context;
};

struct StateRelationTemplate {
  std::string name;
  std::string context;
  std::vector<StateRelationRoute> routes;
  std::size_t line{0};
  std::size_t column{0};
};

struct TransitionRoute {
  std::string name;
  std::vector<StateBinding> from;
  std::vector<TransitionTarget> to;
  ExprPtr condition{make_literal(Value(true))};
  std::shared_ptr<ActionExpr> action;
  TemporalExprPtr obligation;
  std::set<std::string, std::less<>> reads;
  std::set<std::string, std::less<>> writes;
  std::string lexical_context;
  std::vector<RelationConstraint> relation_constraints;
};

struct Transition {
  std::string name;
  std::string procedure_scope;
  std::string declaration_context;
  std::string event;
  bool relation_surface{false};
  std::string optimization_scope;
  ExprPtr optimized_score;
  std::vector<Parameter> parameters;
  // RouteId is the position in this sequence after wildcard expansion.
  std::vector<TransitionRoute> routes;

  [[nodiscard]] std::string path(const TransitionRoute& route) const {
    return route.name.empty() ? name : name + "." + route.name;
  }

  CaptureBindings captures;
  std::size_t line{0};
  std::size_t column{0};
};

// An injection chooses a family. The optional route is checked after dispatch.
struct ReplayInjection {
  std::string procedure;
  TransitionInput input;
  std::string expected_path;
};

struct TraceDeclaration {
  std::string name;
  std::string root_context;
  TraceCaptureMode capture_mode{TraceCaptureMode::Static};
  std::vector<StateBinding> capture;
  std::set<std::string, std::less<>> paths;
  std::set<std::string, std::less<>> captured_procedures;
  std::optional<CaptureTemporalRule> temporal_rule;
  std::vector<std::vector<ReplayInjection>> replay;
  std::size_t line{0};
  std::size_t column{0};
};

struct ClaimDeclaration {
  enum class TargetKind { Trace, State, Procedure, Relation };
  std::string name;
  TargetKind target_kind{TargetKind::Trace};
  std::string target;
  std::vector<std::string> contexts;
  TemporalExprPtr property;
  bool count_at_most{false};
  std::string transition;
  std::uint64_t limit{0};
  std::size_t line{0};
  std::size_t column{0};
};

struct ProcedureDeclaration {
  std::string name;
  std::string initial_context;
  std::vector<StateBinding> initial_states;
  CaptureBindings captures;
  std::size_t line{0};
  std::size_t column{0};
};

const Field& find_field(const State& state, std::string_view name);
std::string state_key(std::string_view context, std::string_view field);
std::map<std::string, Value, std::less<>> local_state_values(
    const std::map<std::string, Value, std::less<>>& values,
    std::string_view context, const State& state);
std::string binding_set_text(const std::vector<StateBinding>& bindings);
std::string target_set_text(const std::vector<TransitionTarget>& targets);

struct Environment;
std::map<std::string, Value, std::less<>> initial_values(const State& state);
void verify_invariants(const State& state,
                       const std::map<std::string, Value, std::less<>>& values,
                       std::uint64_t round);
ActionPlan build_action_plan(const std::shared_ptr<ActionExpr>& action,
                             Environment& environment, const State& state,
                             const DoRegistry& dos);
void validate_event(const Transition& transition, const Event& event,
                    const TypeRegistry& types);

}  // namespace dtessl::internal
