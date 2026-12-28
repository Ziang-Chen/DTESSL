#pragma once

#include "environment.hpp"

#include <functional>

namespace dtessl::internal {

// A visitor that returns true stops enumeration, including nested generators.
using CollectionVisitor = std::function<bool(const Value&)>;

bool relation_contains_row(const ValueRelation& relation,
                           const ValueTuple& row);
bool relation_membership(const RelationDeclaration& declaration,
                         const Value& subject, Environment& environment);
// The producer owns its locals. A visitor evaluates its predicate and score
// in the enclosing scope while the generator is suspended.
bool visit_comprehension(const ExprPtr& expression, Environment environment,
                         const CollectionVisitor& visitor, std::size_t& work);
Value materialize_relation(const RelationDeclaration& declaration,
                           Environment& environment);
bool visit_collection_expression(const ExprPtr& expression,
                                 Environment& environment,
                                 const CollectionVisitor& visitor,
                                 std::size_t& work);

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
