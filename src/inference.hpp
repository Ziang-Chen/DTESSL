#pragma once

#include "internal_ast.hpp"
#include "relation_builtins.hpp"

namespace dtessl::internal {

// All references live for one recursive inference call. Only binders create
// a new local environment. Siblings always see the enclosing scope.
struct Inference {
  const TypeEnvironment& state;
  const TypeEnvironment& event;
  const TypeEnvironment& locals;
  const TypeRegistry& types;

  DataType infer(const ExprPtr& expr) const;

 private:
  DataType infer(const ExprPtr& expr, const TypeEnvironment& scope) const {
    return Inference{state, event, scope, types}.infer(expr);
  }

  DataType dispatch(const ExprPtr& expr) const;
  DataType name_type(const ExprPtr& expr) const;
  DataType binding_type(const ExprPtr& expr) const;
  DataType comprehension_type(const ExprPtr& expr) const;
  DataType logical_name_type(const ExprPtr& expr) const;
  DataType record_type(const ExprPtr& expr) const;
  DataType construct_type(const ExprPtr& expr) const;
  DataType match_type(const ExprPtr& expr) const;
  DataType relation_type(const ExprPtr& expr, RelationBuiltin builtin) const;
  static void require_enumerable(const ExprPtr& expr, std::string_view use);
};

}  // namespace dtessl::internal
