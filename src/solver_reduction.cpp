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

  // Normalize associative Boolean operands as a multiset. Only total,
  // side-effect-free predicates reach this comparison.
  static std::string combine(const std::string& op, std::vector<std::string> parts) {
    std::sort(parts.begin(), parts.end());
    std::string result = "(" + op;
    for (const auto& part : parts) result += " " + part;
    return result + ")";
  }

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
    if (e->kind == Expr::Kind::Binary && (e->text == "and" || e->text == "or")) {
      std::vector<std::string> parts;
      const auto add = [&](auto& self, const ExprPtr& node) -> void {
        if (node->kind == Expr::Kind::Binary && node->text == e->text) {
          self(self, node->left);
          self(self, node->right);
        } else
          parts.push_back(expr(node));
      };
      add(add, e);
      return combine(e->text, std::move(parts));
    }
    if ((e->kind == Expr::Kind::Binary && e->text == "->") ||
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
      std::vector<std::string> parts;
      const auto add = [&](auto& self, const TemporalExprPtr& node) -> void {
        if (node->kind == term->kind) {
          self(self, node->left);
          self(self, node->right);
        } else
          parts.push_back(property(node));
      };
      add(add, term);
      return combine(term->kind == Kind::And ? "and" : "or", std::move(parts));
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

std::string ReductionPlan::orbit(const Embedding& embedding) const {
  std::string key;
  const auto bit = [&](const auto& name) {
    return embedding.values.at(name).as_bool() ? '1' : '0';
  };
  for (const auto& name : fixed) key += bit(name);
  std::vector<std::string> rows;
  for (const auto& instance : instances) {
    auto& row = rows.emplace_back();
    for (const auto& name : instance) row += bit(name);
  }
  std::sort(rows.begin(), rows.end());
  for (const auto& row : rows) key += row;
  return key;
}

ReductionPlan plan_reductions(const Program::Impl& program, const ClaimDeclaration& claim,
                              const SolverLimits& limits) {
  ReductionPlan plan;
  if (!limits.partial_order_reduction && !limits.dynamic_partial_order_reduction &&
      limits.symmetry.empty() && limits.symmetry_group.empty())
    return plan;
  if (limits.partial_order_reduction && limits.dynamic_partial_order_reduction)
    throw Error("select either --por or --dpor");
  if (!limits.max_dpor_probes) throw Error("max-dpor-probes must be positive");
  plan.requested = true;
  if (limits.profile != SolverExplorationProfile::SingleTransition ||
      claim.target_kind != ClaimDeclaration::TargetKind::Procedure || !claim.property ||
      (claim.property->kind != TemporalExpr::Kind::Always &&
       claim.property->kind != TemporalExpr::Kind::Eventually) ||
      program.states.size() != 1 || !program.states.front().invariants.empty()) {
    throw Error(
        "reductions require single-transition, one flat state and an always or eventually "
        "procedure Claim without invariants or history");
  }
  const auto& state = program.states.front();
  Renaming identity;
  for (const auto& field : state.fields) {
    if (type_identity(*field.type) != "bool" || field.name.find('.') != std::string::npos) {
      throw Error("reductions require flat unconstrained Boolean fields");
    }
    identity.emplace(field.name, field.name);
  }
  plan.liveness = claim.property->kind == TemporalExpr::Kind::Eventually;
  plan.instances = limits.symmetry_group;
  if (!limits.symmetry.empty()) {
    if (!plan.instances.empty()) throw Error("select one symmetry format");
    plan.instances.resize(2);
    for (const auto& [left, right] : limits.symmetry) {
      plan.instances[0].push_back(left);
      plan.instances[1].push_back(right);
    }
  }
  if (plan.instances.size() == 1) throw Error("symmetry needs at least two instances");
  Names used;
  for (const auto& instance : plan.instances) {
    if (instance.empty() || instance.size() != plan.instances.front().size())
      throw Error("symmetry instances require equal nonempty rows");
    for (const auto& field : instance) {
      if (!identity.contains(field) || !used.insert(field).second)
        throw Error("symmetry needs disjoint rows of distinct local fields");
    }
  }
  for (const auto& field : state.fields) {
    if (!used.contains(field.name)) plan.fixed.push_back(field.name);
  }
  Signature property{identity};
  const auto original = property.property(claim.property->left);
  std::vector<Action> actions;
  using ColoredRule = std::pair<int, Rule>;
  std::multiset<ColoredRule> rules;
  const auto color = [&](const Transition& t) {
    if (std::find(limits.weak_fair.begin(), limits.weak_fair.end(), t.name) !=
        limits.weak_fair.end())
      return 1;
    if (std::find(limits.strong_fair.begin(), limits.strong_fair.end(), t.name) !=
        limits.strong_fair.end())
      return 2;
    return 0;
  };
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
    if (!used.empty()) rules.emplace(color(transition), std::move(signature));
  }
  // Adjacent transpositions generate S_n. Each must preserve the initial
  // valuation, predicate and transition multiset including fairness colors.
  for (std::size_t i = 1; i < plan.instances.size(); ++i) {
    auto permutation = identity;
    for (std::size_t j = 0; j < plan.instances[i].size(); ++j) {
      const auto& left = plan.instances[i - 1][j];
      const auto& right = plan.instances[i][j];
      if (find_field(state, left).initial != find_field(state, right).initial)
        throw Error("symmetry changes the initial state");
      std::swap(permutation.at(left), permutation.at(right));
    }
    if (original != Signature{permutation}.property(claim.property->left))
      throw Error("symmetry changes the Claim");
    std::multiset<ColoredRule> renamed;
    for (const auto& t : program.transitions)
      renamed.emplace(color(t), rule(t.routes.front(), permutation, nullptr));
    if (rules != renamed) throw Error("symmetry changes the transition relation or fairness");
  }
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
          }))
        plan.progress.insert(action.path);
    }
  }
  if (limits.partial_order_reduction) {
    for (const auto& action : actions) {
      if (!mover(action, actions, property.reads)) continue;
      if (plan.liveness && std::any_of(actions.begin(), actions.end(), [&](const auto& other) {
            return !plan.progress.contains(other.path) &&
                   !overlap(action.latches, other.requires_set);
          }))
        continue;
      plan.movers.insert(action.path);
    }
  }
  return plan;
}

}  // namespace dtessl::internal
