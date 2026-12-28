#pragma once

#include "internal_ast.hpp"

namespace dtessl::internal {

// Restore a binding before its caller resumes, including lazy generators,
// early returns and exceptions. A nested binding never removes a saved slot.
class LocalBinding {
 public:
  LocalBinding(Environment& env, const std::string& name, Value item);
  LocalBinding(const LocalBinding&) = delete;
  LocalBinding& operator=(const LocalBinding&) = delete;
  ~LocalBinding();

 private:
  Environment& env_;
  decltype(Environment::locals)::iterator pos_;
  std::optional<Value> previous_;
};

Value evaluate_quantifier(const ExprPtr& expr, Environment& environment);
Value evaluate_select(const ExprPtr& expr, Environment& environment);
Value evaluate_count(const ExprPtr& expr, Environment& environment);
Value evaluate_comprehension(const ExprPtr& expr, Environment& environment);
Value evaluate_set_update(const ExprPtr& expr, Environment& environment);
Value evaluate_relation_property(const ExprPtr& expr, Environment& environment);
Value evaluate_relation_operation(const ExprPtr& expr, Environment& environment);

}  // namespace dtessl::internal
