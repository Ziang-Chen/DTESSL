#include "verification.hpp"

#include <functional>
#include <unordered_set>

namespace dtessl::internal {

namespace {

void verify_action(const std::shared_ptr<ActionExpr>& action, const TypeEnvironment& state,
                   const TypeEnvironment& event, const TypeEnvironment& locals,
                   std::unordered_set<std::string>& labels, const TypeRegistry& types,
                   const ActionPortRegistry& ports, const DoRegistry& dos,
                   std::string label_prefix = {}, std::string inherited_context = {},
                   bool fixed_context = false,
                   std::set<std::string, std::less<>> expansion = {}) {
  if (!action) return;
  if (action->kind == ActionExpr::Kind::DoCall) {
    const auto found = dos.find(action->function);
    if (found == dos.end()) {
      throw Error("action invokes unknown named do '" + action->function + "'");
    }
    const DoDeclaration& declaration = found->second;
    if (declaration.parameters.size() != action->arguments.size()) {
      throw Error("arguments do not match named do '" + action->function + "'");
    }
    for (std::size_t index = 0; index < action->arguments.size(); ++index) {
      if (infer_type(action->arguments[index], state, event, locals, types) !=
          *declaration.parameters[index].type) {
        throw Error("arguments do not match named do '" + action->function + "'");
      }
    }
    if (!expansion.insert(declaration.name).second) {
      throw Error("recursive named do cycle contains '" + declaration.name + "'");
    }
    TypeEnvironment parameters;
    for (const Parameter& parameter : declaration.parameters) {
      parameters.emplace(parameter.name, *parameter.type);
    }
    const std::string invocation = action->label.empty() ? declaration.name : action->label;
    const std::string prefix =
        label_prefix.empty() ? invocation : label_prefix + "." + invocation;
    verify_action(declaration.body, {}, {}, parameters, labels, types, ports, dos, prefix,
                  declaration.context,
                  declaration.contract.context == EffectContextPolicy::Fixed,
                  std::move(expansion));
    return;
  }
  if (action->kind != ActionExpr::Kind::Call) {
    for (const auto& child : action->children) {
      verify_action(child, state, event, locals, labels, types, ports, dos, label_prefix,
                    inherited_context, fixed_context, expansion);
    }
    return;
  }
  const std::string label =
      label_prefix.empty() ? action->label : label_prefix + "." + action->label;
  if (!labels.insert(label).second) {
    throw Error("duplicate action label '" + label + "'");
  }
  if (!ports.empty()) {
    const auto found = ports.find(action->function);
    if (found == ports.end()) {
      throw Error("action calls undeclared typed port '" + action->function + "'");
    }
    if (found->second.size() != action->arguments.size()) {
      throw Error("action arguments do not match typed port '" + action->function + "'");
    }
    for (std::size_t index = 0; index < action->arguments.size(); ++index) {
      const ExprPtr& argument = action->arguments[index];
      const DataType& expected = *found->second[index];
      if (argument->kind == Expr::Kind::OptionLiteral && argument->children.empty()) {
        if (expected.kind != DataType::Kind::Option) {
          throw Error("empty option [] requires an expected [T] type");
        }
        argument->resolved_type = found->second[index];
      } else if (infer_type(argument, state, event, locals, types) != expected) {
        throw Error("action arguments do not match typed port '" + action->function + "'");
      }
    }
  } else {
    for (const ExprPtr& argument : action->arguments) {
      (void)infer_type(argument, state, event, locals, types);
    }
  }
  const std::string& context = action->context.empty() ? inherited_context : action->context;
  if (fixed_context && !action->context.empty() && action->context != inherited_context) {
    throw Error("fixed named do context cannot be overridden by a port call");
  }
  if (const auto parameter = event.find(context);
      parameter != event.end() && parameter->second.kind != DataType::Kind::String) {
    throw Error("action context event field must be string");
  }
  if (const auto parameter = locals.find(context);
      parameter != locals.end() && parameter->second.kind != DataType::Kind::String) {
    throw Error("action context parameter must be string");
  }
  if (context.starts_with("before.")) {
    const std::string field = context.substr(context.find('.') + 1);
    const auto found = state.find(field);
    if (found == state.end()) throw Error("unknown context field '" + field + "'");
    if (found->second.kind != DataType::Kind::String) {
      throw Error("action context field must be string");
    }
  }
}

}  // namespace

ActionPortRegistry verify_actions(const Program::Impl& program) {
  ActionPortRegistry action_ports;
  for (const ActionPortDeclaration& port : program.action_ports) {
    if (!action_ports.emplace(port.name, port.parameters).second) {
      throw Error("duplicate typed action port '" + port.name + "'", port.line, port.column);
    }
  }
  for (const auto& [name, declaration] : program.dos) {
    if (program.types.contains(name) || program.functions.contains(name) ||
        program.relations.contains(name) || action_ports.contains(name)) {
      throw Error("do name '" + name + "' conflicts with another declaration", declaration.line,
                  declaration.column);
    }
    TypeEnvironment parameters;
    for (const Parameter& parameter : declaration.parameters) {
      if (!parameters.emplace(parameter.name, *parameter.type).second) {
        throw Error("duplicate do parameter '" + parameter.name + "'", parameter.line,
                    parameter.column);
      }
    }
    std::function<void(const std::shared_ptr<ActionExpr>&)> reject_nested_do =
        [&](const std::shared_ptr<ActionExpr>& action) {
          if (!action) return;
          if (action->kind == ActionExpr::Kind::DoCall) {
            throw Error(
                "named do body cannot invoke another named do; compose "
                "them at the transition boundary",
                declaration.line, declaration.column);
          }
          for (const ExprPtr& argument : action->arguments) {
            verify_pure_expression(program, argument);
          }
          for (const auto& child : action->children) reject_nested_do(child);
        };
    reject_nested_do(declaration.body);
    if (declaration.contract.context == EffectContextPolicy::Fixed &&
        declaration.context.empty()) {
      throw Error("fixed do contract requires an explicit @ context", declaration.line,
                  declaration.column);
    }
    if (declaration.contract.result == EffectResultPolicy::Nondeterministic &&
        declaration.contract.replay != EffectReplayPolicy::Reinject) {
      throw Error("nondeterministic do result requires replay=reinject", declaration.line,
                  declaration.column);
    }
    if (declaration.contract.replay == EffectReplayPolicy::Reinject &&
        declaration.contract.result != EffectResultPolicy::Nondeterministic) {
      throw Error("replay=reinject is reserved for nondeterministic typed results",
                  declaration.line, declaration.column);
    }
    if ((declaration.contract.retry == EffectRetryPolicy::Safe ||
         declaration.contract.delivery == EffectDeliveryPolicy::AtLeastOnce) &&
        !declaration.contract.idempotency_key) {
      throw Error("retry=safe and delivery=at_least_once require idempotent_by",
                  declaration.line, declaration.column);
    }
    const auto verify_key = [&](const ExprPtr& key) {
      if (!key) return;
      verify_pure_expression(program, key);
      (void)infer_type(key, {}, {}, parameters, program.types);
    };
    verify_key(declaration.contract.idempotency_key);
    verify_key(declaration.contract.consistency_key);
    verify_key(declaration.contract.ordering_key);
    std::unordered_set<std::string> labels;
    verify_action(declaration.body, {}, {}, parameters, labels, program.types, action_ports,
                  program.dos, declaration.name, declaration.context,
                  declaration.contract.context == EffectContextPolicy::Fixed,
                  {declaration.name});
  }
  return action_ports;
}

void verify_route_action(const Program::Impl& program, const Transition& transition,
                         const TransitionRoute& route, const TypeEnvironment& local_types,
                         const TypeEnvironment& event_types,
                         const ActionPortRegistry& action_ports) {
  std::unordered_set<std::string> labels;
  try {
    verify_action(route.action, local_types, event_types, {}, labels, program.types,
                  action_ports, program.dos);
  } catch (const Error& error) {
    if (error.line() != 0) throw;
    throw Error(error.what(), transition.line, transition.column);
  }
}

}  // namespace dtessl::internal
