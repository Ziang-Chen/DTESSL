#pragma once

#include "expression_ast.hpp"

namespace dtessl::internal {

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

Value resolve_name(const std::string& name, const Environment& environment);
Value evaluate(const ExprPtr& expr, Environment& environment);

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

}  // namespace dtessl::internal
