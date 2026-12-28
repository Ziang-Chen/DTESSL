#pragma once

#include <algorithm>
#include <iterator>
#include <string_view>

namespace dtessl::internal {

enum class RelationBuiltin { None, Operation, Property };

// Shared by type inference, evaluation and backend feature/plan discovery.
inline RelationBuiltin relation_builtin(std::string_view name) {
  static constexpr std::string_view operations[]{
      "project", "join", "compose", "inverse", "closure", "union", "intersection",
      "difference", "domain", "range", "product", "identity", "image", "preimage",
      "reflexive_closure"};
  static constexpr std::string_view properties[]{
      "subset", "disjoint", "functional", "injective", "reflexive", "irreflexive",
      "symmetric", "antisymmetric", "transitive", "acyclic", "equivalence",
      "partial_order", "left_total", "surjective", "bijective", "total_order"};
  if (std::ranges::find(operations, name) != std::end(operations)) return RelationBuiltin::Operation;
  if (std::ranges::find(properties, name) != std::end(properties)) return RelationBuiltin::Property;
  return RelationBuiltin::None;
}

inline bool reserved_function(std::string_view name) {
  return name == "tuple" || name == "none" || name == "some" || name == "ok" || name == "err" ||
         relation_builtin(name) != RelationBuiltin::None;
}

}  // namespace dtessl::internal
