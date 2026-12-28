#include "evaluation.hpp"
#include "relation_builtins.hpp"
#include <charconv>

namespace dtessl::internal {

thread_local const FunctionRegistry* active_functions = nullptr;
thread_local const RelationRegistry* active_relations = nullptr;
thread_local const TypeRegistry* active_types = nullptr;

LocalBinding::LocalBinding(Environment& env, const std::string& name, Value item) : env_(env) {
  auto [pos, inserted] = env.locals.try_emplace(name, std::move(item));
  pos_ = pos;
  if (!inserted) previous_.emplace(std::exchange(pos->second, std::move(item)));
}

LocalBinding::~LocalBinding() {
  if (previous_) pos_->second = std::move(*previous_);
  else env_.locals.erase(pos_);
}

Value resolve_name(const std::string& name, const Environment& environment) {
  if (name == "round") {
    if (environment.round > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      throw Error("simulation round exceeds int range");
    }
    return Value(static_cast<std::int64_t>(environment.round));
  }
  std::string path = name;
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
  Value value(false);
  bool found_root = false;
  root = next_component();
  if (!before) {
    if (const auto local = environment.locals.find(root);
        local != environment.locals.end()) {
      value = local->second;
      found_root = true;
    } else if (environment.event != nullptr) {
      const auto found = environment.event->fields.find(root);
      if (found != environment.event->fields.end()) {
        value = found->second;
        found_root = true;
      }
    }
  }
  if (!found_root) {
    const auto& state_values = before && environment.before_state != nullptr
                                   ? *environment.before_state
                                   : environment.state;
    // Prefer the lexical context, then fall back to the full state.
    // Within either one, a qualified state key outranks a shorter prefix.
    const auto lookup = [&](std::string_view prefix) {
      std::size_t matched = 0;
      for (const auto& [key, item] : state_values) {
        if (!key.starts_with(prefix)) continue;
        const auto local = std::string_view(key).substr(prefix.size());
        if (local.size() <= matched || !path.starts_with(local)) continue;
        if (path.size() != local.size() && path[local.size()] != '.') continue;
        matched = local.size();
        value = item;
      }
      if (matched) cursor = matched == path.size() ? matched : matched + 1U;
      return matched != 0;
    };
    found_root = (!environment.lexical_context.empty() &&
                  lookup(environment.lexical_context + ".")) || lookup({});
  }
  if (!found_root) throw Error("unknown value '" + root + "'");
  while (cursor < path.size()) {
    const std::string field_name = next_component();
    if (value.kind() == Value::Kind::Tuple) {
      std::size_t index = 0;
      const auto parsed = std::from_chars(field_name.data(),
                                          field_name.data() + field_name.size(), index);
      if (parsed.ec != std::errc{} || parsed.ptr != field_name.data() + field_name.size() ||
          index >= value.as_tuple().fields.size()) {
        throw Error("tuple index '" + field_name + "' is out of range");
      }
      Value selected = value.as_tuple().fields[index];
      value = std::move(selected);
      continue;
    }
    const auto field = std::lower_bound(
        value.as_record().fields.begin(), value.as_record().fields.end(), field_name,
        [](const auto& item, const std::string& target) { return item.first < target; });
    if (field == value.as_record().fields.end() || field->first != field_name) {
      throw Error("record has no field '" + field_name + "'");
    }
    Value selected = field->second;
    value = std::move(selected);
  }
  return value;
}

Value evaluate(const ExprPtr& expr, Environment& environment) {
  if (!expr) throw Error("missing expression");
  switch (expr->kind) {
    case Expr::Kind::Literal: return *expr->literal;
    case Expr::Kind::Name:
      if (active_relations != nullptr) {
        if (const auto relation = active_relations->find(expr->text);
            relation != active_relations->end()) {
          return materialize_relation(relation->second, environment);
        }
      }
      return resolve_name(expr->text, environment);
    case Expr::Kind::Unary: {
      const Value operand = evaluate(expr->left, environment);
      if (expr->text == "not") return Value(!operand.as_bool());
      if (expr->text == "-") {
        if (operand.kind() == Value::Kind::Int) return Value(-operand.as_exact_int());
        return Value(-operand.as_rational());
      }
      throw Error("unknown unary operator '" + expr->text + "'");
    }
    case Expr::Kind::Binary: {
      if (expr->text == "and") {
        const bool left = evaluate(expr->left, environment).as_bool();
        return Value(left && evaluate(expr->right, environment).as_bool());
      }
      if (expr->text == "or") {
        const bool left = evaluate(expr->left, environment).as_bool();
        return Value(left || evaluate(expr->right, environment).as_bool());
      }
      if (expr->text == "->") {
        const bool left = evaluate(expr->left, environment).as_bool();
        return Value(!left || evaluate(expr->right, environment).as_bool());
      }
      const Value left = evaluate(expr->left, environment);
      const Value right = evaluate(expr->right, environment);
      if (expr->text == "+" || expr->text == "-" || expr->text == "*" ||
          expr->text == "/") {
        if (expr->text != "/" && left.kind() == Value::Kind::Int &&
            right.kind() == Value::Kind::Int) {
          if (expr->text == "+") return Value(left.as_exact_int() + right.as_exact_int());
          if (expr->text == "-") return Value(left.as_exact_int() - right.as_exact_int());
          return Value(left.as_exact_int() * right.as_exact_int());
        }
        const Rational lhs = as_exact_rational(left);
        const Rational rhs = as_exact_rational(right);
        if (expr->text == "+") return Value(lhs + rhs);
        if (expr->text == "-") return Value(lhs - rhs);
        if (expr->text == "*") return Value(lhs * rhs);
        return Value(lhs / rhs);
      }
      throw Error("unknown binary operator '" + expr->text + "'");
    }
    case Expr::Kind::RelationMatch: {
      // This is the single executable path for typed relation predicates.
      // Runtime guards, invariants, functions and ClaimMonitor leaves all call
      // evaluate(), so none may implement equality/order/membership separately.
      const Value left = evaluate(expr->left, environment);
      if (expr->text == "~" && expr->right->kind == Expr::Kind::Name &&
          active_relations != nullptr) {
        if (const auto relation = active_relations->find(expr->right->text);
            relation != active_relations->end()) {
          return Value(relation_membership(relation->second, left, environment));
        }
      }
      if ((expr->text == "~" || expr->text == "in") &&
          expr->right->kind == Expr::Kind::Comprehension) {
        bool present = false;
        std::size_t work = 0;
        visit_collection_expression(
            expr->right, environment,
            [&](const Value& item) {
              present = equal_values(left, item);
              return present;
            }, work);
        return Value(present);
      }
      const Value right = evaluate(expr->right, environment);
      return evaluate_relation_match(*expr, left, right);
    }
    case Expr::Kind::Exists:
    case Expr::Kind::ForAll: return evaluate_quantifier(expr, environment);
    case Expr::Kind::Select: return evaluate_select(expr, environment);
    case Expr::Kind::Count: return evaluate_count(expr, environment);
    case Expr::Kind::Comprehension: return evaluate_comprehension(expr, environment);
    case Expr::Kind::SetInsert:
    case Expr::Kind::SetErase: return evaluate_set_update(expr, environment);
    case Expr::Kind::RecordConstruct: {
      ValueRecord record{expr->text, {}};
      for (std::size_t index = 0; index < expr->names.size(); ++index) {
        record.fields.emplace_back(expr->names[index], evaluate(expr->children[index], environment));
      }
      return Value(std::move(record));
    }
    case Expr::Kind::OptionLiteral: {
      if (!expr->resolved_type) throw Error("unverified option literal");
      const std::string identity = type_identity(*expr->resolved_type);
      if (expr->children.empty()) return Value(ValueVariant{identity, "none", {}});
      return Value(ValueVariant{identity, "some",
                                {evaluate(expr->children.front(), environment)}});
    }
    case Expr::Kind::NameConstruct:
      if (!expr->resolved_type || expr->children.size() != 1U ||
          !expr->children.front()->literal) {
        throw Error("unverified name constructor");
      }
      return Value(ValueName{type_identity(*expr->resolved_type),
                             expr->children.front()->literal->as_string()});
    case Expr::Kind::Construct: {
      if (!expr->resolved_type) throw Error("unverified constructor expression");
      if (active_functions != nullptr) {
        const auto function = active_functions->find(expr->text);
        if (function != active_functions->end()) {
          static const std::map<std::string, Value, std::less<>> empty_state;
          Environment nested{empty_state, nullptr, {}, 0};
          for (std::size_t index = 0; index < expr->children.size(); ++index) {
            nested.locals.emplace(function->second.parameters[index].name,
                                  evaluate(expr->children[index], environment));
          }
          return evaluate(function->second.body, nested);
        }
      }
      if (expr->text == "tuple") {
        ValueTuple tuple;
        for (const ExprPtr& child : expr->children) {
          tuple.fields.push_back(evaluate(child, environment));
        }
        return Value(std::move(tuple));
      }
      const auto builtin = relation_builtin(expr->text);
      if (builtin == RelationBuiltin::Property) return evaluate_relation_property(expr, environment);
      if (builtin == RelationBuiltin::Operation) return evaluate_relation_operation(expr, environment);
      const std::string identity = type_identity(*expr->resolved_type);
      if (expr->text == "none") return Value(ValueVariant{identity, "none", {}});
      if (expr->text == "some" || expr->text == "ok" || expr->text == "err") {
        return Value(ValueVariant{identity, expr->text,
                                  {evaluate(expr->children.front(), environment)}});
      }
      if (expr->text.find('.') == std::string::npos) {
        return Value(ValueNewtype{expr->text,
                                  {evaluate(expr->children.front(), environment)}});
      }
      const std::size_t dot = expr->text.rfind('.');
      ValueVariant variant{expr->text.substr(0, dot), expr->text.substr(dot + 1U), {}};
      if (!expr->children.empty()) {
        variant.payload.push_back(evaluate(expr->children.front(), environment));
      }
      return Value(std::move(variant));
    }
    case Expr::Kind::Match: {
      const Value scrutinee = evaluate(expr->left, environment);
      const ValueVariant& variant = scrutinee.as_variant();
      for (const MatchArm& arm : expr->arms) {
        const std::size_t dot = arm.constructor.rfind('.');
        const std::string constructor =
            dot == std::string::npos ? arm.constructor : arm.constructor.substr(dot + 1U);
        if (!arm.wildcard && constructor != variant.constructor) continue;
        if (arm.binding.empty()) return evaluate(arm.body, environment);
        LocalBinding binding(environment, arm.binding, variant.payload.front());
        return evaluate(arm.body, environment);
      }
      throw Error("verified match had no runtime arm");
    }
  }
  throw Error("invalid expression");
}

std::map<std::string, Value, std::less<>> initial_values(const State& state) {
  std::map<std::string, Value, std::less<>> result;
  for (const Field& field : state.fields) result.emplace(field.name, field.initial);
  return result;
}

void verify_invariants(const State& state,
                       const std::map<std::string, Value, std::less<>>& values,
                       std::uint64_t round) {
  Environment environment{values, nullptr, {}, round};
  for (std::size_t index = 0; index < state.invariants.size(); ++index) {
    const PropertyDecision decision = evaluate_instant_property(
        state.invariants[index], environment,
        PropertyUse{state.name + ".invariant[" + std::to_string(index) + "]",
                    PropertyScope::State, PropertyTrigger::Successor,
                    PropertyFailure::Reject});
    if (decision.disposition == PropertyDisposition::Reject) {
      throw Error("invariant failed in state '" + state.name + "'");
    }
    if (decision.disposition != PropertyDisposition::Admit) {
      throw Error("invalid state invariant Property disposition");
    }
  }
}

void validate_event(const Transition& transition, const Event& event,
                    const TypeRegistry& types) {
  if (event.fields.size() != transition.parameters.size()) {
    throw Error("event '" + event.name + "' has the wrong number of fields");
  }
  for (const Parameter& parameter : transition.parameters) {
    const auto found = event.fields.find(parameter.name);
    if (found == event.fields.end()) {
      throw Error("event '" + event.name + "' is missing field '" + parameter.name + "'");
    }
    if (!value_matches_type(found->second, parameter.type, types)) {
      throw Error("event field '" + parameter.name + "' has the wrong type");
    }
  }
}

}  // namespace dtessl::internal
