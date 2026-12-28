#include "solver_reduction.hpp"
#include "internal_ast.hpp"

#include <algorithm>

namespace dtessl {
namespace {

bool intersects(const std::set<std::string>& a, const std::set<std::string>& b) {
  return std::any_of(a.begin(), a.end(), [&](const auto& key) { return b.contains(key); });
}

// Keep verifier-resolved qualified reads (including relation plans, action
// arguments and scores). Treat untracked execution effects as conflicts.
void inspect(const internal::ExprPtr& e, TransitionDependencies& info) {
  if (!e) return;
  using K = internal::Expr::Kind;
  if (e->kind == K::Name && e->text == "round") info.barriers.insert("round");
  if ((e->kind != K::Literal && e->kind != K::Name && e->kind != K::Unary &&
       e->kind != K::Binary && e->kind != K::RelationMatch) ||
      (e->kind == K::RelationMatch && (e->text == "~" || e->text == "in"))) {
    info.barriers.insert("indirect");
  }
  inspect(e->left, info);
  inspect(e->right, info);
  inspect(e->third, info);
}

}  // namespace

bool TransitionDependencies::conflicts_with(const TransitionDependencies& other) const {
  return family == other.family || !barriers.empty() || !other.barriers.empty() ||
         intersects(writes, other.writes) || intersects(writes, other.reads) ||
         intersects(reads, other.writes);
}

std::vector<TransitionDependencies> internal::analyze_dependencies(const Program::Impl& p) {
  std::vector<TransitionDependencies> result;
  const bool invariant = std::any_of(p.states.begin(), p.states.end(),
                                     [](const auto& s) { return !s.invariants.empty(); });
  for (const auto& t : p.transitions) {
    for (const auto& route : t.routes) {
      auto& info = result.emplace_back();
      info.family = t.name;
      info.path = t.path(route);
      info.reads.insert(route.reads.begin(), route.reads.end());
      info.writes.insert(route.writes.begin(), route.writes.end());
      if (invariant) info.barriers.insert("invariant");
      if (t.routes.size() != 1) info.barriers.insert("dispatch");
      if (!t.parameters.empty()) info.barriers.insert("input");
      if (t.optimized_score) info.barriers.insert("score");
      if (route.obligation) info.barriers.insert("ensure");
      if (route.action) info.barriers.insert("action");
      if (!route.relation_constraints.empty()) info.barriers.insert("relation");
      inspect(route.condition, info);
      for (const auto& from : route.from) info.reads.insert("@" + from.context);
      for (const auto& target : route.to) {
        const auto& binding = target.binding;
        info.reads.insert("@" + binding.context);
        if (std::none_of(route.from.begin(), route.from.end(), [&](const auto& from) {
              return from.context == binding.context && from.state_id == binding.state_id;
            })) {
          info.writes.insert("@" + binding.context);
        }
        for (const auto& set : target.assignments) inspect(set.value, info);
      }
    }
  }
  return result;
}

std::vector<TransitionDependencies> transition_dependencies(const Program& program) {
  if (program.empty()) throw Error("dependencies need a verified program");
  return internal::analyze_dependencies(*program.implementation());
}

}  // namespace dtessl
