#include "parser.hpp"
#include "type_model.hpp"

#include <functional>

namespace dtessl::internal {

StateSchema Parser::state() {
  const Token start = peek();
  expect("state");
  StateSchema schema;
  schema.line = start.line;
  schema.column = start.column;
  schema.name = identifier();
  if (match("@")) schema.context = identifier();
  bool saw_extensions = false;
  for (;;) {
    if (match("initial")) {
      if (schema.initial) fail(start, "state repeats initial");
      schema.initial = true;
      continue;
    }
    if (at("[")) {
      if (saw_extensions) fail(peek(), "state repeats declaration extensions");
      saw_extensions = true;
      schema.captures = declaration_extensions(false).captures;
      continue;
    }
    break;
  }
  schema.root.kind = StateSchemaNode::Kind::Product;
  schema.root.name = schema.name;
  schema.root.canonical_path = schema.name;
  schema.root.line = start.line;
  schema.root.column = start.column;

  const auto field_node = [&]() {
    StateSchemaNode node;
    node.kind = StateSchemaNode::Kind::Value;
    Field field{"", bool_type(), Value(false), Field::Merge::Reject};
    const Token field_start = peek();
    field.name = identifier();
    field.line = field_start.line;
    field.column = field_start.column;
    expect(":");
    field.type = declared_type();
    expect("=");
    field.initial = initial_value(*field.type);
    if (!static_type_constraint_accepts(field.initial, *field.type, types_)) {
      fail(field_start, "initial value is outside the declared finite domain");
    }
    if (match("merge")) {
      if (match("equal")) field.merge = Field::Merge::Equal;
      else if (match("union")) field.merge = Field::Merge::Union;
      else fail(peek(), "expected equal or union merge relation");
      if (field.merge == Field::Merge::Union && field.type->kind != DataType::Kind::Set) {
        fail(tokens_[cursor_ - 1], "union merge needs a set type");
      }
    }
    node.name = field.name;
    node.value = std::move(field);
    node.line = field_start.line;
    node.column = field_start.column;
    return node;
  };

  const auto inline_invariant = [&]() {
    const Token invariant_start = peek();
    expect("invariant");
    expect("(");
    std::vector<Token> expression_tokens;
    std::size_t depth = 0U;
    while (!(at(")") && depth == 0U)) {
      if (at(TokenKind::End) || at(TokenKind::Newline)) {
        fail(invariant_start, "unterminated recursive invariant");
      }
      Token token = take();
      if (token.text == "(" || token.text == "[" || token.text == "{") ++depth;
      else if (token.text == ")" || token.text == "]" || token.text == "}") --depth;
      expression_tokens.push_back(std::move(token));
    }
    expect(")");
    if (expression_tokens.empty()) fail(invariant_start, "recursive invariant is empty");
    return parse_expression(std::move(expression_tokens), types_);
  };

  std::size_t anonymous_case_index = 0U;
  std::size_t composite_branch_index = 0U;
  std::function<StateSchemaNode()> choice_group;
  std::function<StateSchemaNode()> control;
  std::function<StateSchemaNode(bool)> case_group;
  std::function<void(StateSchemaNode&)> block_members;
  control = [&]() {
    const Token node_start = peek();
    StateSchemaNode node;
    node.kind = StateSchemaNode::Kind::Control;
    node.name = identifier();
    node.line = node_start.line;
    node.column = node_start.column;
    if (match("(")) {
      if (match(")")) fail(node_start, "nested control state cannot be empty");
      do {
        if (at("invariant")) node.invariants.push_back(inline_invariant());
        else if (at("case")) node.children.push_back(case_group(false));
        else if (peek(1).text == ":") node.children.push_back(field_node());
        else node.children.push_back(choice_group());
      } while (match(","));
      expect(")");
    }
    return node;
  };
  choice_group = [&]() {
    const Token group_start = peek();
    StateSchemaNode group;
    group.kind = StateSchemaNode::Kind::Choice;
    group.name = identifier();
    group.line = group_start.line;
    group.column = group_start.column;
    expect("(");
    group.children.push_back(control());
    while (match("|")) group.children.push_back(control());
    expect(")");
    if (group.children.size() < 2U) {
      fail(group_start, "nested state choice needs at least two alternatives");
    }
    return group;
  };

  block_members = [&](StateSchemaNode& owner) {
    while (!at(TokenKind::Dedent)) {
      if (match("invariant")) {
        expect(":");
        owner.invariants.push_back(block_expression());
        continue;
      }
      if (at("case")) {
        owner.children.push_back(case_group(true));
        continue;
      }
      if (peek(1).text == ":") {
        owner.children.push_back(field_node());
        newline();
        continue;
      }
      owner.children.push_back(choice_group());
      static_cast<void>(match(","));
      newline();
    }
  };
  case_group = [&](bool allow_block) {
    const Token case_start = peek();
    expect("case");
    StateSchemaNode group;
    group.kind = StateSchemaNode::Kind::Choice;
    group.line = case_start.line;
    group.column = case_start.column;
    group.name = at(":")
        ? "case" + std::to_string(++anonymous_case_index)
        : identifier();
    expect(":");

    const auto branch = [&]() {
      if (!match("(")) {
        StateSchemaNode item = control();
        if (allow_block && match(":")) {
          newline();
          indent();
          block_members(item);
          dedent();
        }
        return item;
      }
      const Token branch_start = tokens_.at(cursor_ - 1U);
      StateSchemaNode item;
      item.kind = StateSchemaNode::Kind::Control;
      item.name = "branch" + std::to_string(++composite_branch_index);
      item.product_branch = true;
      item.line = branch_start.line;
      item.column = branch_start.column;
      if (match(")")) fail(branch_start, "composite state branch cannot be empty");
      do item.children.push_back(control()); while (match(","));
      expect(")");
      return item;
    };

    const bool block = allow_block && at(TokenKind::Newline);
    if (block) {
      newline();
      indent();
      group.children.push_back(branch());
      newline();
      while (match("|")) {
        group.children.push_back(branch());
        newline();
      }
      dedent();
    } else {
      group.children.push_back(branch());
      while (match("|")) group.children.push_back(branch());
    }
    if (group.children.size() < 2U) {
      fail(case_start, "state case needs at least two alternatives");
    }
    return group;
  };

  const bool compact = match("=");
  if (compact) {
    schema.initial = true;
    if (at(";")) fail(peek(), "compact recursive state cannot be empty");
    do {
      if (at("invariant")) schema.invariants.push_back(inline_invariant());
      else if (at("case")) schema.root.children.push_back(case_group(false));
      else if (peek(1).text == ":") schema.root.children.push_back(field_node());
      else schema.root.children.push_back(choice_group());
    } while (match(","));
    expect(";");
    newline();
  } else {
    expect(":");
    newline();
    indent();
    while (!at(TokenKind::Dedent)) {
      if (match("invariant")) {
        expect(":");
        schema.invariants.push_back(block_expression());
        continue;
      }
      if (at("case")) {
        schema.root.children.push_back(case_group(true));
        continue;
      }
      else if (peek(1).text == ":") schema.root.children.push_back(field_node());
      else schema.root.children.push_back(choice_group());
      static_cast<void>(match(","));
      newline();
    }
    dedent();
  }
  return schema;
}

}  // namespace dtessl::internal
