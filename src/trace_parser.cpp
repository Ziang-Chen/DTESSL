#include "parser.hpp"
#include "internal_ast.hpp"

#include <algorithm>
#include <charconv>

namespace dtessl::internal {

TraceDeclaration Parser::trace(const std::vector<Transition>& transitions) {
  const Token start = peek();
  expect("trace");
  TraceDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  if (match("@")) result.root_context = identifier();
  expect(":");
  newline();
  indent();
  const auto parse_replay = [&]() {
    expect(":");
    newline();
    indent();
    const auto transition_for = [&](std::string_view transition_name,
                                    std::string_view case_name) -> const Transition& {
      const auto found = std::find_if(
          transitions.begin(), transitions.end(), [&](const Transition& item) {
            return item.name == transition_name;
          });
      if (found == transitions.end()) {
        fail(peek(), "replay references unknown transition '" +
                         std::string(transition_name) + "'");
      }
      const auto has_named_path = [&](std::string_view path) {
        return std::any_of(found->routes.begin(), found->routes.end(),
                           [&](const auto& route) { return route.name == path; });
      };
      const bool declares_named_paths = std::any_of(
          found->routes.begin(), found->routes.end(),
          [](const auto& route) { return !route.name.empty(); });
      if (case_name.empty() && declares_named_paths) {
        fail(peek(), "replay must name an exact path of transition '" +
                         std::string(transition_name) + "'");
      }
      if (!case_name.empty() && !has_named_path(case_name)) {
        fail(peek(), "replay references unknown transition path '" +
                         std::string(transition_name) + "." + std::string(case_name) + "'");
      }
      return *found;
    };
    while (!at(TokenKind::Dedent)) {
      std::vector<ReplayInjection> round;
      for (;;) {
        const bool explicit_inject = match("inject");
        const std::string occurrence_name = identifier();
        std::string case_name;
        if (match(".")) case_name = identifier();
        if (explicit_inject && !case_name.empty()) {
          fail(peek(), "inject addresses a transition family, not a case");
        }
        const Transition* transition = nullptr;
        std::string expected_path;
        if (!explicit_inject) {
          transition = &transition_for(occurrence_name, case_name);
          expected_path = occurrence_name +
                          (case_name.empty() ? "" : "." + case_name);
        } else {
          const auto found = std::find_if(
              transitions.begin(), transitions.end(), [&](const Transition& item) {
                return item.name == occurrence_name;
              });
          if (found == transitions.end()) {
            fail(peek(), "inject references unknown transition '" + occurrence_name + "'");
          }
          transition = &*found;
        }
        TransitionInput input{occurrence_name, {}};
        expect("(");
        for (std::size_t index = 0; index < transition->parameters.size(); ++index) {
          if (index != 0) expect(",");
          input.fields.emplace(transition->parameters[index].name,
                               initial_value(*transition->parameters[index].type));
        }
        expect(")");
        expect("@");
        const std::string procedure_name = identifier();
        if (explicit_inject && match("->")) {
          const std::string expected_transition = identifier();
          std::string expected_case;
          if (match(".")) expected_case = identifier();
          static_cast<void>(transition_for(expected_transition, expected_case));
          if (expected_transition != occurrence_name) {
            fail(peek(), "search expectation must belong to injected transition '" +
                             occurrence_name + "'");
          }
          expected_path = expected_transition +
                          (expected_case.empty() ? "" : "." + expected_case);
        }
        round.push_back({procedure_name, std::move(input), std::move(expected_path)});
        if (!match("|")) break;
      }
      result.replay.push_back(std::move(round));
      static_cast<void>(match(","));
      newline();
    }
    dedent();
  };
  const auto parse_capture = [&]() {
    result.capture_mode = TraceCaptureMode::Closed;
    if (match("closed")) result.capture_mode = TraceCaptureMode::Closed;
    else if (match("projected")) result.capture_mode = TraceCaptureMode::Projected;
    expect(":");
    newline();
    indent();
    while (!at(TokenKind::Dedent)) {
      const Token binding_start = peek();
      if (match("eventually")) {
        if (result.temporal_rule) {
          fail(binding_start, "capture declares more than one temporal rule");
        }
        CaptureTemporalRule rule;
        if (match("state")) {
          rule.target_kind = CaptureTemporalTargetKind::State;
          expect("(");
          rule.target = identifier();
          expect("@");
          rule.context = identifier();
          expect(")");
        } else if (match("transition")) {
          rule.target_kind = CaptureTemporalTargetKind::Transition;
          expect("(");
          rule.target = identifier();
          if (match(".")) rule.target += "." + identifier();
          expect(")");
        } else {
          fail(peek(), "eventually capture requires state(...) or transition(...)");
        }
        result.temporal_rule = std::move(rule);
        newline();
        continue;
      }
      if (match("state")) {
        expect("(");
        if (!match(")")) {
          do {
            StateBinding binding;
            binding.line = binding_start.line;
            binding.column = binding_start.column;
            binding.state = identifier();
            expect("@");
            binding.context = identifier();
            const bool duplicate = std::any_of(
                result.capture.begin(), result.capture.end(),
                [&](const StateBinding& item) {
                  return item.state == binding.state && item.context == binding.context;
                });
            if (duplicate) fail(binding_start, "capture filter repeats a state");
            result.capture.push_back(std::move(binding));
          } while (match(","));
          expect(")");
        }
        newline();
        continue;
      }
      if (match("transition")) {
        expect("(");
        if (!match(")")) {
          do {
            const std::string transition_name = identifier();
            std::string path = transition_name;
            if (match(".")) path += "." + identifier();
            if (!result.paths.insert(path).second) {
              fail(binding_start, "capture filter repeats a transition path");
            }
          } while (match(","));
          expect(")");
        }
        newline();
        continue;
      }
      if (match("procedure")) {
        expect("(");
        if (!match(")")) {
          do {
            const std::string procedure_name = identifier();
            if (!result.captured_procedures.insert(procedure_name).second) {
              fail(binding_start, "capture filter repeats a procedure");
            }
          } while (match(","));
          expect(")");
        }
        newline();
        continue;
      }
      // v0 compatibility: bare State @ context and Transition.case selectors.
      const std::string state_name = identifier();
      if (match(".")) {
        const std::string path = state_name + "." + identifier();
        if (!result.paths.insert(path).second) {
          fail(binding_start, "trace captures the same transition path twice");
        }
        newline();
        continue;
      }
      std::string context;
      if (match("@")) context = identifier();
      if (context.empty()) {
        fail(peek(), "dynamic trace capture requires an explicit @ context");
      }
      const bool duplicate = std::any_of(
          result.capture.begin(), result.capture.end(),
          [&](const StateBinding& item) {
            return item.state == state_name && item.context == context;
          });
      if (duplicate) fail(peek(), "trace captures the same state twice");
      result.capture.push_back(
          StateBinding{state_name, context, binding_start.line, binding_start.column});
      newline();
    }
    dedent();
  };
  if (match("replay")) parse_replay();
  if (match("capture")) parse_capture();
  if (result.replay.empty() && result.capture_mode == TraceCaptureMode::Static) {
    fail(peek(), "trace requires replay: and/or capture [closed|projected]:");
  }
  if (!at(TokenKind::Dedent)) {
    fail(peek(), "trace sections must be ordered replay then capture");
  }
  dedent();
  return result;
}

Transition Parser::anonymous_transition(std::string_view procedure,
                                        std::size_t ordinal) {
  const Token start = peek();
  Transition result;
  auto& route = result.routes.emplace_back();
  result.line = start.line;
  result.column = start.column;
  result.name = std::string(procedure) + "_lambda_" + std::to_string(ordinal);
  result.procedure_scope = std::string(procedure);
  result.event = result.name;
  const auto binding = [&]() {
    StateBinding item;
    const Token token = peek();
    item.line = token.line;
    item.column = token.column;
    item.state = identifier();
    if (match("@")) item.context = identifier();
    return item;
  };
  expect("(");
  if (!match(")")) {
    do route.from.push_back(binding()); while (match(","));
    expect(")");
  }
  expect("->");
  expect("(");
  if (!match(")")) {
    do route.to.push_back(TransitionTarget{binding(), {}}); while (match(","));
    expect(")");
  }
  expect(":");
  newline();
  indent();
  while (!at(TokenKind::Dedent)) {
    if (match("where")) {
      expect(":");
      route.condition = block_expression();
      continue;
    }
    if (match("set")) {
      expect("@");
      const Token context_token = peek();
      const std::string context = identifier();
      const auto target = std::find_if(
          route.to.begin(), route.to.end(), [&](const TransitionTarget& item) {
            return item.binding.context == context;
          });
      if (target == route.to.end()) {
        fail(context_token, "anonymous transition set has no target @" + context);
      }
      expect(":");
      newline();
      indent();
      while (!at(TokenKind::Dedent)) {
        Assignment assignment;
        const Token assignment_start = peek();
        assignment.line = assignment_start.line;
        assignment.column = assignment_start.column;
        assignment.field = identifier();
        expect("=");
        assignment.value = line_expression();
        target->assignments.push_back(std::move(assignment));
      }
      dedent();
      continue;
    }
    if (match("do")) {
      expect(":");
      route.action = block_action();
      continue;
    }
    if (match("ensure")) {
      expect(":");
      route.obligation = block_temporal_expression();
      continue;
    }
    fail(peek(), "anonymous transition requires where, set, do, or ensure");
  }
  dedent();
  if (route.from.empty() || route.to.empty()) {
    fail(start, "anonymous transition requires non-empty source and target sets");
  }
  return result;
}

ProcedureDeclaration Parser::procedure() {
  const Token start = peek();
  expect("procedure");
  ProcedureDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  expect("@");
  result.initial_context = identifier();
  if (at("[")) {
    result.captures = declaration_extensions(false).captures;
  }
  expect(":");
  newline();
  indent();
  expect("initial");
  expect("(");
  if (!match(")")) {
    do {
      StateBinding binding;
      const Token binding_start = peek();
      binding.line = binding_start.line;
      binding.column = binding_start.column;
      binding.state = identifier();
      if (match("@")) binding.context = identifier();
      result.initial_states.push_back(std::move(binding));
    } while (match(","));
    expect(")");
  }
  newline();
  std::size_t ordinal = 1U;
  while (!at(TokenKind::Dedent)) {
    if (!at("(")) {
      fail(peek(), "procedure body accepts only initial and anonymous (from)->(to) transitions");
    }
    program_.transitions.push_back(
        anonymous_transition(result.name, ordinal++));
  }
  dedent();
  if (result.initial_states.empty()) {
    fail(start, "procedure requires at least one initial state");
  }
  return result;
}

ClaimDeclaration Parser::claim() {
  const Token start = peek();
  expect("Claim");
  ClaimDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  expect("@");
  if (match("trace")) {
    result.target_kind = ClaimDeclaration::TargetKind::Trace;
    result.target = identifier();
  } else if (match("state")) {
    result.target_kind = ClaimDeclaration::TargetKind::State;
    result.target = identifier();
  } else if (match("procedure")) {
    result.target_kind = ClaimDeclaration::TargetKind::Procedure;
    result.target = identifier();
  } else if (match("relation")) {
    result.target_kind = ClaimDeclaration::TargetKind::Relation;
    result.target = identifier();
  } else {
    // v0.3 compatibility: an untyped target after @ denotes a trace.
    result.target_kind = ClaimDeclaration::TargetKind::Trace;
    result.target = identifier();
  }
  if (match("@")) {
    expect("(");
    if (!match(")")) {
      do result.contexts.push_back(identifier()); while (match(","));
      expect(")");
    }
  }
  expect(":");
  newline();
  indent();
  if (at("always") && peek(1).text == ":") {
    take();
    expect(":");
    result.property = make_temporal_unary(TemporalExpr::Kind::Always,
                                          make_temporal_atom(block_expression()));
  } else if (at("eventually") && peek(1).text == ":") {
    take();
    expect(":");
    result.property = make_temporal_unary(TemporalExpr::Kind::Eventually,
                                          make_temporal_atom(block_expression()));
  } else if (at("until") && peek(1).text == ":") {
    take();
    expect(":");
    newline();
    indent();
    expect("hold");
    expect(":");
    ExprPtr hold = block_expression();
    expect("release");
    expect(":");
    ExprPtr release = block_expression();
    dedent();
    result.property = make_temporal_binary(
        TemporalExpr::Kind::Until, make_temporal_atom(std::move(hold)),
        make_temporal_atom(std::move(release)));
  } else if (at("within") && peek(1).kind == TokenKind::Integer) {
    take();
    if (!at(TokenKind::Integer)) fail(peek(), "within requires a non-negative round bound");
    const Token bound = take();
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(bound.text.data(),
                                        bound.text.data() + bound.text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != bound.text.data() + bound.text.size()) {
      fail(bound, "invalid within bound");
    }
    expect(":");
    auto property = make_temporal_unary(TemporalExpr::Kind::Within,
                                        make_temporal_atom(block_expression()));
    property->bound = value;
    result.property = std::move(property);
  } else if (at("since") && peek(1).text == ":") {
    take();
    expect(":");
    newline();
    indent();
    expect("hold");
    expect(":");
    ExprPtr hold = block_expression();
    expect("origin");
    expect(":");
    ExprPtr origin = block_expression();
    dedent();
    result.property = make_temporal_binary(
        TemporalExpr::Kind::Since, make_temporal_atom(std::move(hold)),
        make_temporal_atom(std::move(origin)));
  } else if (match("count")) {
    result.count_at_most = true;
    result.transition = identifier();
    if (match(".")) result.transition += "." + identifier();
    expect("<=");
    if (!at(TokenKind::Integer)) fail(peek(), "claim count limit must be an integer");
    const Token limit = take();
    const auto parsed = std::from_chars(limit.text.data(), limit.text.data() + limit.text.size(),
                                        result.limit);
    if (parsed.ec != std::errc{} || parsed.ptr != limit.text.data() + limit.text.size()) {
      fail(limit, "invalid claim count limit");
    }
    newline();
  } else {
    result.property = line_temporal_expression();
  }
  if (!at(TokenKind::Dedent)) fail(peek(), "Claim has more than one property");
  dedent();
  return result;
}

}  // namespace dtessl::internal
