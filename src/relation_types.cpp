#include "inference.hpp"

namespace dtessl::internal {

void Inference::require_enumerable(const ExprPtr& expr, std::string_view use) {
  if (expr->kind != Expr::Kind::Name || !active_relations) return;
  const auto relation = active_relations->find(expr->text);
  if (relation != active_relations->end() && !relation->second.enumerable) {
    throw Error(std::string(use) + " needs an enumerable relation; add finite generators");
  }
}

DataType Inference::relation_type(const ExprPtr& expr, RelationBuiltin builtin) const {
  if (expr->type_argument) throw Error("relation operation cannot take a type argument");
  const auto argument_type = [&](std::size_t index) {
    if (index >= expr->children.size()) throw Error("relation operation has too few arguments");
    require_enumerable(expr->children[index], "relation algebra");
    return infer(expr->children[index]);
  };
  const auto literal_index = [&](std::size_t index) {
    if (index >= expr->children.size() || expr->children[index]->kind != Expr::Kind::Literal ||
        !expr->children[index]->literal ||
        expr->children[index]->literal->kind() != Value::Kind::Int ||
        expr->children[index]->literal->as_exact_int().is_negative() ||
        !expr->children[index]->literal->as_exact_int().fits_int64()) {
      throw Error("relation column index must be a non-negative int literal");
    }
    return static_cast<std::size_t>(expr->children[index]->literal->as_int());
  };
  const auto unary_domain_item = [&](std::size_t index) {
    const DataType domain = argument_type(index);
    if (domain.kind == DataType::Kind::Set) return *domain.first;
    if (domain.kind == DataType::Kind::Relation && domain.elements.size() == 1U) {
      return domain.elements.front();
    }
    throw Error("relation domain must be a finite set or unary relation");
  };
  if (builtin == RelationBuiltin::Property) {
    const DataType relation = argument_type(0);
    if (relation.kind != DataType::Kind::Relation) {
      throw Error(expr->text + " requires a relation");
    }
    const bool pair_property = expr->text == "subset" || expr->text == "disjoint";
    const bool domain_property = expr->text == "reflexive" || expr->text == "equivalence" ||
                                 expr->text == "partial_order" || expr->text == "total_order";
    const bool mapping_property = expr->text == "functional" || expr->text == "injective" ||
                                  expr->text == "left_total" || expr->text == "surjective" ||
                                  expr->text == "bijective";
    if (pair_property) {
      if (expr->children.size() != 2U || argument_type(1) != relation) {
        throw Error(expr->text + " requires two relations of the same type");
      }
    } else {
      if (relation.elements.size() != 2U ||
          (!mapping_property && relation.elements[0] != relation.elements[1])) {
        throw Error(expr->text + " requires a homogeneous binary relation");
      }
      if (expr->text == "left_total" || expr->text == "surjective") {
        const std::size_t column = expr->text == "left_total" ? 0U : 1U;
        if (expr->children.size() != 2U || unary_domain_item(1) != relation.elements[column]) {
          throw Error(expr->text + " requires a matching finite carrier domain");
        }
      } else if (expr->text == "bijective") {
        if (expr->children.size() != 3U || unary_domain_item(1) != relation.elements[0] ||
            unary_domain_item(2) != relation.elements[1]) {
          throw Error("bijective requires matching domain and codomain carriers");
        }
      } else if (domain_property) {
        if (expr->children.size() != 2U || unary_domain_item(1) != relation.elements[0]) {
          throw Error(expr->text + " requires a matching finite carrier domain");
        }
      } else if (expr->children.size() != 1U) {
        throw Error(expr->text + " requires one relation argument");
      }
    }
    return bool_type();
  }
  DataType result;
  if (expr->text == "project") {
    const DataType relation = argument_type(0);
    if (relation.kind != DataType::Kind::Relation || expr->children.size() < 2U) {
      throw Error("project(relation, column...) requires a relation and columns");
    }
    std::set<std::size_t> seen;
    std::vector<DataType> projected;
    for (std::size_t index = 1; index < expr->children.size(); ++index) {
      const std::size_t column = literal_index(index);
      if (column >= relation.elements.size()) throw Error("project column is out of range");
      if (!seen.insert(column).second) throw Error("project repeats a column");
      projected.push_back(relation.elements[column]);
    }
    result = DataType(DataType::Kind::Relation, std::move(projected));
  } else if (expr->text == "domain" || expr->text == "range") {
    const DataType relation = argument_type(0);
    if (expr->children.size() != 1U || relation.kind != DataType::Kind::Relation ||
        relation.elements.size() != 2U) {
      throw Error(expr->text + " requires one binary relation");
    }
    const std::size_t column = expr->text == "domain" ? 0U : 1U;
    result =
        DataType(DataType::Kind::Relation, std::vector<DataType>{relation.elements[column]});
    result.direct_relation_row = true;
  } else if (expr->text == "identity") {
    if (expr->children.size() != 1U) {
      throw Error("identity requires one finite carrier domain");
    }
    const DataType item = unary_domain_item(0);
    result = DataType(DataType::Kind::Relation, std::vector<DataType>{item, item});
  } else if (expr->text == "product") {
    const DataType left = argument_type(0);
    const DataType right = argument_type(1);
    if (expr->children.size() != 2U || left.kind != DataType::Kind::Relation ||
        right.kind != DataType::Kind::Relation) {
      throw Error("product requires two relations");
    }
    std::vector<DataType> columns = left.elements;
    columns.insert(columns.end(), right.elements.begin(), right.elements.end());
    if (columns.size() > relation_arity_limit) {
      throw Error("relation product exceeds arity limit");
    }
    result = DataType(DataType::Kind::Relation, std::move(columns));
  } else if (expr->text == "image" || expr->text == "preimage") {
    const DataType relation = argument_type(0);
    if (expr->children.size() != 2U || relation.kind != DataType::Kind::Relation ||
        relation.elements.size() != 2U) {
      throw Error(expr->text + " requires a binary relation and domain");
    }
    const std::size_t input = expr->text == "image" ? 0U : 1U;
    const std::size_t output = expr->text == "image" ? 1U : 0U;
    if (unary_domain_item(1) != relation.elements[input]) {
      throw Error(expr->text + " domain has the wrong element type");
    }
    result =
        DataType(DataType::Kind::Relation, std::vector<DataType>{relation.elements[output]});
    result.direct_relation_row = true;
  } else if (expr->text == "inverse") {
    const DataType relation = argument_type(0);
    if (expr->children.size() != 1U || relation.kind != DataType::Kind::Relation ||
        relation.elements.size() != 2U) {
      throw Error("inverse requires one binary relation");
    }
    result = DataType(DataType::Kind::Relation,
                      std::vector<DataType>{relation.elements[1], relation.elements[0]});
  } else if (expr->text == "closure" || expr->text == "reflexive_closure") {
    const DataType relation = argument_type(0);
    if (expr->children.size() != 1U || relation.kind != DataType::Kind::Relation ||
        relation.elements.size() != 2U || relation.elements[0] != relation.elements[1]) {
      throw Error(expr->text + " requires one homogeneous binary relation");
    }
    result = relation;
  } else if (expr->text == "compose") {
    const DataType left = argument_type(0);
    const DataType right = argument_type(1);
    if (expr->children.size() != 2U || left.kind != DataType::Kind::Relation ||
        right.kind != DataType::Kind::Relation || left.elements.size() != 2U ||
        right.elements.size() != 2U || left.elements[1] != right.elements[0]) {
      throw Error("compose requires compatible binary relations");
    }
    result = DataType(DataType::Kind::Relation,
                      std::vector<DataType>{left.elements[0], right.elements[1]});
  } else if (expr->text == "join") {
    if (expr->children.size() != 4U) {
      throw Error("join(left, leftColumn, right, rightColumn) needs four arguments");
    }
    const DataType left = argument_type(0);
    const std::size_t left_column = literal_index(1);
    const DataType right = argument_type(2);
    const std::size_t right_column = literal_index(3);
    if (left.kind != DataType::Kind::Relation || right.kind != DataType::Kind::Relation ||
        left_column >= left.elements.size() || right_column >= right.elements.size() ||
        left.elements[left_column] != right.elements[right_column]) {
      throw Error("join columns are out of range or have different types");
    }
    std::vector<DataType> joined = left.elements;
    joined.insert(joined.end(), right.elements.begin(), right.elements.end());
    result = DataType(DataType::Kind::Relation, std::move(joined));
  } else {
    const DataType left = argument_type(0);
    const DataType right = argument_type(1);
    if (expr->children.size() != 2U || left.kind != DataType::Kind::Relation || left != right) {
      throw Error(expr->text + " requires two relations of the same type");
    }
    result = left;
  }
  return result;
}

}  // namespace dtessl::internal
