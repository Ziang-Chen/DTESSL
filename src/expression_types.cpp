#include "verification.hpp"

#include <charconv>

namespace dtessl::internal {

namespace {

DataType value_type(const Value& value) {
  switch (value.kind()) {
    case Value::Kind::Bool: return bool_type();
    case Value::Kind::Int: return int_type();
    case Value::Kind::Rational: return rational_type();
    case Value::Kind::String: return string_type();
    case Value::Kind::StringSet:
      return DataType(DataType::Kind::Set, string_type());
    case Value::Kind::List:
      if (value.as_list().values.empty()) throw Error("cannot infer empty list type");
      return DataType(DataType::Kind::List, value_type(value.as_list().values.front()));
    case Value::Kind::Set:
      if (value.as_set().values.empty()) throw Error("cannot infer empty set type");
      return DataType(DataType::Kind::Set, value_type(value.as_set().values.front()));
    case Value::Kind::Map:
      if (value.as_map().entries.empty()) throw Error("cannot infer empty map type");
      return DataType(DataType::Kind::Map, value_type(value.as_map().entries.front().first),
                      value_type(value.as_map().entries.front().second));
    case Value::Kind::Bag:
      if (value.as_bag().entries.empty()) throw Error("cannot infer empty bag type");
      return DataType(DataType::Kind::Bag, value_type(value.as_bag().entries.front().first));
    case Value::Kind::Record:
      return DataType(DataType::Kind::Named, value.as_record().type_id);
    case Value::Kind::Variant:
      if (value.as_variant().type_id.starts_with("option<") ||
          value.as_variant().type_id.starts_with("result<")) {
        throw Error("structural variant type needs its declared context");
      }
      return DataType(DataType::Kind::Named, value.as_variant().type_id);
    case Value::Kind::Newtype:
      return DataType(DataType::Kind::Named, value.as_newtype().type_id);
    case Value::Kind::Name:
      return DataType(DataType::Kind::Named, value.as_name().type_id);
    case Value::Kind::Tuple: {
      std::vector<DataType> elements;
      elements.reserve(value.as_tuple().fields.size());
      for (const Value& field : value.as_tuple().fields) elements.push_back(value_type(field));
      return DataType(DataType::Kind::Tuple, std::move(elements));
    }
    case Value::Kind::Relation: {
      if (value.as_relation().rows.empty()) throw Error("cannot infer empty relation type");
      std::vector<DataType> elements;
      for (const Value& field : value.as_relation().rows.front().fields) {
        elements.push_back(value_type(field));
      }
      return DataType(DataType::Kind::Relation, std::move(elements));
    }
  }
  throw Error("invalid value kind");
}

DataType infer_type_impl(const ExprPtr& expr, const TypeEnvironment& state,
                         const TypeEnvironment& event, TypeEnvironment locals,
                         const TypeRegistry& types) {
  if (!expr) throw Error("missing expression");
  switch (expr->kind) {
    case Expr::Kind::Literal: return value_type(*expr->literal);
    case Expr::Kind::Name: {
      if (expr->text == "round") return int_type();
      std::string path = expr->text;
      bool before = false;
      if (path.starts_with("before.")) {
        before = true;
        path.erase(0, 7);
      }
      std::size_t cursor = 0;
      auto next_component = [&]() {
        const std::size_t dot = path.find('.', cursor);
        std::string component = path.substr(cursor, dot == std::string::npos ? dot : dot - cursor);
        cursor = dot == std::string::npos ? path.size() : dot + 1U;
        return component;
      };
      std::string root;
      DataType current;
      bool found_root = false;
      root = next_component();
      if (!before) {
        if (const auto found = locals.find(root); found != locals.end()) {
          current = found->second;
          found_root = true;
        } else if (const auto found = event.find(root); found != event.end()) {
          current = found->second;
          found_root = true;
        }
      }
      if (!found_root) {
        // State keys may themselves be qualified (for example
        // scheduler.phase). Prefer the longest matching key before treating
        // the remaining components as record projections.
        cursor = 0;
        std::size_t matched = 0;
        for (const auto& [key, type] : state) {
          if (path == key || (path.starts_with(key) && path.size() > key.size() &&
                              path[key.size()] == '.')) {
            if (key.size() > matched) {
              matched = key.size();
              root = key;
              current = type;
              found_root = true;
            }
          }
        }
        if (found_root) cursor = matched == path.size() ? path.size() : matched + 1U;
      }
      if (!found_root && !before && path == root && active_relations != nullptr) {
        if (const auto relation = active_relations->find(root);
            relation != active_relations->end()) {
          return relation->second.type;
        }
      }
      if (!found_root) throw Error("unknown value '" + root + "'");
      while (cursor < path.size()) {
        const std::string field_name = next_component();
        if (current.kind == DataType::Kind::Tuple) {
          std::size_t index = 0;
          const auto parsed = std::from_chars(field_name.data(),
                                              field_name.data() + field_name.size(), index);
          if (parsed.ec != std::errc{} || parsed.ptr != field_name.data() + field_name.size() ||
              index >= current.elements.size()) {
            throw Error("tuple index '" + field_name + "' is out of range");
          }
          // Copy out before replacing current: the selected element is owned
          // by current.elements and would otherwise be invalidated mid-copy.
          DataType selected = current.elements[index];
          current = std::move(selected);
          continue;
        }
        if (current.kind != DataType::Kind::Named) {
          throw Error("field access requires a record or tuple value");
        }
        const TypeDefinition& definition = types.at(current.name);
        if (definition.kind != TypeDefinition::Kind::Record) {
          throw Error("field access requires a record value");
        }
        const auto field = std::find_if(definition.fields.begin(), definition.fields.end(),
                                        [&](const TypeField& item) {
                                          return item.name == field_name;
                                        });
        if (field == definition.fields.end()) {
          throw Error("record '" + definition.name + "' has no field '" + field_name + "'");
        }
        current = field->type;
      }
      return current;
    }
    case Expr::Kind::Unary: {
      const DataType operand = infer_type(expr->left, state, event, std::move(locals), types);
      if (expr->text == "not") {
        if (operand.kind != DataType::Kind::Bool) throw Error("not requires bool");
        return bool_type();
      }
      if (operand.kind != DataType::Kind::Int && operand.kind != DataType::Kind::Rational) {
        throw Error("numeric negation requires int or rational");
      }
      return operand;
    }
    case Expr::Kind::Binary: {
      const DataType left = infer_type(expr->left, state, event, locals, types);
      const DataType right = infer_type(expr->right, state, event, std::move(locals), types);
      if (expr->text == "and" || expr->text == "or" || expr->text == "->") {
        if (left.kind != DataType::Kind::Bool || right.kind != DataType::Kind::Bool) {
          throw Error("logical operators need bool operands");
        }
        return bool_type();
      }
      if (expr->text == "+" || expr->text == "-" || expr->text == "*" ||
          expr->text == "/") {
        const bool left_numeric = left.kind == DataType::Kind::Int ||
                                  left.kind == DataType::Kind::Rational;
        const bool right_numeric = right.kind == DataType::Kind::Int ||
                                   right.kind == DataType::Kind::Rational;
        if (!left_numeric || !right_numeric) {
          throw Error("arithmetic operators need exact numeric operands");
        }
        if (expr->text != "/" && left.kind == DataType::Kind::Int &&
            right.kind == DataType::Kind::Int) return int_type();
        return rational_type();
      }
      throw Error("unknown binary operator '" + expr->text + "'");
    }
    case Expr::Kind::RelationMatch: {
      const DataType left = infer_type(expr->left, state, event, locals, types);
      const DataType right = infer_type(expr->right, state, event, std::move(locals), types);
      return verify_relation_match(*expr, left, right);
    }
    case Expr::Kind::Exists:
    case Expr::Kind::ForAll: {
      if (expr->left->kind == Expr::Kind::Name && active_relations != nullptr) {
        if (const auto relation = active_relations->find(expr->left->text);
            relation != active_relations->end() && !relation->second.enumerable) {
          throw Error("quantifier needs an enumerable relation; add finite generators");
        }
      }
      const DataType domain = infer_type(expr->left, state, event, locals, types);
      if (domain.kind == DataType::Kind::Set) {
        locals.insert_or_assign(expr->text, *domain.first);
      } else if (domain.kind == DataType::Kind::Relation) {
        expr->direct_relation_binding = domain.direct_relation_row;
        locals.insert_or_assign(
            expr->text, domain.direct_relation_row
                            ? domain.elements.front()
                            : DataType(DataType::Kind::Tuple, domain.elements));
      } else {
        throw Error("quantifier needs a finite set or relation domain");
      }
      if (infer_type(expr->right, state, event, std::move(locals), types).kind !=
          DataType::Kind::Bool) {
        throw Error("quantifier predicate must be bool");
      }
      return bool_type();
    }
    case Expr::Kind::Count:
      if (const DataType collection = infer_type(expr->left, state, event, std::move(locals), types);
          collection.kind != DataType::Kind::List && collection.kind != DataType::Kind::Set &&
          collection.kind != DataType::Kind::Map && collection.kind != DataType::Kind::Bag &&
          collection.kind != DataType::Kind::Relation) {
        throw Error("count needs a finite collection");
      }
      return int_type();
    case Expr::Kind::Select: {
      if (expr->left->kind == Expr::Kind::Name && active_relations != nullptr) {
        if (const auto relation = active_relations->find(expr->left->text);
            relation != active_relations->end() && !relation->second.enumerable) {
          throw Error("select needs an enumerable relation; add finite generators");
        }
      }
      const DataType domain = infer_type(expr->left, state, event, locals, types);
      if (domain.kind != DataType::Kind::Relation) {
        throw Error("select needs a finite relation domain");
      }
      expr->direct_relation_binding = domain.direct_relation_row;
      const DataType row_type = domain.direct_relation_row
                                    ? domain.elements.front()
                                    : DataType(DataType::Kind::Tuple, domain.elements);
      locals.insert_or_assign(expr->text, row_type);
      if (infer_type(expr->right, state, event, locals, types).kind !=
          DataType::Kind::Bool) {
        throw Error("select predicate must be bool");
      }
      if (expr->children.empty()) throw Error("select requires a lexicographic score");
      for (const ExprPtr& score : expr->children) {
        const DataType score_type = infer_type(score, state, event, locals, types);
        const bool logical_name = score_type.kind == DataType::Kind::Named &&
            types.at(score_type.name).kind == TypeDefinition::Kind::Name;
        if (score_type.kind != DataType::Kind::Bool &&
            score_type.kind != DataType::Kind::Int &&
            score_type.kind != DataType::Kind::Rational &&
            score_type.kind != DataType::Kind::String && !logical_name) {
          throw Error("select lex score must be bool, exact numeric, string, or name");
        }
      }
      DataType result(DataType::Kind::Option, row_type);
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::OptionLiteral: {
      if (expr->children.empty()) {
        throw Error("empty option [] requires an expected [T] type");
      }
      if (expr->children.size() != 1U) throw Error("option literal has too many values");
      DataType result(DataType::Kind::Option,
                      infer_type(expr->children.front(), state, event, locals, types));
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::NameConstruct: {
      if (expr->children.size() != 1U ||
          expr->children.front()->kind != Expr::Kind::Literal ||
          !expr->children.front()->literal ||
          expr->children.front()->literal->kind() != Value::Kind::String) {
        throw Error("name constructor '" + expr->text + "' requires one static atom");
      }
      const auto definition = types.find(expr->text);
      if (definition == types.end() || definition->second.kind != TypeDefinition::Kind::Name) {
        throw Error("unknown name type '" + expr->text + "'");
      }
      DataType result(DataType::Kind::Named, expr->text);
      if (expr->type_argument) {
        result.elements = expr->type_argument->kind == DataType::Kind::Tuple
                              ? expr->type_argument->elements
                              : std::vector<DataType>{*expr->type_argument};
      }
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::SetInsert:
    case Expr::Kind::SetErase: {
      const DataType collection = infer_type(expr->left, state, event, locals, types);
      if (collection.kind != DataType::Kind::Set ||
          infer_type(expr->right, state, event, std::move(locals), types) != *collection.first) {
        throw Error("insert/erase item type must match finite set element type");
      }
      return collection;
    }
    case Expr::Kind::Comprehension: {
      if (expr->text == "set_union") {
        if (expr->children.empty()) throw Error("set union comprehension has no branches");
        std::optional<DataType> result;
        for (const ExprPtr& branch : expr->children) {
          const DataType branch_type = infer_type(branch, state, event, locals, types);
          if (branch_type.kind != DataType::Kind::Set) {
            throw Error("set union comprehension branch is not a set");
          }
          if (!result) result = branch_type;
          else if (*result != branch_type) {
            throw Error("set union comprehension branches have different element types");
          }
        }
        expr->resolved_type = *result;
        return *result;
      }
      TypeEnvironment scope = std::move(locals);
      for (const ComprehensionClause& clause : expr->clauses) {
        if (clause.kind == ComprehensionClause::Kind::Generator) {
          const DataType domain = infer_type(clause.expression, state, event, scope, types);
          DataType item;
          if (domain.kind == DataType::Kind::Set) {
            item = *domain.first;
          } else if (domain.kind == DataType::Kind::Relation) {
            item = domain.direct_relation_row
                       ? domain.elements.front()
                       : DataType(DataType::Kind::Tuple, domain.elements);
          } else {
            throw Error("comprehension generator needs a finite set or relation",
                        clause.line, clause.column);
          }
          scope.insert_or_assign(clause.binding, std::move(item));
        } else if (infer_type(clause.expression, state, event, scope, types).kind !=
                   DataType::Kind::Bool) {
          throw Error("comprehension filter must be bool", clause.line, clause.column);
        }
      }
      const DataType projection = infer_type(expr->left, state, event, scope, types);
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
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::RecordConstruct: {
      const auto definition = types.find(expr->text);
      if (definition == types.end() || definition->second.kind != TypeDefinition::Kind::Record) {
        throw Error("unknown record constructor '" + expr->text + "'");
      }
      if (expr->names.size() != definition->second.fields.size()) {
        throw Error("record constructor '" + expr->text + "' has missing fields");
      }
      std::unordered_set<std::string> seen;
      for (std::size_t index = 0; index < expr->names.size(); ++index) {
        if (!seen.insert(expr->names[index]).second) throw Error("duplicate record field");
        const auto field = std::find_if(
            definition->second.fields.begin(), definition->second.fields.end(),
            [&](const TypeField& item) { return item.name == expr->names[index]; });
        if (field == definition->second.fields.end()) {
          throw Error("unknown field '" + expr->names[index] + "' in record '" + expr->text + "'");
        }
        if (expr->children[index]->kind == Expr::Kind::OptionLiteral &&
            expr->children[index]->children.empty()) {
          if (field->type.kind != DataType::Kind::Option) {
            throw Error("empty option [] requires an expected [T] type");
          }
          expr->children[index]->resolved_type = field->type;
        } else if (infer_type(expr->children[index], state, event, locals, types) != field->type) {
          throw Error("wrong value type for record field '" + field->name + "'");
        }
      }
      DataType result(DataType::Kind::Named, expr->text);
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::Construct: {
      if (active_functions != nullptr) {
        const auto function = active_functions->find(expr->text);
        if (function != active_functions->end()) {
          if (expr->type_argument || expr->children.size() != function->second.parameters.size()) {
            throw Error("function '" + expr->text + "' has the wrong arguments");
          }
          for (std::size_t index = 0; index < expr->children.size(); ++index) {
            if (infer_type(expr->children[index], state, event, locals, types) !=
                function->second.parameters[index].type) {
              throw Error("function '" + expr->text + "' argument has the wrong type");
            }
          }
          expr->resolved_type = function->second.result;
          return function->second.result;
        }
      }
      if (expr->text == "tuple") {
        if (expr->children.empty() || expr->type_argument) {
          throw Error("tuple(...) requires at least one value and no type argument");
        }
        std::vector<DataType> elements;
        elements.reserve(expr->children.size());
        for (const ExprPtr& child : expr->children) {
          elements.push_back(infer_type(child, state, event, locals, types));
        }
        DataType result(DataType::Kind::Tuple, std::move(elements));
        expr->resolved_type = result;
        return result;
      }
      const bool relation_operation =
          expr->text == "project" || expr->text == "join" ||
          expr->text == "compose" || expr->text == "inverse" ||
          expr->text == "closure" || expr->text == "union" ||
          expr->text == "intersection" || expr->text == "difference" ||
          expr->text == "domain" || expr->text == "range" ||
          expr->text == "product" || expr->text == "identity" ||
          expr->text == "image" || expr->text == "preimage" ||
          expr->text == "reflexive_closure";
      const bool relation_property =
          expr->text == "subset" || expr->text == "disjoint" ||
          expr->text == "functional" || expr->text == "injective" ||
          expr->text == "reflexive" || expr->text == "irreflexive" ||
          expr->text == "symmetric" || expr->text == "antisymmetric" ||
          expr->text == "transitive" || expr->text == "acyclic" ||
          expr->text == "equivalence" || expr->text == "partial_order" ||
          expr->text == "left_total" || expr->text == "surjective" ||
          expr->text == "bijective" || expr->text == "total_order";
      if (relation_operation || relation_property) {
        if (expr->type_argument) throw Error("relation operation cannot take a type argument");
        const auto argument_type = [&](std::size_t index) {
          if (index >= expr->children.size()) throw Error("relation operation has too few arguments");
          if (expr->children[index]->kind == Expr::Kind::Name &&
              active_relations != nullptr) {
            if (const auto relation = active_relations->find(expr->children[index]->text);
                relation != active_relations->end() && !relation->second.enumerable) {
              throw Error("relation algebra needs an enumerable relation; add finite generators");
            }
          }
          return infer_type(expr->children[index], state, event, locals, types);
        };
        const auto literal_index = [&](std::size_t index) {
          if (index >= expr->children.size() ||
              expr->children[index]->kind != Expr::Kind::Literal ||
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
          if (domain.kind == DataType::Kind::Relation &&
              domain.elements.size() == 1U) {
            return domain.elements.front();
          }
          throw Error("relation domain must be a finite set or unary relation");
        };
        if (relation_property) {
          const DataType relation = argument_type(0);
          if (relation.kind != DataType::Kind::Relation) {
            throw Error(expr->text + " requires a relation");
          }
          const bool pair_property =
              expr->text == "subset" || expr->text == "disjoint";
          const bool domain_property =
              expr->text == "reflexive" || expr->text == "equivalence" ||
              expr->text == "partial_order" || expr->text == "total_order";
          const bool mapping_property =
              expr->text == "functional" || expr->text == "injective" ||
              expr->text == "left_total" || expr->text == "surjective" ||
              expr->text == "bijective";
          if (pair_property) {
            if (expr->children.size() != 2U || argument_type(1) != relation) {
              throw Error(expr->text + " requires two relations of the same type");
            }
          } else {
            if (relation.elements.size() != 2U ||
                (!mapping_property &&
                 relation.elements[0] != relation.elements[1])) {
              throw Error(expr->text + " requires a homogeneous binary relation");
            }
            if (expr->text == "left_total" || expr->text == "surjective") {
              const std::size_t column = expr->text == "left_total" ? 0U : 1U;
              if (expr->children.size() != 2U ||
                  unary_domain_item(1) != relation.elements[column]) {
                throw Error(expr->text +
                            " requires a matching finite carrier domain");
              }
            } else if (expr->text == "bijective") {
              if (expr->children.size() != 3U ||
                  unary_domain_item(1) != relation.elements[0] ||
                  unary_domain_item(2) != relation.elements[1]) {
                throw Error("bijective requires matching domain and codomain carriers");
              }
            } else if (domain_property) {
              if (expr->children.size() != 2U ||
                  unary_domain_item(1) != relation.elements[0]) {
                throw Error(expr->text +
                            " requires a matching finite carrier domain");
              }
            } else if (expr->children.size() != 1U) {
              throw Error(expr->text + " requires one relation argument");
            }
          }
          expr->resolved_type = bool_type();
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
          if (expr->children.size() != 1U ||
              relation.kind != DataType::Kind::Relation ||
              relation.elements.size() != 2U) {
            throw Error(expr->text + " requires one binary relation");
          }
          const std::size_t column = expr->text == "domain" ? 0U : 1U;
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{relation.elements[column]});
          result.direct_relation_row = true;
        } else if (expr->text == "identity") {
          if (expr->children.size() != 1U) {
            throw Error("identity requires one finite carrier domain");
          }
          const DataType item = unary_domain_item(0);
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{item, item});
        } else if (expr->text == "product") {
          const DataType left = argument_type(0);
          const DataType right = argument_type(1);
          if (expr->children.size() != 2U ||
              left.kind != DataType::Kind::Relation ||
              right.kind != DataType::Kind::Relation) {
            throw Error("product requires two relations");
          }
          std::vector<DataType> columns = left.elements;
          columns.insert(columns.end(), right.elements.begin(),
                         right.elements.end());
          if (columns.size() > relation_arity_limit) {
            throw Error("relation product exceeds arity limit");
          }
          result = DataType(DataType::Kind::Relation, std::move(columns));
        } else if (expr->text == "image" || expr->text == "preimage") {
          const DataType relation = argument_type(0);
          if (expr->children.size() != 2U ||
              relation.kind != DataType::Kind::Relation ||
              relation.elements.size() != 2U) {
            throw Error(expr->text + " requires a binary relation and domain");
          }
          const std::size_t input = expr->text == "image" ? 0U : 1U;
          const std::size_t output = expr->text == "image" ? 1U : 0U;
          if (unary_domain_item(1) != relation.elements[input]) {
            throw Error(expr->text + " domain has the wrong element type");
          }
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{relation.elements[output]});
          result.direct_relation_row = true;
        } else if (expr->text == "inverse") {
          const DataType relation = argument_type(0);
          if (expr->children.size() != 1U || relation.kind != DataType::Kind::Relation ||
              relation.elements.size() != 2U) {
            throw Error("inverse requires one binary relation");
          }
          result = DataType(DataType::Kind::Relation,
                            std::vector<DataType>{relation.elements[1], relation.elements[0]});
        } else if (expr->text == "closure" ||
                   expr->text == "reflexive_closure") {
          const DataType relation = argument_type(0);
          if (expr->children.size() != 1U || relation.kind != DataType::Kind::Relation ||
              relation.elements.size() != 2U ||
              relation.elements[0] != relation.elements[1]) {
            throw Error(expr->text +
                        " requires one homogeneous binary relation");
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
          if (expr->children.size() != 2U || left.kind != DataType::Kind::Relation ||
              left != right) {
            throw Error(expr->text + " requires two relations of the same type");
          }
          result = left;
        }
        expr->resolved_type = result;
        return result;
      }
      if (expr->text == "none") {
        if (!expr->children.empty() || !expr->type_argument) {
          throw Error("none<T>() requires one type argument and no value");
        }
        DataType result(DataType::Kind::Option, *expr->type_argument);
        expr->resolved_type = result;
        return result;
      }
      if (expr->text == "some") {
        if (expr->children.size() != 1U || expr->type_argument) {
          throw Error("some(value) takes exactly one value");
        }
        DataType result(DataType::Kind::Option,
                        infer_type(expr->children.front(), state, event, locals, types));
        expr->resolved_type = result;
        return result;
      }
      if (expr->text == "ok" || expr->text == "err") {
        if (expr->children.size() != 1U || !expr->type_argument) {
          throw Error(expr->text + "<T>(value) requires the opposite result type");
        }
        const DataType payload = infer_type(expr->children.front(), state, event, locals, types);
        DataType result = expr->text == "ok"
                              ? DataType(DataType::Kind::Result, payload, *expr->type_argument)
                              : DataType(DataType::Kind::Result, *expr->type_argument, payload);
        expr->resolved_type = result;
        return result;
      }
      if (const auto definition = types.find(expr->text);
          definition != types.end() && definition->second.kind == TypeDefinition::Kind::Newtype) {
        if (expr->children.size() != 1U || expr->type_argument ||
            infer_type(expr->children.front(), state, event, locals, types) !=
                *definition->second.underlying) {
          throw Error("newtype constructor '" + expr->text + "' has the wrong payload");
        }
        DataType result(DataType::Kind::Named, expr->text);
        expr->resolved_type = result;
        return result;
      }
      const std::size_t dot = expr->text.rfind('.');
      if (dot == std::string::npos) throw Error("unknown constructor '" + expr->text + "'");
      const std::string type_name = expr->text.substr(0, dot);
      const std::string constructor_name = expr->text.substr(dot + 1U);
      const auto definition = types.find(type_name);
      if (definition == types.end() || definition->second.kind != TypeDefinition::Kind::Variant) {
        throw Error("unknown variant type '" + type_name + "'");
      }
      const auto constructor = std::find_if(
          definition->second.constructors.begin(), definition->second.constructors.end(),
          [&](const VariantConstructor& item) { return item.name == constructor_name; });
      if (constructor == definition->second.constructors.end()) {
        throw Error("unknown constructor '" + expr->text + "'");
      }
      if (static_cast<bool>(constructor->payload) != (expr->children.size() == 1U) ||
          expr->children.size() > 1U || expr->type_argument) {
        throw Error("constructor '" + expr->text + "' has the wrong arity");
      }
      if (constructor->payload &&
          infer_type(expr->children.front(), state, event, locals, types) !=
              *constructor->payload) {
        throw Error("constructor '" + expr->text + "' has the wrong payload type");
      }
      DataType result(DataType::Kind::Named, type_name);
      expr->resolved_type = result;
      return result;
    }
    case Expr::Kind::Match: {
      const DataType scrutinee = infer_type(expr->left, state, event, locals, types);
      std::map<std::string, std::optional<DataType>, std::less<>> constructors;
      if (scrutinee.kind == DataType::Kind::Option) {
        constructors.emplace("none", std::nullopt);
        constructors.emplace("some", *scrutinee.first);
      } else if (scrutinee.kind == DataType::Kind::Result) {
        constructors.emplace("ok", *scrutinee.first);
        constructors.emplace("err", *scrutinee.second);
      } else if (scrutinee.kind == DataType::Kind::Named) {
        const TypeDefinition& definition = types.at(scrutinee.name);
        if (definition.kind != TypeDefinition::Kind::Variant) {
          throw Error("match requires a variant, enum, option, or result");
        }
        for (const VariantConstructor& constructor : definition.constructors) {
          constructors.emplace(constructor.name, constructor.payload);
        }
      } else {
        throw Error("match requires a variant, enum, option, or result");
      }
      std::set<std::string, std::less<>> covered;
      bool wildcard = false;
      std::optional<DataType> result_type;
      for (std::size_t index = 0; index < expr->arms.size(); ++index) {
        const MatchArm& arm = expr->arms[index];
        TypeEnvironment arm_locals = locals;
        if (arm.wildcard) {
          if (wildcard || index + 1U != expr->arms.size()) {
            throw Error("match wildcard must be the unique final arm");
          }
          wildcard = true;
        } else {
          const std::size_t dot = arm.constructor.rfind('.');
          const std::string constructor_name =
              dot == std::string::npos ? arm.constructor : arm.constructor.substr(dot + 1U);
          if (dot != std::string::npos && scrutinee.kind == DataType::Kind::Named &&
              arm.constructor.substr(0, dot) != scrutinee.name) {
            throw Error("pattern constructor belongs to a different variant");
          }
          const auto constructor = constructors.find(constructor_name);
          if (constructor == constructors.end()) {
            throw Error("unknown pattern constructor '" + arm.constructor + "'");
          }
          if (!covered.insert(constructor_name).second) {
            throw Error("duplicate pattern constructor '" + constructor_name + "'");
          }
          if (constructor->second) {
            if (arm.binding.empty()) throw Error("payload pattern requires a binding");
            arm_locals.insert_or_assign(arm.binding, *constructor->second);
          } else if (!arm.binding.empty()) {
            throw Error("payload-free constructor cannot bind a value");
          }
        }
        const DataType arm_type = infer_type(arm.body, state, event, std::move(arm_locals), types);
        if (!result_type) result_type = arm_type;
        else if (*result_type != arm_type) throw Error("match arms have different result types");
      }
      if (!result_type) throw Error("match requires at least one arm");
      if (!wildcard && covered.size() != constructors.size()) {
        throw Error("non-exhaustive match expression");
      }
      expr->resolved_type = *result_type;
      return *result_type;
    }
  }
  throw Error("invalid expression");
}

}  // namespace

DataType infer_type(const ExprPtr& expr, const TypeEnvironment& state,
                    const TypeEnvironment& event, TypeEnvironment locals,
                    const TypeRegistry& types) {
  try {
    return infer_type_impl(expr, state, event, std::move(locals), types);
  } catch (const Error& error) {
    if (error.line() == 0 && expr && expr->line != 0) {
      throw Error(error.what(), expr->line, expr->column);
    }
    throw;
  }
}

TypeEnvironment lexical_context_types(const TypeEnvironment& state,
                                      std::string_view context,
                                      std::size_t line,
                                      std::size_t column) {
  TypeEnvironment result = state;
  if (context.empty()) return result;
  const std::string prefix = std::string(context) + ".";
  bool found_context = false;
  for (const auto& [key, type] : state) {
    if (!key.starts_with(prefix)) continue;
    found_context = true;
    const std::string local = key.substr(prefix.size());
    const auto [existing, inserted] = result.emplace(local, type);
    if (!inserted && existing->second != type) {
      throw Error("context @" + std::string(context) +
                      " has ambiguous field '" + local + "'",
                  line, column);
    }
  }
  if (!found_context) {
    throw Error("unknown relation context @" + std::string(context), line, column);
  }
  return result;
}

void verify_temporal_expression(const TemporalExprPtr& expression,
                                const TypeEnvironment& state,
                                const TypeRegistry& types) {
  if (!expression) throw Error("missing temporal expression");
  if (expression->kind == TemporalExpr::Kind::Atom) {
    if (!expression->atom ||
        infer_type(expression->atom, state, {}, {}, types).kind !=
            DataType::Kind::Bool) {
      throw Error("temporal atom must be bool", expression->line,
                  expression->column);
    }
    return;
  }
  if (!expression->left) {
    throw Error("temporal operator is missing an operand", expression->line,
                expression->column);
  }
  verify_temporal_expression(expression->left, state, types);
  if (expression->kind == TemporalExpr::Kind::TraceRelationMatch ||
      expression->kind == TemporalExpr::Kind::And ||
      expression->kind == TemporalExpr::Kind::Or ||
      expression->kind == TemporalExpr::Kind::Until ||
      expression->kind == TemporalExpr::Kind::Since) {
    if (!expression->right) {
      throw Error("binary temporal operator is missing an operand",
                  expression->line, expression->column);
    }
    verify_temporal_expression(expression->right, state, types);
  }
  if (expression->kind == TemporalExpr::Kind::TraceRelationMatch &&
      expression->relation != "happens_before") {
    throw Error("unknown trace relation '" + expression->relation + "'",
                expression->line, expression->column);
  }
}

}  // namespace dtessl::internal
