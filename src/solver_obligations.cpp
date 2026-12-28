#include "solver_internal.hpp"
#include "internal_ast.hpp"

#include <algorithm>

namespace dtessl::internal {

namespace {

// Walk only references from the selected Claim and executable expressions.
// Named relations form a verified DAG. Memoizing visits keeps diamond-shaped
// dependencies linear and leaves unused time-dependent declarations harmless.
class RoundDependencies {
 public:
  explicit RoundDependencies(const Program::Impl& program) : program_(program) {}

  bool uses_time(const ClaimDeclaration& claim) {
    if (reads(claim.property)) return true;
    for (const auto& state : program_.states) {
      for (const auto& invariant : state.invariants) {
        if (reads(invariant)) return true;
      }
    }
    for (const auto& transition : program_.transitions) {
      if (reads(transition.optimized_score)) return true;
      for (const auto& route : transition.routes) {
        if (route_reads(route)) return true;
      }
    }
    return false;
  }

 private:
  const Program::Impl& program_;
  std::set<std::string, std::less<>> visited_;

  bool reads(const ExprPtr& expr) {
    if (!expr) return false;
    if (expr->kind == Expr::Kind::Name) {
      if (expr->text == "round") return true;
      const auto it = program_.relations.find(expr->text);
      if (it != program_.relations.end() && visited_.insert(it->first).second) {
        if (reads(it->second.derived_expression)) return true;
        for (const auto& clause : it->second.clauses) {
          if (reads(clause.expression)) return true;
        }
      }
    }
    if (reads(expr->left) || reads(expr->right) || reads(expr->third)) return true;
    for (const auto& child : expr->children) if (reads(child)) return true;
    for (const auto& clause : expr->clauses) if (reads(clause.expression)) return true;
    for (const auto& arm : expr->arms) if (reads(arm.body)) return true;
    return false;
  }

  bool reads(const TemporalExprPtr& expr) {
    return expr && (reads(expr->atom) || reads(expr->left) || reads(expr->right));
  }

  bool reads(const std::shared_ptr<ActionExpr>& action) {
    if (!action) return false;
    for (const auto& argument : action->arguments) if (reads(argument)) return true;
    for (const auto& child : action->children) if (reads(child)) return true;
    return action->kind == ActionExpr::Kind::DoCall &&
           reads(program_.dos.at(action->function).body);
  }

  bool route_reads(const TransitionRoute& route) {
    if (reads(route.condition) || reads(route.obligation) || reads(route.action)) {
      return true;
    }
    for (const auto& target : route.to) {
      for (const auto& assignment : target.assignments) {
        if (reads(assignment.value)) return true;
      }
    }
    for (const auto& constraint : route.relation_constraints) {
      if (reads(constraint.condition)) return true;
    }
    return false;
  }
};

}  // namespace

bool claim_uses_time(const Program::Impl& program, const ClaimDeclaration& claim) {
  return RoundDependencies(program).uses_time(claim);
}

std::optional<std::vector<TransitionObligationSpec>> compile_obligations(
    const Program::Impl& program) {
  std::vector<TransitionObligationSpec> obligation_specs;
  const auto add_obligation = [&](std::string trigger,
                                  const TemporalExprPtr& property) {
    if (!property) return true;
    const std::optional<ClaimMonitorSpec> compiled_obligation =
        compile_property_monitor(property);
    if (!compiled_obligation) return false;
    const std::string property_name = trigger + ".ensure";
    obligation_specs.push_back(TransitionObligationSpec{
        trigger,
        PropertyUse{property_name, PropertyScope::Transition,
                    PropertyTrigger::Occurrence, PropertyFailure::Violation},
        *compiled_obligation});
    return true;
  };
  for (const Transition& transition : program.transitions) {
    for (const auto& route : transition.routes) {
      if (route.obligation && !add_obligation(transition.path(route), route.obligation)) {
        return std::nullopt;
      }
    }
  }

  return obligation_specs;
}

std::string obligation_key(const std::vector<ActiveObligation>& obligations) {
  std::string result;
  for (const ActiveObligation& obligation : obligations) {
    result += obligation.active ? "|1:" : "|0:";
    if (obligation.active) result += monitor_key(obligation.state);
  }
  return result;
}

std::vector<ActiveObligation> advance_obligations(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& previous, const Engine& successor,
    std::span<const std::string> transitions) {
  std::vector<ActiveObligation> current = previous;
  for (std::size_t index = 0; index < specs.size(); ++index) {
    const TransitionObligationSpec& spec = specs[index];
    ActiveObligation& item = current[index];
    const bool triggered = std::any_of(
        transitions.begin(), transitions.end(),
        [&](const std::string& selected) {
          return transition_matches(selected, spec.trigger);
        });
    if (item.active) {
      item.state = advance_monitor_round(spec.monitor, item.state, successor,
                                         transitions);
      if (item.state.phase == MonitorPhase::Satisfied) item.active = false;
    }
    if (triggered && !item.active) {
      ClaimMonitorState empty;
      empty.since_values.assign(spec.monitor.since_slots.size(), 0U);
      item.state =
          advance_monitor_round(spec.monitor, empty, successor, transitions);
      item.active = item.state.phase != MonitorPhase::Satisfied;
    }
  }
  return current;
}

std::optional<std::size_t> obligation_with_disposition(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& obligations,
    PropertyDisposition disposition) {
  for (std::size_t index = 0; index < obligations.size(); ++index) {
    if (obligations[index].active &&
        obligations[index].state.phase == MonitorPhase::Violated &&
        decide_property(specs[index].use, PropertyTruth::Violated).disposition ==
            disposition) {
      return index;
    }
  }
  return std::nullopt;
}

// Strong bounded obligations fail on a real terminal state as well as
// on expiry. They do not require acceptance-cycle detection.
bool requires_witness(MonitorGoal goal) {
  return goal == MonitorGoal::Within || needs_acceptance_cycle(goal);
}

std::optional<std::size_t> pending_terminal_obligation(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& obligations) {
  for (std::size_t index = 0; index < specs.size(); ++index) {
    if (obligations[index].active &&
        obligations[index].state.phase == MonitorPhase::Waiting &&
        requires_witness(specs[index].monitor.goal)) return index;
  }
  return std::nullopt;
}

}  // namespace dtessl::internal
