#include "inference.hpp"

namespace dtessl::internal {

namespace {

DataType relation_row_type(const DataType& domain) {
  return domain.direct_relation_row ? domain.elements.front()
                                    : DataType(DataType::Kind::Tuple, domain.elements);
}

}  // namespace

DataType Inference::binding_type(const ExprPtr& expr) const {
  const bool select = expr->kind == Expr::Kind::Select;
  require_enumerable(expr->left, select ? "select" : "quantifier");
  const auto domain = infer(expr->left);
  DataType item;
  if (domain.kind == DataType::Kind::Relation) {
    expr->direct_relation_binding = domain.direct_relation_row;
    item = relation_row_type(domain);
  } else if (!select && domain.kind == DataType::Kind::Set) {
    item = *domain.first;
  } else {
    throw Error(select ? "select needs a finite relation domain"
                       : "quantifier needs a finite set or relation domain");
  }
  auto scope = locals;
  scope.insert_or_assign(expr->text, item);
  if (infer(expr->right, scope).kind != DataType::Kind::Bool) {
    throw Error(select ? "select predicate must be bool" : "quantifier predicate must be bool");
  }
  if (!select) return bool_type();
  if (expr->children.empty()) throw Error("select requires a lexicographic score");
  for (const ExprPtr& score : expr->children) {
    const DataType score_type = infer(score, scope);
    const bool logical_name = score_type.kind == DataType::Kind::Named &&
                              types.at(score_type.name).kind == TypeDefinition::Kind::Name;
    if (score_type.kind != DataType::Kind::Bool && score_type.kind != DataType::Kind::Int &&
        score_type.kind != DataType::Kind::Rational &&
        score_type.kind != DataType::Kind::String && !logical_name) {
      throw Error("select lex score must be bool, exact numeric, string, or name");
    }
  }
  return DataType(DataType::Kind::Option, item);
}

DataType Inference::comprehension_type(const ExprPtr& expr) const {
  if (expr->text == "set_union") {
    if (expr->children.empty()) throw Error("set union comprehension has no branches");
    std::optional<DataType> result;
    for (const ExprPtr& branch : expr->children) {
      const DataType branch_type = infer(branch);
      if (branch_type.kind != DataType::Kind::Set) {
        throw Error("set union comprehension branch is not a set");
      }
      if (!result)
        result = branch_type;
      else if (*result != branch_type) {
        throw Error("set union comprehension branches have different element types");
      }
    }
    return *result;
  }
  TypeEnvironment scope = locals;
  for (const ComprehensionClause& clause : expr->clauses) {
    if (clause.kind == ComprehensionClause::Kind::Generator) {
      const DataType domain = infer(clause.expression, scope);
      DataType item;
      if (domain.kind == DataType::Kind::Set) {
        item = *domain.first;
      } else if (domain.kind == DataType::Kind::Relation) {
        item = relation_row_type(domain);
      } else {
        throw Error("comprehension generator needs a finite set or relation", clause.line,
                    clause.column);
      }
      scope.insert_or_assign(clause.binding, std::move(item));
    } else if (infer(clause.expression, scope).kind != DataType::Kind::Bool) {
      throw Error("comprehension filter must be bool", clause.line, clause.column);
    }
  }
  const DataType projection = infer(expr->left, scope);
  DataType result;
  if (expr->text == "set") {
    result = DataType(DataType::Kind::Set, projection);
  } else {
    std::vector<DataType> columns = projection.kind == DataType::Kind::Tuple
                                        ? projection.elements
                                        : std::vector<DataType>{projection};
    result = DataType(DataType::Kind::Relation, std::move(columns));
    result.direct_relation_row = projection.kind != DataType::Kind::Tuple;
  }
  return result;
}

}  // namespace dtessl::internal
