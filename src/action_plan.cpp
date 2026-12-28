#include "program_ast.hpp"
#include "environment.hpp"

#include <algorithm>
#include <unordered_set>

namespace dtessl::internal {

namespace {

struct Fragment {
  std::vector<std::size_t> entries;
  std::vector<std::size_t> exits;
};

std::string resolve_context(const std::string& context, const Environment& environment,
                            const State& state) {
  if (context.empty()) return state.context;
  if (context == state.context) return context;
  try {
    const Value value = resolve_name(context, environment);
    return value.as_string();
  } catch (const Error&) {
    return context;
  }
}

Fragment build_plan(const std::shared_ptr<ActionExpr>& action, Environment& environment,
                    const State& state, ActionPlan& plan,
                    std::unordered_set<std::string>& labels,
                    const DoRegistry& dos,
                    std::string label_prefix,
                    std::string inherited_context,
                    const DoDeclaration* active_do,
                    std::set<std::string, std::less<>> expansion) {
  if (action->kind == ActionExpr::Kind::DoCall) {
    const auto found = dos.find(action->function);
    if (found == dos.end()) {
      throw Error("action invokes unknown named do '" + action->function + "'");
    }
    const DoDeclaration& declaration = found->second;
    if (!expansion.insert(declaration.name).second) {
      throw Error("recursive named do cycle contains '" + declaration.name + "'");
    }
    if (declaration.parameters.size() != action->arguments.size()) {
      throw Error("arguments do not match named do '" + action->function + "'");
    }
    std::map<std::string, Value, std::less<>> locals;
    for (std::size_t index = 0; index < action->arguments.size(); ++index) {
      locals.emplace(declaration.parameters[index].name,
                     evaluate(action->arguments[index], environment));
    }
    Environment inner(environment.state, environment.event, std::move(locals),
                      environment.round, environment.before_state,
                      declaration.context);
    const std::string invocation = action->label.empty()
        ? declaration.name : action->label;
    const std::string prefix = label_prefix.empty()
        ? invocation : label_prefix + "." + invocation;
    return build_plan(declaration.body, inner, state, plan, labels, dos,
                      prefix, declaration.context, &declaration,
                      std::move(expansion));
  }
  if (action->kind == ActionExpr::Kind::Call) {
    const std::string label = label_prefix.empty()
        ? action->label : label_prefix + "." + action->label;
    if (!labels.insert(label).second) {
      throw Error("duplicate action label '" + label + "'");
    }
    ActionCall call;
    call.label = label;
    call.function = action->function;
    call.context = resolve_context(action->context.empty()
                                       ? inherited_context : action->context,
                                   environment, state);
    for (const ExprPtr& argument : action->arguments) {
      call.arguments.push_back(evaluate(argument, environment));
    }
    if (active_do != nullptr) {
      call.effect = active_do->name;
      call.contract.context = active_do->contract.context;
      call.contract.result = active_do->contract.result;
      call.contract.delivery = active_do->contract.delivery;
      call.contract.ordering = active_do->contract.ordering;
      call.contract.retry = active_do->contract.retry;
      call.contract.replay = active_do->contract.replay;
      if (active_do->contract.idempotency_key) {
        call.contract.idempotency_key =
            evaluate(active_do->contract.idempotency_key, environment);
      }
      if (active_do->contract.consistency_key) {
        call.contract.consistency_key =
            evaluate(active_do->contract.consistency_key, environment);
      }
      if (active_do->contract.ordering_key) {
        call.contract.ordering_key =
            evaluate(active_do->contract.ordering_key, environment);
      }
    }
    const std::size_t index = plan.calls.size();
    plan.calls.push_back(std::move(call));
    return {{index}, {index}};
  }

  if (action->children.empty()) return {};
  if (action->kind == ActionExpr::Kind::Parallel) {
    Fragment result;
    for (const auto& child : action->children) {
      Fragment fragment = build_plan(child, environment, state, plan, labels,
                                     dos, label_prefix, inherited_context,
                                     active_do, expansion);
      result.entries.insert(result.entries.end(), fragment.entries.begin(), fragment.entries.end());
      result.exits.insert(result.exits.end(), fragment.exits.begin(), fragment.exits.end());
    }
    return result;
  }

  Fragment result = build_plan(action->children.front(), environment, state,
                               plan, labels, dos, label_prefix,
                               inherited_context, active_do, expansion);
  for (std::size_t index = 1; index < action->children.size(); ++index) {
    Fragment next = build_plan(action->children[index], environment, state,
                               plan, labels, dos, label_prefix,
                               inherited_context, active_do, expansion);
    for (const std::size_t before : result.exits) {
      for (const std::size_t after : next.entries) {
        plan.dependencies.emplace_back(before, after);
      }
    }
    result.exits = std::move(next.exits);
  }
  return result;
}

}  // namespace

ActionPlan build_action_plan(const std::shared_ptr<ActionExpr>& action,
                             Environment& environment, const State& state,
                             const DoRegistry& dos) {
  ActionPlan plan;
  std::unordered_set<std::string> labels;
  build_plan(action, environment, state, plan, labels, dos, {}, {}, nullptr, {});
  auto& edges = plan.dependencies;
  std::sort(edges.begin(), edges.end());
  edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
  return plan;
}

}  // namespace dtessl::internal
