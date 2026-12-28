#include "parser.hpp"
#include "internal_ast.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <span>

namespace dtessl::internal {

RelationAlternatives Parser::relation_factor() {
  if (match("(")) {
    auto plans = relation_union();
    expect(")");
    return plans;
  }
  const Token start = peek();
  const auto name = identifier();
  const auto found = program_.state_relation_templates.find(name);
  if (found == program_.state_relation_templates.end()) {
    fail(start, "unknown state relation '" + name + "'");
  }
  return relation_alternatives(found->second);
}

RelationAlternatives Parser::relation_conjunction() {
  auto current = relation_factor();
  while (match(",")) {
    auto right = relation_factor();
    current = conjoin(current, right, peek().line, peek().column);
  }
  return current;
}

RelationAlternatives Parser::relation_union() {
  auto alternatives = relation_conjunction();
  while (match("|")) {
    auto right = relation_conjunction();
    alternatives.insert(alternatives.end(), std::make_move_iterator(right.begin()),
                        std::make_move_iterator(right.end()));
  }
  return alternatives;
}

Transition Parser::transition(bool relation_plan) {
  const Token start = peek();
  expect(relation_plan ? "relation" : "transition");
  Transition result;
  // The from/to syntax fills one route incrementally. A complete first
  // branch replaces that slot, preserving legacy clause ordering.
  result.routes.emplace_back();
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  result.event = result.name;
  bool saw_extensions = false;
  const auto apply_extensions = [&](DeclarationExtensions extensions) {
    if (saw_extensions) fail(peek(), "transition repeats declaration extensions");
    saw_extensions = true;
    result.captures = std::move(extensions.captures);
    result.optimized_score = std::move(extensions.optimized_score);
    if (result.optimized_score) {
      if (result.declaration_context.empty()) {
        fail(peek(), "optimized_score requires an explicit @ context");
      }
      result.optimization_scope = result.declaration_context;
    }
  };
  if (match("@")) {
    const std::string binding = identifier();
    if (at("[")) {
      result.declaration_context = binding;
      apply_extensions(declaration_extensions(true));
    } else if (at("(")) {
      // v0 compatibility: the pre-parameter @ name is the legacy Event alias.
      result.event = binding;
    } else {
      // Canonical parameterless relation surface: @ always binds declaration
      // context. A legacy Event alias remains recognizable by its (...) head.
      result.declaration_context = binding;
    }
  }
  if (match("(")) {
    if (!match(")")) {
      do {
        Parameter parameter;
        const Token parameter_start = peek();
        parameter.name = identifier();
        parameter.line = parameter_start.line;
        parameter.column = parameter_start.column;
        expect(":");
        parameter.type = declared_type();
        result.parameters.push_back(std::move(parameter));
      } while (match(","));
      expect(")");
    }
  }
  if (match("@")) {
    if (!result.declaration_context.empty()) {
      fail(peek(), "transition repeats declaration context");
    }
    result.declaration_context = identifier();
  }
  if (at("[")) {
    apply_extensions(declaration_extensions(true));
  }
  expect(":");
  newline();
  indent();
  const auto qualified_identifier = [&]() {
    std::string result = identifier();
    while (match(".")) result += "." + identifier();
    return result;
  };
  const auto binding = [&]() {
    StateBinding result;
    const Token start_token = peek();
    result.line = start_token.line;
    result.column = start_token.column;
    result.state = qualified_identifier();
    if (match("@")) result.context = identifier();
    return result;
  };
  const auto structural_bindings = [&]() {
    const Token root_start = peek();
    const std::string root = qualified_identifier();
    std::vector<StateBinding> result;
    result.push_back(StateBinding{root, {}, root_start.line, root_start.column});
    if (match("(")) {
      std::function<void(std::string_view)> nested = [&](std::string_view parent) {
        const Token item_start = peek();
        std::string relative = identifier();
        while (match(".")) relative += "." + identifier();
        const std::string full = root + "." +
            (parent.empty() ? relative : std::string(parent) + "." + relative);
        result.push_back(StateBinding{full, {}, item_start.line, item_start.column});
        if (match("(")) {
          do nested(parent.empty() ? relative
                                   : std::string(parent) + "." + relative);
          while (match(","));
          expect(")");
        }
      };
      if (!match(")")) {
        do nested(""); while (match(","));
        expect(")");
      }
    }
    if (match("@")) result.front().context = identifier();
    return result;
  };
  const auto assignments = [&]() {
    std::vector<Assignment> result;
    while (!at(TokenKind::Dedent)) {
      Assignment assignment;
      const Token assignment_start = peek();
      assignment.field = qualified_identifier();
      assignment.line = assignment_start.line;
      assignment.column = assignment_start.column;
      expect("=");
      assignment.value = line_expression();
      result.push_back(std::move(assignment));
    }
    return result;
  };
  const std::string inherited_declaration_context = result.declaration_context;
  const auto scoped_assignments = [&]() {
    std::vector<std::pair<std::string, Assignment>> result;
    while (!at(TokenKind::Dedent)) {
      Assignment assignment;
      const Token assignment_start = peek();
      assignment.field = qualified_identifier();
      assignment.line = assignment_start.line;
      assignment.column = assignment_start.column;
      expect("=");
      std::vector<Token> expression_tokens;
      while (!at(TokenKind::Newline)) {
        if (at(TokenKind::End)) fail(peek(), "expected end of set assignment");
        expression_tokens.push_back(take());
      }
      newline();
      std::string context;
      if (expression_tokens.size() >= 3U &&
          expression_tokens[expression_tokens.size() - 2U].text == "@" &&
          expression_tokens.back().kind == TokenKind::Identifier) {
        context = expression_tokens.back().text;
        expression_tokens.resize(expression_tokens.size() - 2U);
      } else if (!inherited_declaration_context.empty()) {
        context = inherited_declaration_context;
      } else {
        fail(assignment_start,
             "set assignment needs '@ context' when no declaration context is inherited");
      }
      assignment.value = parse_expression(std::move(expression_tokens), types_);
      result.emplace_back(context, std::move(assignment));
    }
    return result;
  };
  const auto source_patterns = [&]() {
    std::vector<std::vector<StateBinding>> expansions(1);
    expect("(");
    if (!match(")")) {
      do {
        const Token pattern_start = peek();
        std::vector<std::vector<StateBinding>> choices;
        if (match("{")) {
          do {
            const std::string choice = qualified_identifier();
            choices.push_back({StateBinding{choice, {}, pattern_start.line,
                                            pattern_start.column}});
          } while (match(","));
          expect("}");
        } else if (match("_")) {
          choices.push_back({StateBinding{"_", {}, pattern_start.line,
                                          pattern_start.column}});
        } else {
          choices.push_back(structural_bindings());
        }
        std::string context;
        if (match("@")) context = identifier();
        if (!context.empty()) {
          for (auto& choice : choices) choice.front().context = context;
        }
        std::vector<std::vector<StateBinding>> next;
        for (const auto& expansion : expansions) {
          for (const auto& choice : choices) {
            auto item = expansion;
            item.insert(item.end(), choice.begin(), choice.end());
            next.push_back(std::move(item));
          }
        }
        expansions = std::move(next);
      } while (match(","));
      expect(")");
    }
    return expansions;
  };
  const auto exact_targets = [&]() {
    std::vector<TransitionTarget> targets;
    expect("(");
    if (!match(")")) {
      do {
        if (at("{") || at("_")) {
          fail(peek(), "transition targets must be exact states");
        }
        for (StateBinding& item : structural_bindings()) {
          targets.push_back(TransitionTarget{std::move(item), {}});
        }
      } while (match(","));
      expect(")");
    }
    return targets;
  };
  const auto relation_source_set = [&]() {
    std::vector<StateBinding> sources;
    const auto append = [&]() {
      std::vector<StateBinding> nested = structural_bindings();
      sources.insert(sources.end(), std::make_move_iterator(nested.begin()),
                     std::make_move_iterator(nested.end()));
    };
    if (match("{")) {
      if (match("}")) fail(peek(), "transition before-set cannot be empty");
      do append(); while (match(","));
      expect("}");
    } else {
      append();
    }
    if (relation_plan && !result.declaration_context.empty()) {
      for (StateBinding& source : sources) {
        if (source.context.empty()) source.context = result.declaration_context;
      }
    }
    return sources;
  };
  const auto relation_target_set = [&]() {
    std::vector<TransitionTarget> targets;
    const auto append = [&]() {
      for (StateBinding& item : structural_bindings()) {
        targets.push_back(TransitionTarget{std::move(item), {}});
      }
    };
    if (match("{")) {
      if (match("}")) fail(peek(), "transition after-set cannot be empty");
      do append(); while (match(","));
      expect("}");
    } else {
      append();
    }
    if (relation_plan && !result.declaration_context.empty()) {
      for (TransitionTarget& target : targets) {
        if (target.binding.context.empty()) {
          target.binding.context = result.declaration_context;
        }
      }
    }
    return targets;
  };
  const auto parenthesized_extension_tokens = [&](const Token& key) {
    return parenthesized_tokens(key, "transition branch extension");
  };
  const auto relation_branch_extensions = [&](std::string& label,
                                               ExprPtr& condition,
                                               std::shared_ptr<ActionExpr>& action,
                                               bool& has_where,
                                               bool& has_action) {
    if (!match("[")) return;
    bool first = true;
    bool has_label = false;
    while (!at("]")) {
      if (!first) expect(",");
      first = false;
      const Token key_token = peek();
      const std::string key = identifier();
      expect("=");
      if (key == "label") {
        if (has_label) fail(key_token, "transition branch repeats label");
        has_label = true;
        label = identifier();
        continue;
      }
      if (key == "where") {
        if (has_where) fail(key_token, "transition branch repeats where");
        has_where = true;
        condition = parse_expression(parenthesized_extension_tokens(key_token), types_);
        continue;
      }
      if (key == "do") {
        if (has_action) fail(key_token, "transition branch repeats do");
        has_action = true;
        action = parse_action(parenthesized_extension_tokens(key_token), types_);
        continue;
      }
      fail(key_token, "unknown transition branch extension '" + key + "'");
    }
    expect("]");
    if (first) fail(peek(), "transition branch extension cannot be empty");
  };
  const auto relation_branch_do = [&](std::shared_ptr<ActionExpr>& action,
                                      bool& has_action) {
    if (!match("+")) return;
    if (has_action) fail(peek(), "transition branch repeats do");
    has_action = true;
    std::vector<Token> tokens;
    if (match("(")) {
      std::size_t depth = 1U;
      while (depth != 0U) {
        if (at(TokenKind::End) || at(TokenKind::Newline)) {
          fail(peek(), "unterminated transition + do expression");
        }
        Token token = take();
        if (token.text == "(") ++depth;
        else if (token.text == ")") --depth;
        if (depth != 0U) tokens.push_back(std::move(token));
      }
    } else {
      std::size_t depth = 0U;
      while (!at(TokenKind::Newline) && !at(TokenKind::End)) {
        if (depth == 0U && (at("[") || at(":"))) break;
        Token token = take();
        if (token.text == "(" || token.text == "<" || token.text == "{" ||
            token.text == "[") {
          ++depth;
        } else if (token.text == ")" || token.text == ">" ||
                   token.text == "}" || token.text == "]") {
          if (depth == 0U) fail(token, "unbalanced transition + do expression");
          --depth;
        }
        tokens.push_back(std::move(token));
      }
      if (depth != 0U) fail(peek(), "unterminated transition + do expression");
    }
    if (tokens.empty()) fail(peek(), "transition + requires a named do expression");
    action = parse_action(std::move(tokens), types_);
  };
  const auto parse_set = [&](std::span<TransitionRoute> routes, std::string_view target_kind) {
    const auto attach = [&](std::string_view context, const Assignment& update) {
      for (auto& route : routes) {
        const auto found = std::find_if(route.to.begin(), route.to.end(), [&](const auto& target) {
          return target.binding.context == context;
        });
        if (found == route.to.end()) {
          fail(peek(), "set @" + std::string(context) + " has no matching " + std::string(target_kind));
        }
        found->assignments.push_back(update);
      }
    };
    const auto context = match("@") ? identifier() : std::string{};
    expect(":");
    newline();
    indent();
    if (context.empty()) {
      const auto updates = scoped_assignments();
      dedent();
      for (const auto& [scope, update] : updates) attach(scope, update);
    } else {
      const auto updates = assignments();
      dedent();
      for (const auto& update : updates) attach(context, update);
    }
  };
  const auto route_body = [&](TransitionRoute& branch, bool has_where, bool has_action) {
    while (!at(TokenKind::Dedent)) {
      if (match("where")) {
        if (has_where) fail(peek(), "transition branch repeats where");
        has_where = true;
        expect(":");
        branch.condition = block_expression();
        continue;
      }
      if (match("set")) {
        parse_set({&branch, 1}, "path target");
        continue;
      }
      if (match("do")) {
        if (has_action) fail(peek(), "transition branch repeats do");
        has_action = true;
        expect(":");
        branch.action = block_action();
        continue;
      }
      if (match("ensure")) {
        if (branch.obligation) fail(peek(), "transition branch repeats ensure");
        expect(":");
        branch.obligation = block_temporal_expression();
        continue;
      }
      fail(peek(), "transition relation branch requires where, set, do, or ensure");
    }
  };
  const auto relation_tail = [&](TransitionRoute& branch) {
    bool has_where = false;
    bool has_action = false;
    relation_branch_do(branch.action, has_action);
    relation_branch_extensions(branch.name, branch.condition, branch.action, has_where, has_action);
    if (match(":")) {
      newline();
      indent();
      route_body(branch, has_where, has_action);
      dedent();
    } else if (!at("|")) {
      newline();
    }
  };
  const auto is_named_relation_reference = [&]() {
    std::size_t offset = 0U;
    if (peek(offset).text == "|") ++offset;
    if (peek(offset).text == "(") ++offset;
    return peek(offset).kind == TokenKind::Identifier &&
           program_.state_relation_templates.contains(peek(offset).text);
  };
  while (!at(TokenKind::Dedent)) {
    if (relation_plan && (at("{") || at("|") ||
                          at(TokenKind::Identifier))) {
      if (match("|") && result.routes.front().from.empty()) {
        fail(peek(), "relation template union needs a left pattern");
      }
      const Token branch_start = peek();
      std::vector<StateBinding> sources = relation_source_set();
      std::string label;
      ExprPtr condition = make_literal(Value(true), branch_start.line,
                                       branch_start.column);
      std::shared_ptr<ActionExpr> forbidden_action;
      bool has_where = false;
      bool has_action = false;
      relation_branch_extensions(label, condition, forbidden_action, has_where,
                                 has_action);
      if (has_action) {
        fail(branch_start,
             "relation template cannot own do; attach it to a transition");
      }
      if (match(":")) {
        newline();
        indent();
        while (!at(TokenKind::Dedent)) {
          if (!match("where")) {
            fail(peek(),
                 "relation template body only accepts a pure where predicate");
          }
          if (has_where) fail(peek(), "relation template repeats where");
          has_where = true;
          expect(":");
          condition = block_expression();
        }
        dedent();
      } else if (!at("|")) {
        newline();
      }
      append_route(result, {std::move(label), std::move(sources), {}, std::move(condition),
                    {}, {}, {}, {}, result.declaration_context, {}});
      continue;
    }
    if (relation_plan && at("<")) {
      fail(peek(),
           "relation template has no after-Embedding; move '<before,after>' "
           "and every set update into a transition");
    }
    if (is_named_relation_reference()) {
      if (!result.routes.front().from.empty() && !result.relation_surface) {
        fail(peek(), "transition cannot mix case/from syntax with named relations");
      }
      result.relation_surface = true;
      if (match("|") && result.routes.front().from.empty()) {
        fail(peek(), "transition relation union needs a left branch");
      }
      auto alternatives = relation_union();
      expect("->");
      TransitionRoute branch;
      branch.to = relation_target_set();
      branch.lexical_context = result.declaration_context;
      relation_tail(branch);
      lower_relation_routes(result, std::move(alternatives), branch);
      continue;
    }
    if (at("<") || at("|")) {
      if (!result.routes.front().from.empty() && !result.relation_surface) {
        fail(peek(), "transition cannot mix case/from syntax with relation branches");
      }
      result.relation_surface = true;
      for (;;) {
        if (match("|")) {
          if (result.routes.front().from.empty()) {
            fail(peek(), "transition relation union needs a left branch");
          }
        }
        const Token branch_start = peek();
        expect("<");
        TransitionRoute branch;
        branch.from = relation_source_set();
        expect(",");
        branch.to = relation_target_set();
        expect(">");
        branch.condition = make_literal(Value(true), branch_start.line, branch_start.column);
        relation_tail(branch);
        append_route(result, std::move(branch));
        if (!at("|")) break;
      }
      continue;
    }
    if (match("case")) {
      if (result.relation_surface) {
        fail(peek(), "transition cannot mix relation branches with case syntax");
      }
      TransitionRoute branch;
      if (!at("(")) branch.name = identifier();
      auto sources = source_patterns();
      expect("->");
      branch.to = exact_targets();
      expect(":");
      newline();
      indent();
      route_body(branch, false, false);
      dedent();
      for (auto& source : sources) {
        auto route = branch;
        route.from = std::move(source);
        append_route(result, std::move(route));
      }
      continue;
    }
    if (match("set")) {
      parse_set(result.routes, "target context");
      continue;
    }
    if (match("from")) {
      if (result.relation_surface) {
        fail(peek(), "transition relation surface already defines before-sets");
      }
      if (match(":")) {
        newline();
        indent();
        while (!at(TokenKind::Dedent)) {
          result.routes.front().from.push_back(binding());
          newline();
        }
        dedent();
      } else {
        result.routes.front().from.push_back(binding());
        newline();
      }
      continue;
    }
    if (match("to")) {
      if (result.relation_surface) {
        fail(peek(), "transition relation surface already defines after-sets");
      }
      if (match(":")) {
        newline();
        indent();
        while (!at(TokenKind::Dedent)) {
          TransitionTarget target;
          target.binding = binding();
          if (match(":")) {
            newline();
            indent();
            target.assignments = assignments();
            dedent();
          } else {
            newline();
          }
          result.routes.front().to.push_back(std::move(target));
        }
        dedent();
      } else {
        TransitionTarget target;
        target.binding = binding();
        expect(":");
        newline();
        indent();
        target.assignments = assignments();
        dedent();
        result.routes.front().to.push_back(std::move(target));
      }
      continue;
    }
    if (match("where")) {
      expect(":");
      ExprPtr global_condition = block_expression();
      if (result.relation_surface) {
        for (auto& route : result.routes) {
          route.condition = make_binary("and", std::move(route.condition), global_condition);
        }
      } else {
        result.routes.front().condition = std::move(global_condition);
      }
      continue;
    }
    if (match("do")) {
      expect(":");
      std::shared_ptr<ActionExpr> global_action = block_action();
      if (result.relation_surface) {
        const bool already_attached = std::any_of(
            result.routes.begin(), result.routes.end(),
            [](const auto& route) { return static_cast<bool>(route.action); });
        if (already_attached) {
          fail(peek(), "global do cannot overwrite a branch-local ActionPlan lowering");
        }
        for (auto& route : result.routes) route.action = global_action;
      } else {
        result.routes.front().action = std::move(global_action);
      }
      continue;
    }
    if (match("ensure")) {
      expect(":");
      TemporalExprPtr obligation = block_temporal_expression();
      if (std::any_of(result.routes.begin(), result.routes.end(),
                      [](const auto& route) { return static_cast<bool>(route.obligation); })) {
        fail(peek(), "global ensure cannot overwrite a branch-local obligation");
      }
      for (auto& route : result.routes) route.obligation = obligation;
      continue;
    }
    fail(peek(), "expected case, set, from, to, where, do, or ensure");
  }
  dedent();
  if (relation_plan) {
    if (result.routes.front().from.empty()) {
      fail(start, "named state relation requires at least one matcher pattern");
    }
    if (std::any_of(result.routes.begin(), result.routes.end(), [](const auto& route) {
          return !route.to.empty() || route.action || route.obligation;
        })) {
      fail(start,
           "named relation is a pure current-Embedding template; attach "
           "after/set/do/ensure to a transition or Claim");
    }
    for (auto& route : result.routes) route.lexical_context = result.declaration_context;
  }
  return result;
}

}  // namespace dtessl::internal
