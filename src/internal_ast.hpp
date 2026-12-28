#pragma once

// Private semantic and AST declarations shared across DTESSL's internal
// compilation units. This header lives in src/ and is never installed or
// exposed in the public C++ ABI.

#include "dtessl/backend.hpp"
#include "dtessl/dtessl.hpp"
#include "dtessl/language_service.hpp"
#include "dtessl/scratch_pool.hpp"
#include "dtessl/solver.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dtessl {
namespace internal {

std::string source_digest(std::string_view source);

struct FiniteDomainSpec {
  enum class Kind { Enumeration, IntegerRange };
  Kind kind{Kind::Enumeration};
  std::vector<Value> values;
  ExactInt begin{0};
  ExactInt stride{1};
  ExactInt end{0};

  friend bool operator==(const FiniteDomainSpec&,
                         const FiniteDomainSpec&) = default;
};

struct DataType {
  enum class Kind {
    Bool,
    Int,
    Rational,
    String,
    List,
    Set,
    Map,
    Bag,
    Tuple,
    Relation,
    Named,
    Option,
    Result,
  };

  Kind kind{Kind::Bool};
  std::string name;
  std::shared_ptr<DataType> first;
  std::shared_ptr<DataType> second;
  std::vector<DataType> elements;
  bool direct_relation_row{false};
  std::string specific_trait;
  std::shared_ptr<FiniteDomainSpec> finite_domain;

  explicit DataType(Kind value = Kind::Bool) : kind(value) {}
  DataType(Kind value, DataType nested)
      : kind(value), first(std::make_shared<DataType>(std::move(nested))) {}
  DataType(Kind value, DataType key, DataType item)
      : kind(value),
        first(std::make_shared<DataType>(std::move(key))),
        second(std::make_shared<DataType>(std::move(item))) {}
  DataType(Kind value, std::string identity)
      : kind(value), name(std::move(identity)) {}
  DataType(Kind value, std::vector<DataType> fields)
      : kind(value), elements(std::move(fields)) {}

  friend bool operator==(const DataType& left, const DataType& right) {
    if (left.kind != right.kind || left.name != right.name ||
        left.specific_trait != right.specific_trait ||
        left.direct_relation_row != right.direct_relation_row ||
        left.elements != right.elements) {
      return false;
    }
    if (static_cast<bool>(left.first) != static_cast<bool>(right.first) ||
        static_cast<bool>(left.second) != static_cast<bool>(right.second)) {
      return false;
    }
    if ((left.first && *left.first != *right.first) ||
        (left.second && *left.second != *right.second)) {
      return false;
    }
    if (static_cast<bool>(left.finite_domain) !=
        static_cast<bool>(right.finite_domain)) {
      return false;
    }
    return !left.finite_domain || *left.finite_domain == *right.finite_domain;
  }
};

inline DataType bool_type() { return DataType(DataType::Kind::Bool); }
inline DataType int_type() { return DataType(DataType::Kind::Int); }
inline DataType rational_type() { return DataType(DataType::Kind::Rational); }
inline DataType string_type() { return DataType(DataType::Kind::String); }

struct TypeField {
  std::string name;
  DataType type;
};

struct VariantConstructor {
  std::string name;
  std::optional<DataType> payload;
};

struct TypeDefinition {
  enum class Kind { Record, Variant, Newtype, Name };
  Kind kind{Kind::Record};
  std::string name;
  std::vector<TypeField> fields;
  std::vector<VariantConstructor> constructors;
  std::optional<DataType> underlying;
};

using TypeRegistry = std::map<std::string, TypeDefinition, std::less<>>;
using TypeEnvironment = std::map<std::string, DataType, std::less<>>;
using ActionPortRegistry =
    std::map<std::string, std::vector<DataType>, std::less<>>;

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

struct AnonymousRelationPattern {
  enum class Kind { Predicate, Product, Union };
  Kind kind{Kind::Predicate};
  ExprPtr predicate;
  std::vector<std::shared_ptr<AnonymousRelationPattern>> children;
};

inline ExprPtr make_literal(Value value, std::size_t line = 0,
                            std::size_t column = 0) {
  auto expr = std::make_shared<Expr>();
  expr->kind = Expr::Kind::Literal;
  expr->literal = std::move(value);
  expr->line = line;
  expr->column = column;
  return expr;
}

inline ExprPtr make_name(std::string name, std::size_t line = 0,
                         std::size_t column = 0) {
  auto expr = std::make_shared<Expr>();
  expr->kind = Expr::Kind::Name;
  expr->text = std::move(name);
  expr->line = line;
  expr->column = column;
  return expr;
}

inline ExprPtr make_unary(std::string op, ExprPtr operand) {
  auto expr = std::make_shared<Expr>();
  expr->kind = Expr::Kind::Unary;
  expr->text = std::move(op);
  expr->left = std::move(operand);
  expr->line = expr->left ? expr->left->line : 0;
  expr->column = expr->left ? expr->left->column : 0;
  return expr;
}

inline ExprPtr make_binary(std::string op, ExprPtr left, ExprPtr right) {
  auto expr = std::make_shared<Expr>();
  expr->kind = Expr::Kind::Binary;
  expr->text = std::move(op);
  expr->left = std::move(left);
  expr->right = std::move(right);
  expr->line = expr->left ? expr->left->line : 0;
  expr->column = expr->left ? expr->left->column : 0;
  return expr;
}

inline ExprPtr make_relation_match(std::string relation, ExprPtr left,
                                   ExprPtr right) {
  auto expr = std::make_shared<Expr>();
  expr->kind = Expr::Kind::RelationMatch;
  expr->text = std::move(relation);
  expr->left = std::move(left);
  expr->right = std::move(right);
  expr->line = expr->left ? expr->left->line : 0;
  expr->column = expr->left ? expr->left->column : 0;
  return expr;
}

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

struct ParsedStateDeclaration {
  StateSchema schema;
  std::vector<State> lowered_states;
};

struct Parameter {
  std::string name;
  DataType type;
  std::size_t line{0};
  std::size_t column{0};
};

struct RelationPlanMemo {
  struct KeyLess {
    bool operator()(const std::vector<std::optional<Value>>& left,
                    const std::vector<std::optional<Value>>& right) const {
      if (left.size() != right.size()) return left.size() < right.size();
      for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].has_value() != right[index].has_value()) {
          return !left[index].has_value();
        }
        if (!left[index].has_value()) continue;
        const int order = canonical_compare(*left[index], *right[index]);
        if (order != 0) return order < 0;
      }
      return false;
    }
  };

  static constexpr std::size_t max_entries = 256U;
  mutable std::mutex mutex;
  std::map<std::vector<std::optional<Value>>, Value, KeyLess> entries;
};

struct RelationDeclaration {
  std::string name;
  std::string context;
  std::vector<Parameter> parameters;
  std::vector<ComprehensionClause> clauses;
  ExprPtr derived_expression;
  DataType type;
  bool enumerable{false};
  bool cacheable{false};
  std::set<std::string, std::less<>> state_dependencies;
  std::shared_ptr<RelationPlanMemo> memo;
  std::size_t line{0};
  std::size_t column{0};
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

struct ActionPortDeclaration {
  std::string name;
  std::vector<DataType> parameters;
  std::size_t line{0};
  std::size_t column{0};
};

struct ActionExpr {
  enum class Kind { Call, DoCall, Sequence, Parallel };
  Kind kind{Kind::Call};
  std::string label;
  std::string function;
  std::vector<ExprPtr> arguments;
  std::string context;
  std::vector<std::shared_ptr<ActionExpr>> children;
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

inline TemporalExprPtr make_temporal_atom(ExprPtr atom) {
  auto result = std::make_shared<TemporalExpr>();
  result->kind = TemporalExpr::Kind::Atom;
  result->line = atom ? atom->line : 0;
  result->column = atom ? atom->column : 0;
  result->atom = std::move(atom);
  return result;
}

inline TemporalExprPtr make_temporal_unary(TemporalExpr::Kind kind,
                                           TemporalExprPtr operand) {
  auto result = std::make_shared<TemporalExpr>();
  result->kind = kind;
  result->line = operand ? operand->line : 0;
  result->column = operand ? operand->column : 0;
  result->left = std::move(operand);
  return result;
}

inline TemporalExprPtr make_temporal_binary(TemporalExpr::Kind kind,
                                            TemporalExprPtr left,
                                            TemporalExprPtr right) {
  auto result = std::make_shared<TemporalExpr>();
  result->kind = kind;
  result->line = left ? left->line : 0;
  result->column = left ? left->line : 0;
  if (left) result->column = left->column;
  result->left = std::move(left);
  result->right = std::move(right);
  return result;
}

inline TemporalExprPtr make_trace_relation_match(
    std::string relation, TemporalExprPtr subject_left,
    TemporalExprPtr subject_right) {
  auto result = make_temporal_binary(TemporalExpr::Kind::TraceRelationMatch,
                                     std::move(subject_left),
                                     std::move(subject_right));
  result->relation = std::move(relation);
  return result;
}

struct TransitionAlternative {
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
  std::string case_name;
  std::vector<StateBinding> from;
  std::vector<TransitionTarget> to;
  std::vector<TransitionAlternative> alternatives;
  ExprPtr condition{make_literal(Value(true))};
  std::shared_ptr<ActionExpr> action;
  TemporalExprPtr obligation;
  std::set<std::string, std::less<>> reads;
  std::set<std::string, std::less<>> writes;
  std::string route_context;
  std::vector<RelationConstraint> relation_constraints;
  CaptureBindings captures;
  std::size_t line{0};
  std::size_t column{0};
};

struct TraceDeclaration {
  std::string name;
  std::string root_context;
  bool has_replay{false};
  bool has_capture{false};
  TraceCaptureMode capture_mode{TraceCaptureMode::Closed};
  std::vector<StateBinding> capture;
  std::set<std::string, std::less<>> paths;
  std::set<std::string, std::less<>> captured_procedures;
  std::optional<CaptureTemporalRule> temporal_rule;
  EventTrace events;
  std::vector<std::vector<std::string>> replay_paths;
  std::vector<std::vector<std::string>> replay_procedures;
  std::vector<std::vector<std::string>> replay_transitions;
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
  std::vector<Transition> anonymous_transitions;
  CaptureBindings captures;
  std::size_t line{0};
  std::size_t column{0};
};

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
  std::string from;
  std::string to;
  std::vector<std::string> from_states;
  std::vector<std::string> to_states;
  bool unordered_from{false};
  bool unordered_to{false};
  std::shared_ptr<AnonymousRelationPattern> anonymous_relation;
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

struct RouteStateIndexBucket {
  std::vector<std::string> contexts;
  std::map<std::vector<std::string>, std::vector<std::size_t>> routes;
};

struct DenseRouteStateIndexBucket {
  std::vector<ContextId> contexts;
  std::map<std::vector<StateId>, std::vector<RouteId>> routes;
};

}  // namespace internal

struct Program::Impl {
  std::string source_digest;
  internal::TypeRegistry types;
  internal::FunctionRegistry functions;
  internal::RelationRegistry relations;
  std::map<std::string, internal::StateRelationTemplate, std::less<>>
      state_relation_templates;
  std::vector<internal::ActionPortDeclaration> action_ports;
  internal::DoRegistry dos;
  std::vector<internal::State> states;
  std::vector<internal::StateSchema> state_schemas;
  std::vector<internal::Transition> transitions;
  std::vector<internal::TraceDeclaration> traces;
  std::vector<internal::ClaimDeclaration> claims;
  std::map<std::string, internal::ProcedureDeclaration, std::less<>> procedures;
  std::map<std::string, internal::ContextId, std::less<>> context_index;
  std::vector<std::string> context_names;
  std::map<std::string, internal::StateId, std::less<>> state_index;
  std::map<std::string, internal::StateId, std::less<>> state_alias_index;
  std::vector<std::size_t> state_positions_by_id;
  RawKeyMap raw_key_map;
  std::map<std::string, internal::TransitionId, std::less<>> transition_index;
  std::map<std::string, std::vector<internal::TransitionId>, std::less<>>
      event_index;
  std::map<std::string, std::vector<internal::RouteStateIndexBucket>,
           std::less<>>
      route_state_index;
  std::vector<std::vector<internal::DenseRouteStateIndexBucket>>
      dense_route_state_index;
};

namespace internal {

extern thread_local const FunctionRegistry* active_functions;
extern thread_local const RelationRegistry* active_relations;
extern thread_local const TypeRegistry* active_types;

class FunctionScope {
 public:
  explicit FunctionScope(const FunctionRegistry& functions,
                         const RelationRegistry* relations = nullptr,
                         const TypeRegistry* types = nullptr)
      : previous_(active_functions),
        previous_relations_(active_relations),
        previous_types_(active_types) {
    active_functions = &functions;
    if (relations != nullptr) active_relations = relations;
    if (types != nullptr) active_types = types;
  }
  ~FunctionScope() {
    active_functions = previous_;
    active_relations = previous_relations_;
    active_types = previous_types_;
  }

 private:
  const FunctionRegistry* previous_;
  const RelationRegistry* previous_relations_;
  const TypeRegistry* previous_types_;
};

struct Environment {
  Environment(
      const std::map<std::string, Value, std::less<>>& state_values,
      const Event* current_event = nullptr,
      std::map<std::string, Value, std::less<>> local_values = {},
      std::uint64_t current_round = 0,
      const std::map<std::string, Value, std::less<>>* predecessor = nullptr,
      std::string context = {})
      : state(state_values),
        event(current_event),
        locals(std::move(local_values)),
        round(current_round),
        before_state(predecessor),
        lexical_context(std::move(context)) {}

  const std::map<std::string, Value, std::less<>>& state;
  const Event* event;
  std::map<std::string, Value, std::less<>> locals;
  std::uint64_t round{0};
  const std::map<std::string, Value, std::less<>>* before_state{nullptr};
  std::string lexical_context;
};

struct Fragment {
  std::vector<std::size_t> entries;
  std::vector<std::size_t> exits;
};

// Shared frontend/verifier/evaluator operations (frontend.cpp)
bool same_base_type(const DataType& left, const DataType& right);
bool static_type_constraint_accepts(const Value& value, const DataType& type,
                                    const TypeRegistry& types);
std::optional<std::vector<Value>> generate_static_constraint_domain(
    const DataType& type, const TypeRegistry& types);
const State& find_state(const Program::Impl& program, std::string_view name);
const State& find_state(const Program::Impl& program, StateId state_id);
const Field& find_field(const State& state, std::string_view name);
bool value_matches_base_type(const Value& value, const DataType& type,
                             const TypeRegistry& types);
bool value_matches_type(const Value& value, const DataType& type,
                        const TypeRegistry& types);
std::string state_key(std::string_view context, std::string_view field);
std::map<std::string, Value, std::less<>> local_state_values(
    const std::map<std::string, Value, std::less<>>& values,
    std::string_view context, const State& state);
std::string binding_set_text(const std::vector<StateBinding>& bindings);
std::string target_set_text(const std::vector<TransitionTarget>& targets);
bool is_exact_numeric(const Value& value);
Rational as_exact_rational(const Value& value);
bool equal_values(const Value& left, const Value& right);
int compare_values(const Value& left, const Value& right);
int canonical_value_order(const Value& left, const Value& right);
bool event_less(const Event& left, const Event& right);
bool transition_input_less(const TransitionInput& left,
                           const TransitionInput& right);
Value resolve_name(const std::string& name, const Environment& environment);
Value evaluate(const ExprPtr& expr, Environment& environment);
std::map<std::string, Value, std::less<>> initial_values(const State& state);
void verify_invariants(const State& state,
                       const std::map<std::string, Value, std::less<>>& values,
                       std::uint64_t round);
Fragment build_plan(const std::shared_ptr<ActionExpr>& action,
                    Environment& environment, const State& state,
                    ActionPlan& plan,
                    std::unordered_set<std::string>& labels,
                    const DoRegistry& dos, std::string label_prefix = {},
                    std::string inherited_context = {},
                    const DoDeclaration* active_do = nullptr,
                    std::set<std::string, std::less<>> expansion = {});
void validate_event(const Transition& transition, const Event& event,
                    const TypeRegistry& types);

// Instantaneous property and relation-match policy (semantics.cpp)
enum class PropertyScope { State, Transition, Trace, Procedure, Relation };
enum class PropertyTrigger { Candidate, Successor, Occurrence, Target };
enum class PropertyFailure { Disable, Reject, Violation, Counterexample };
enum class PropertyTruth { Satisfied, Violated, Pending };
enum class PropertyDisposition {
  Admit,
  Disable,
  Reject,
  RecordViolation,
  Counterexample,
  Defer,
};

struct PropertyUse {
  std::string name;
  PropertyScope scope{PropertyScope::State};
  PropertyTrigger trigger{PropertyTrigger::Target};
  PropertyFailure failure{PropertyFailure::Counterexample};
};

struct PropertyDecision {
  PropertyTruth truth{PropertyTruth::Pending};
  PropertyDisposition disposition{PropertyDisposition::Defer};
};

PropertyDecision decide_property(const PropertyUse& use,
                                 PropertyTruth truth) noexcept;
PropertyTruth property_truth(bool value) noexcept;
PropertyDecision evaluate_instant_property(const ExprPtr& expression,
                                           Environment& environment,
                                           const PropertyUse& use);
DataType verify_relation_match(Expr& expression, const DataType& left,
                               const DataType& right);
Value evaluate_relation_match(const Expr& expression, Value left, Value right);

// Lazy relation/comprehension and relation-algebra operations (relation_semantics.cpp)
using CollectionVisitor = std::function<bool(const Value&)>;

struct RelationValueKeyLess {
  bool operator()(const Value& left, const Value& right) const {
    return canonical_compare(left, right) < 0;
  }
};

Value relation_equality_key(const Value& value);
bool relation_row_less(const ValueTuple& left, const ValueTuple& right);
bool relation_contains_row(const ValueRelation& relation,
                           const ValueTuple& row);
std::vector<Value> unary_collection_values(const Value& collection);
bool relation_subset_of(const ValueRelation& left, const ValueRelation& right);
bool relation_disjoint_from(const ValueRelation& left,
                            const ValueRelation& right);
bool relation_is_functional(const ValueRelation& relation,
                            bool inverse = false);
bool relation_is_symmetric(const ValueRelation& relation);
bool relation_is_antisymmetric(const ValueRelation& relation);
bool relation_is_transitive(const ValueRelation& relation);
ValueRelation relation_transitive_closure(ValueRelation base);
bool relation_is_reflexive(const ValueRelation& relation,
                           const std::vector<Value>& domain);
bool relation_is_irreflexive(const ValueRelation& relation);
bool relation_is_acyclic(const ValueRelation& relation);
bool relation_covers_carrier(const ValueRelation& relation,
                             const std::vector<Value>& carrier,
                             std::size_t column);
bool relation_is_between_carriers(const ValueRelation& relation,
                                  const std::vector<Value>& domain,
                                  const std::vector<Value>& codomain);
bool relation_is_total_order(const ValueRelation& relation,
                             const std::vector<Value>& carrier);
bool relation_membership(const RelationDeclaration& declaration,
                         const Value& subject, Environment& environment);
bool visit_comprehension(const ExprPtr& expression, Environment& environment,
                         const CollectionVisitor& visitor, std::size_t& work);
Value materialize_relation(const RelationDeclaration& declaration,
                           Environment& environment);
bool visit_collection_expression(const ExprPtr& expression,
                                 Environment& environment,
                                 const CollectionVisitor& visitor,
                                 std::size_t& work);

// Occurrence-owned capture selection (capture_semantics.cpp)
struct CaptureSelection {
  std::set<std::string, std::less<>> occurrences;
  std::set<std::string, std::less<>> procedures;
  std::set<std::uint64_t> rounds;
  std::vector<CaptureInterval> intervals;
};

bool capture_path_matches(const StepResult& selected, std::string_view seed);
bool capture_state_matches(
    const StepResult& step,
    const std::set<std::pair<std::string, std::string>>& seeds);
bool capture_relation_matches(const TraceSnapshot& trace,
                              const StepResult& step,
                              std::string_view procedure);
bool capture_temporal_target_matches(const CaptureTemporalRule& rule,
                                     const StepResult& step);
CaptureSelection select_capture_occurrences(
    const TraceSnapshot& seeds, const std::vector<ParallelStepResult>& rounds,
    bool include_causal_predecessors, bool stream_closed);
bool capture_procedure_selected(
    const std::set<std::string, std::less<>>& procedures,
    std::string_view procedure);
bool capture_qualified_field_selected(
    const std::set<std::string, std::less<>>& procedures,
    std::string_view field);

// Finite-trace temporal evaluation (trace_semantics.cpp)
struct TemporalFrame {
  const std::map<std::string, Value, std::less<>>* state;
  std::uint64_t round;
};

using TemporalMemoKey = std::pair<const TemporalExpr*, std::size_t>;

bool evaluate_temporal(const TemporalExprPtr& expression,
                       const std::vector<TemporalFrame>& frames,
                       std::size_t position,
                       std::map<TemporalMemoKey, bool>& memo);
std::uint64_t temporal_witness_round(const TemporalExprPtr& expression,
                                     const std::vector<TemporalFrame>& frames,
                                     bool property_value,
                                     std::map<TemporalMemoKey, bool>& memo);

// Incremental ClaimMonitor compilation and transition (monitor_semantics.cpp)
enum class MonitorGoal {
  Point,
  Always,
  Eventually,
  Until,
  Within,
  WeakUntil,
  CountAtMost,
};

enum class MonitorPhase : std::uint8_t { Waiting, Satisfied, Violated };

struct ClaimMonitorState {
  MonitorPhase phase{MonitorPhase::Waiting};
  std::uint64_t counter{0};
  std::vector<std::uint8_t> since_values;

  friend bool operator==(const ClaimMonitorState&,
                         const ClaimMonitorState&) = default;
};

struct ClaimMonitorSpec {
  MonitorGoal goal{MonitorGoal::Point};
  TemporalExprPtr normalized_root;
  TemporalExprPtr left;
  TemporalExprPtr right;
  std::uint64_t bound{0};
  std::string counted_transition;
  std::map<const TemporalExpr*, std::size_t> since_slots;
};

std::optional<ClaimMonitorSpec> compile_property_monitor(
    const TemporalExprPtr& source);
ClaimMonitorSpec compile_count_monitor(std::string transition,
                                       std::uint64_t bound);
std::optional<ClaimMonitorSpec> compile_claim_monitor(
    const ClaimDeclaration& claim);
bool transition_matches(std::string_view selected, std::string_view expected);
ClaimMonitorState advance_monitor_round(
    const ClaimMonitorSpec& spec, const ClaimMonitorState& previous,
    const Engine& engine, std::span<const std::string> transitions);
ClaimMonitorState advance_monitor(const ClaimMonitorSpec& spec,
                                  const ClaimMonitorState& previous,
                                  const Engine& engine,
                                  std::string_view transition = {});
std::string monitor_key(const ClaimMonitorState& state);
bool needs_acceptance_cycle(MonitorGoal goal);
bool terminal_satisfaction(MonitorGoal goal);

}  // namespace internal
}  // namespace dtessl
