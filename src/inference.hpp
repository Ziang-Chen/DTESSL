#pragma once

#include "environment.hpp"
#include "type_model.hpp"
#include "relation_builtins.hpp"

namespace dtessl::internal {

DataType infer_type(const ExprPtr& expr, const TypeEnvironment& state,
                    const TypeEnvironment& event, const TypeEnvironment& locals,
                    const TypeRegistry& types);
TypeEnvironment lexical_context_types(const TypeEnvironment& state, std::string_view context,
                                      std::size_t line, std::size_t column);
void verify_temporal_expression(const TemporalExprPtr& expression, const TypeEnvironment& state,
                                const TypeRegistry& types);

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
