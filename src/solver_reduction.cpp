#include "solver_reduction.hpp"
#include "internal_ast.hpp"

#include <algorithm>

namespace dtessl::internal {
namespace {

using Names = std::set<std::string>;
using Renaming = std::map<std::string, std::string>;

// Restrict the proof to total, side-effect-free Boolean expressions over
// one fixed state. No implicit dependencies through calls or relations.
std::string field_name(const Expr& expr) {
  return expr.text.starts_with("before.") ? expr.text.substr(7) : expr.text;
}

std::string binary(std::string op, std::string left, std::string right) {
  if (op != "->" && right < left) std::swap(left, right);
  return "(" + left + " " + op + " " + right + ")";
}

struct Signature {
  const Renaming& fields;
  Names reads{};

  std::string expr(const ExprPtr& e) {
    if (!e) throw Error("missing reduction expression");
    if (e->kind == Expr::Kind::Literal && e->literal->kind() == Value::Kind::Bool) {
      return e->literal->as_bool() ? "1" : "0";
    }
    if (e->kind == Expr::Kind::Name) {
      const auto name = field_name(*e);
      if (!fields.contains(name)) throw Error("reduction needs a local Boolean field: " + name);
      reads.insert(name);
      return "$" + fields.at(name);
    }
    if (e->kind == Expr::Kind::Unary && e->text == "not") return "!" + expr(e->left);
    if ((e->kind == Expr::Kind::Binary &&
         (e->text == "and" || e->text == "or" || e->text == "->")) ||
        (e->kind == Expr::Kind::RelationMatch && (e->text == "=" || e->text == "!="))) {
      return binary(e->text, expr(e->left), expr(e->right));
    }
    throw Error("reduction requires a local Boolean expression");
  }

  std::string property(const TemporalExprPtr& term) {
    using Kind = TemporalExpr::Kind;
    if (term && term->kind == Kind::Atom) return expr(term->atom);
    if (term && term->kind == Kind::Not) return "!" + property(term->left);
    if (term && (term->kind == Kind::And || term->kind == Kind::Or)) {
      return binary(term->kind == Kind::And ? "and" : "or", property(term->left),
                    property(term->right));
    }
    throw Error("reduction requires a history-free safety predicate");
  }
};

struct Action {
  std::string path;
  Names reads, writes, latches, requires_set;
};

using Rule = std::pair<std::string, std::map<std::string, std::string>>;

Rule rule(const TransitionRoute& route, const Renaming& fields, Action* action) {
  Signature signature{fields};
  Rule result;
  result.first = signature.expr(route.condition);
  for (const auto& assignment : route.to.front().assignments) {
    const auto& key = assignment.field;
    if (!fields.contains(key) ||
        !result.second.emplace(fields.at(key), signature.expr(assignment.value)).second) {
      throw Error("reduction requires distinct local assignments");
    }
    if (action) action->writes.insert(key);
  }
  if (action) action->reads = std::move(signature.reads);
  return result;
}

// Only direct conjuncts are necessary conditions. A disjunction containing
// a latch is deliberately insufficient.
void guard_literals(const ExprPtr& e, Names& positive, Names& negative) {
  if (e->kind == Expr::Kind::Binary && e->text == "and") {
    guard_literals(e->left, positive, negative);
    guard_literals(e->right, positive, negative);
  } else if (e->kind == Expr::Kind::Name) {
    positive.insert(field_name(*e));
  } else if (e->kind == Expr::Kind::Unary && e->text == "not" &&
             e->left->kind == Expr::Kind::Name) {
    negative.insert(field_name(*e->left));
  }
}

bool overlap(const Names& a, const Names& b) {
  return std::any_of(a.begin(), a.end(), [&](const auto& name) { return b.contains(name); });
}

bool mover(const Action& a, const std::vector<Action>& actions, const Names& visible) {
  if (a.latches.empty() || overlap(visible, a.writes)) return false;
  for (const auto& other : actions) {
    if (&a == &other) continue;
    if (overlap(a.latches, other.writes)) return false;
    // Until a runs, each of its private latches must be false. An action
    // requiring one cannot occur anywhere in a prefix avoiding a.
    if (overlap(a.latches, other.requires_set)) continue;
    if (overlap(a.writes, other.reads) || overlap(a.writes, other.writes) ||
        overlap(a.reads, other.writes))
      return false;
  }
  // The private false -> true change cannot be undone. A cycle cannot be
  // composed solely of reduced steps, even modulo a checked permutation.
  return true;
}

}  // namespace

ReductionPlan plan_reductions(const Program::Impl& program, const ClaimDeclaration& claim,
                              const SolverLimits& limits) {
  ReductionPlan plan;
  if (!limits.partial_order_reduction && !limits.dynamic_partial_order_reduction &&
      limits.symmetry.empty()) return plan;
  if (limits.partial_order_reduction && limits.dynamic_partial_order_reduction)
    throw Error("select either --por or --dpor");
  if (!limits.max_dpor_probes) throw Error("max-dpor-probes must be positive");
  plan.requested = true;
  if (limits.profile != SolverExplorationProfile::SingleTransition ||
      !limits.weak_fair.empty() || !limits.strong_fair.empty() ||
      claim.target_kind != ClaimDeclaration::TargetKind::Procedure || !claim.property ||
      claim.property->kind != TemporalExpr::Kind::Always || program.states.size() != 1 ||
      !program.states.front().invariants.empty()) {
    throw Error(
        "reductions require single-transition, one flat state and an always "
        "procedure Claim without fairness, invariants or history");
  }
  const auto& state = program.states.front();
  Renaming identity;
  for (const auto& field : state.fields) {
    if (type_identity(*field.type) != "bool" || field.name.find('.') != std::string::npos) {
      throw Error("reductions require flat unconstrained Boolean fields");
    }
    identity.emplace(field.name, field.name);
  }
  Renaming permutation = identity;
  Names used;
  for (const auto& [left, right] : limits.symmetry) {
    if (!identity.contains(left) || !identity.contains(right) || !used.insert(left).second ||
        !used.insert(right).second) {
      throw Error("symmetry needs disjoint pairs of distinct local fields");
    }
    if (find_field(state, left).initial != find_field(state, right).initial) {
      throw Error("symmetry changes the initial state");
    }
    std::swap(permutation.at(left), permutation.at(right));
  }
  Signature property{identity};
  const auto original = property.property(claim.property->left);
  if (!used.empty() && original != Signature{permutation}.property(claim.property->left)) {
    throw Error("symmetry changes the Claim");
  }
  std::vector<Action> actions;
  std::multiset<Rule> rules, renamed;
  for (const auto& transition : program.transitions) {
    if (!transition.procedure_scope.empty() || transition.optimized_score ||
        !transition.parameters.empty() || transition.routes.size() != 1) {
      throw Error("reduction requires one unparameterized route per global transition");
    }
    const auto& route = transition.routes.front();
    if (route.from.size() != 1 || route.to.size() != 1 ||
        route.from.front().state_id != state.state_id ||
        route.to.front().binding.state_id != state.state_id || route.action ||
        route.obligation || !route.relation_constraints.empty()) {
      throw Error("reduction requires local self-routes without effects, relations or ensure");
    }
    auto& action = actions.emplace_back();
    action.path = transition.path(route);
    auto signature = rule(route, identity, &action);
    Names negative;
    guard_literals(route.condition, action.requires_set, negative);
    for (const auto& [field, value] : signature.second) {
      if (value == "1" && negative.contains(field)) action.latches.insert(field);
    }
    if (!used.empty()) {
      rules.insert(std::move(signature));
      renamed.insert(rule(route, permutation, nullptr));
    }
  }
  if (rules != renamed) throw Error("symmetry changes the transition relation");
  plan.swaps = limits.symmetry;
  for (auto& item : analyze_dependencies(program)) {
    const auto key = item.path;
    plan.dependencies.emplace(key, std::move(item));
  }
  for (const auto& action : actions) {
    auto& info = plan.dependencies.at(action.path);
    info.reads.insert(action.reads.begin(), action.reads.end());
    info.writes.insert(action.writes.begin(), action.writes.end());
    if (!overlap(action.writes, property.reads)) plan.invisible.insert(action.path);
    for (const auto& flag : action.latches) {
      if (std::none_of(actions.begin(), actions.end(), [&](const Action& other) {
            return &action != &other && other.writes.contains(flag);
          })) plan.progress.insert(action.path);
    }
  }
  if (limits.partial_order_reduction) {
    for (const auto& action : actions) {
      if (mover(action, actions, property.reads)) plan.movers.insert(action.path);
    }
  }
  return plan;
}

}  // namespace dtessl::internal
