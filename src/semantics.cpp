#include "evaluation.hpp"
#include "type_model.hpp"
#include "value_order.hpp"
#include "program_ast.hpp"

#include <algorithm>

// Stable instantaneous semantic relations. Surface AST churn must normalize
// into these operations rather than teaching runtime or Solver a second
// comparison/membership implementation.

namespace dtessl::internal {

PropertyDecision decide_property(const PropertyUse& use,
                                 PropertyTruth truth) noexcept {
  if (truth == PropertyTruth::Satisfied) {
    return {truth, PropertyDisposition::Admit};
  }
  if (truth == PropertyTruth::Pending) {
    return {truth, PropertyDisposition::Defer};
  }
  switch (use.failure) {
    case PropertyFailure::Disable:
      return {truth, PropertyDisposition::Disable};
    case PropertyFailure::Reject:
      return {truth, PropertyDisposition::Reject};
    case PropertyFailure::Violation:
      return {truth, PropertyDisposition::RecordViolation};
    case PropertyFailure::Counterexample:
      return {truth, PropertyDisposition::Counterexample};
  }
  return {truth, PropertyDisposition::Defer};
}

PropertyTruth property_truth(bool value) noexcept {
  return value ? PropertyTruth::Satisfied : PropertyTruth::Violated;
}

PropertyDecision evaluate_instant_property(const ExprPtr& expression,
                                            Environment& environment,
                                            const PropertyUse& use) {
  if (!expression) throw Error("missing expression for Property '" + use.name + "'");
  const Value value = evaluate(expression, environment);
  if (value.kind() != Value::Kind::Bool) {
    throw Error("Property '" + use.name + "' did not evaluate to bool");
  }
  return decide_property(use, property_truth(value.as_bool()));
}

DataType verify_relation_match(Expr& expression, const DataType& left,
                               const DataType& right) {
  if (expression.text == "in" || expression.text == "~") {
    const bool set_member = right.kind == DataType::Kind::Set &&
        same_base_type(left, *right.first);
    const bool relation_row = right.kind == DataType::Kind::Relation &&
        (right.direct_relation_row
             ? same_base_type(left, right.elements.front())
             : same_base_type(
                   left, DataType(DataType::Kind::Tuple, right.elements)));
    expression.direct_relation_binding = right.kind == DataType::Kind::Relation &&
                                         right.direct_relation_row;
    if (!set_member && !relation_row) {
      throw Error("membership item type does not match finite domain row type");
    }
    return bool_type();
  }

  const bool mixed_numeric =
      (left.kind == DataType::Kind::Int || left.kind == DataType::Kind::Rational) &&
      (right.kind == DataType::Kind::Int || right.kind == DataType::Kind::Rational);
  if (!same_base_type(left, right) && !mixed_numeric) {
    throw Error("comparison operands have different types");
  }
  if ((expression.text == "<" || expression.text == "<=" ||
       expression.text == ">" || expression.text == ">=") &&
      left.kind != DataType::Kind::Int && left.kind != DataType::Kind::Rational &&
      left.kind != DataType::Kind::String) {
    throw Error("ordered comparison needs exact numeric or string operands");
  }
  return bool_type();
}

Value evaluate_relation_match(const Expr& expression, Value left, Value right) {
  if (expression.text == "=" || expression.text == "==") {
    return Value(equal_values(left, right));
  }
  if (expression.text == "!=") return Value(!equal_values(left, right));
  if (expression.text == "in" || expression.text == "~") {
    if (right.kind() == Value::Kind::StringSet) {
      return Value(right.as_string_set().values.contains(left.as_string()));
    }
    if (right.kind() == Value::Kind::Relation) {
      const ValueTuple target = expression.direct_relation_binding
                                    ? ValueTuple{{std::move(left)}}
                                    : left.as_tuple();
      return Value(relation_contains_row(right.as_relation(), target));
    }
    const auto& values = right.as_set().values;
    return Value(std::binary_search(values.begin(), values.end(), left,
                                    [](const Value& a, const Value& b) {
                                      return canonical_compare(a, b) < 0;
                                    }));
  }

  const int order = compare_values(left, right);
  if (expression.text == "<") return Value(order < 0);
  if (expression.text == "<=") return Value(order <= 0);
  if (expression.text == ">") return Value(order > 0);
  if (expression.text == ">=") return Value(order >= 0);
  throw Error("unknown relation match '" + expression.text + "'");
}

std::map<std::string, Value, std::less<>> initial_values(const State& state) {
  std::map<std::string, Value, std::less<>> result;
  for (const Field& field : state.fields) result.emplace(field.name, field.initial);
  return result;
}

void verify_invariants(const State& state,
                       const std::map<std::string, Value, std::less<>>& values,
                       std::uint64_t round) {
  Environment environment{values, nullptr, {}, round};
  for (std::size_t index = 0; index < state.invariants.size(); ++index) {
    const PropertyDecision decision = evaluate_instant_property(
        state.invariants[index], environment,
        PropertyUse{state.name + ".invariant[" + std::to_string(index) + "]",
                    PropertyScope::State, PropertyTrigger::Successor,
                    PropertyFailure::Reject});
    if (decision.disposition == PropertyDisposition::Reject) {
      throw Error("invariant failed in state '" + state.name + "'");
    }
    if (decision.disposition != PropertyDisposition::Admit) {
      throw Error("invalid state invariant Property disposition");
    }
  }
}

void validate_event(const Transition& transition, const Event& event,
                    const TypeRegistry& types) {
  if (event.fields.size() != transition.parameters.size()) {
    throw Error("event '" + event.name + "' has the wrong number of fields");
  }
  for (const Parameter& parameter : transition.parameters) {
    const auto found = event.fields.find(parameter.name);
    if (found == event.fields.end()) {
      throw Error("event '" + event.name + "' is missing field '" + parameter.name + "'");
    }
    if (!value_matches_type(found->second, *parameter.type, types)) {
      throw Error("event field '" + parameter.name + "' has the wrong type");
    }
  }
}

}  // namespace dtessl::internal
