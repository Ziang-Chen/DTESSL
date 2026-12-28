#include "parser.hpp"
#include <charconv>

namespace dtessl::internal {

namespace {

class FlatParser {
 public:
  FlatParser(std::vector<Token> tokens, const TypeRegistry& types)
      : tokens_(std::move(tokens)), types_(types) {}

  ExprPtr expression() { return parse_clause_chain(); }

  ComprehensionClause comprehension_clause() {
    ComprehensionClause clause;
    clause.line = peek().line;
    clause.column = peek().column;
    if (peek().kind == TokenKind::Identifier &&
        cursor_ + 1U < tokens_.size() && tokens_[cursor_ + 1U].text == "in") {
      clause.kind = ComprehensionClause::Kind::Generator;
      clause.binding = identifier().text;
      expect("in");
      clause.expression = parse_implication();
    } else {
      clause.kind = ComprehensionClause::Kind::Predicate;
      clause.expression = parse_implication();
    }
    return clause;
  }

  std::vector<ComprehensionClause> comprehension_clauses() {
    std::vector<ComprehensionClause> result;
    do {
      result.push_back(comprehension_clause());
    } while (match(","));
    return result;
  }

  std::shared_ptr<ActionExpr> action() {
    auto result = parse_parallel();
    expect_end();
    return result;
  }

  void expect_end() {
    if (!at_end()) {
      fail(peek(), "unexpected token '" + peek().text + "'");
    }
  }

 private:
  class RecursionGuard {
   public:
    RecursionGuard(std::size_t& depth, const Token& token,
                   std::string_view construct)
        : depth_(depth) {
      constexpr std::size_t recursion_depth_limit = 64U;
      if (depth_ >= recursion_depth_limit) {
        throw Error(std::string(construct) + " exceeds recursion depth limit",
                    token.line, token.column);
      }
      ++depth_;
    }

    ~RecursionGuard() { --depth_; }

    RecursionGuard(const RecursionGuard&) = delete;
    RecursionGuard& operator=(const RecursionGuard&) = delete;

   private:
    std::size_t& depth_;
  };

  const Token& peek() const {
    static const Token end{TokenKind::End, "<end>", 0, 0};
    return cursor_ < tokens_.size() ? tokens_[cursor_] : end;
  }

  [[nodiscard]] bool begins_type_argument() const {
    if (at_end() || peek().text != "<") return false;
    std::size_t depth = 0;
    for (std::size_t index = cursor_; index < tokens_.size(); ++index) {
      if (tokens_[index].text == "<") ++depth;
      else if (tokens_[index].text == ">") {
        if (depth == 0U) return false;
        --depth;
        if (depth == 0U) {
          return index + 1U < tokens_.size() &&
                 tokens_[index + 1U].text == "(";
        }
      }
      if (tokens_[index].kind == TokenKind::Newline ||
          tokens_[index].kind == TokenKind::End) return false;
    }
    return false;
  }

  bool at_end() const { return cursor_ >= tokens_.size() || peek().kind == TokenKind::End; }

  bool match(std::string_view text) {
    if (!at_end() && peek().text == text) {
      ++cursor_;
      return true;
    }
    return false;
  }

  Token take() {
    if (at_end()) {
      fail(peek(), "unexpected end of expression");
    }
    return tokens_[cursor_++];
  }

  Token expect(std::string_view text) {
    if (!match(text)) {
      fail(peek(), "expected '" + std::string(text) + "'");
    }
    return tokens_[cursor_ - 1];
  }

  Token identifier() {
    if (peek().kind != TokenKind::Identifier) {
      fail(peek(), "expected identifier");
    }
    return take();
  }

  Token path_component() {
    if (peek().kind != TokenKind::Identifier && peek().kind != TokenKind::Integer) {
      fail(peek(), "expected field name or tuple index");
    }
    return take();
  }

  DataType parse_type() {
    const RecursionGuard guard(type_depth_, peek(), "type");
    if (match("bool")) return bool_type();
    if (match("int")) return int_type();
    if (match("rational")) return rational_type();
    if (match("string")) return string_type();
    if (match("[")) {
      DataType item = parse_type();
      expect("]");
      return DataType(DataType::Kind::Option, std::move(item));
    }
    if (match("<")) {
      std::vector<DataType> elements;
      do elements.push_back(parse_type()); while (match(","));
      expect(">");
      if (elements.empty() || elements.size() > relation_arity_limit) {
        fail(peek(), "tuple type exceeds arity limit");
      }
      return DataType(DataType::Kind::Tuple, std::move(elements));
    }
    if (match("~")) {
      std::vector<DataType> elements;
      if (match("(")) {
        do {
          elements.push_back(parse_type());
        } while (match(","));
        expect(")");
      } else {
        elements.push_back(parse_type());
      }
      if (elements.empty() || elements.size() > relation_arity_limit) {
        fail(peek(), "relation type exceeds arity limit");
      }
      const bool direct = elements.size() == 1U;
      DataType relation(DataType::Kind::Relation, std::move(elements));
      relation.direct_relation_row = direct;
      return relation;
    }
    if (match("list") || match("set") || match("bag") || match("option")) {
      const std::string constructor = tokens_[cursor_ - 1].text;
      expect("<");
      DataType item = parse_type();
      expect(">");
      if (constructor == "list") return DataType(DataType::Kind::List, std::move(item));
      if (constructor == "set") return DataType(DataType::Kind::Set, std::move(item));
      if (constructor == "bag") return DataType(DataType::Kind::Bag, std::move(item));
      return DataType(DataType::Kind::Option, std::move(item));
    }
    if (match("map") || match("result")) {
      const std::string constructor = tokens_[cursor_ - 1].text;
      expect("<");
      DataType first = parse_type();
      expect(",");
      DataType second = parse_type();
      expect(">");
      return DataType(constructor == "map" ? DataType::Kind::Map : DataType::Kind::Result,
                      std::move(first), std::move(second));
    }
    if (match("tuple")) {
      expect("<");
      std::vector<DataType> elements;
      do {
        elements.push_back(parse_type());
        if (elements.size() > relation_arity_limit) {
          fail(peek(), "tuple/relation type exceeds arity limit");
        }
      } while (match(","));
      expect(">");
      return DataType(DataType::Kind::Tuple, std::move(elements));
    }
    if (match("relation")) {
      std::vector<DataType> elements;
      bool direct = true;
      if (match("<")) {
        // Canonical multi-column Product row. A one-column Product retains
        // the v0 tuple-row binding; canonical unary relations use `relation T`.
        direct = false;
        do elements.push_back(parse_type()); while (match(","));
        expect(">");
      } else if (match("(")) {
        // v0 migration spelling for a multi-column Product row.
        do elements.push_back(parse_type()); while (match(","));
        expect(")");
      } else {
        elements.push_back(parse_type());
      }
      if (elements.empty() || elements.size() > relation_arity_limit) {
        fail(peek(), "relation type exceeds arity limit");
      }
      DataType relation(DataType::Kind::Relation, std::move(elements));
      relation.direct_relation_row = direct && relation.elements.size() == 1U;
      return relation;
    }
    Token name = identifier();
    if (!types_.contains(name.text)) fail(name, "unknown nominal type '" + name.text + "'");
    DataType result(DataType::Kind::Named, std::move(name.text));
    if (match("<")) {
      do result.elements.push_back(parse_type()); while (match(","));
      expect(">");
      if (types_.at(result.name).kind != TypeDefinition::Kind::Name) {
        fail(name, "type arguments currently require a name/typed-class declaration");
      }
    }
    return result;
  }

  // A comma at expression-block level is the compact spelling of logical
  // conjunction.  Commas inside <...>, calls and declarations are consumed by
  // those structural grammars before this rule sees them.
  ExprPtr parse_clause_chain() {
    ExprPtr result = parse_implication();
    while (match(",")) {
      result = make_binary("and", std::move(result), parse_implication());
    }
    return result;
  }

  ExprPtr parse_implication() {
    const RecursionGuard guard(expression_depth_, peek(), "expression");
    auto left = parse_or();
    if (match("->")) {
      return make_binary("->", std::move(left), parse_implication());
    }
    return left;
  }

  ExprPtr parse_or() {
    auto left = parse_and();
    while (match("or")) {
      left = make_binary("or", std::move(left), parse_and());
    }
    return left;
  }

  ExprPtr parse_and() {
    auto left = parse_compare();
    while (match("and")) {
      left = make_binary("and", std::move(left), parse_compare());
    }
    return left;
  }

  ExprPtr parse_compare() {
    auto left = parse_add();
    static const std::unordered_set<std::string> operators{
        "=", "==", "!=", "<", "<=", ">", ">=", "in"};
    if (!at_end() && operators.contains(peek().text) &&
        !(peek().text == ">" && tuple_literal_depth_ != 0U)) {
      const std::string op = take().text;
      return make_relation_match(op, std::move(left), parse_add());
    }
    if (match("~")) {
      // Composite runtime filter:
      //   <a,b> ~ (a ~ Pa, b ~ Pb) ~ Pab
      // lowers to `(a~Pa and b~Pb) and (<a,b>~Pab)`.  The original subject is
      // retained for every trailing relation match.
      const ExprPtr subject = left;
      ExprPtr result;
      if (match("(")) {
        result = parse_clause_chain();
        expect(")");
        if (!match("~")) {
          fail(peek(), "composite relation filter needs a trailing '~ relation'");
        }
      }
      do {
        ExprPtr match_expr = make_relation_match("~", subject, parse_add());
        result = result ? make_binary("and", std::move(result), std::move(match_expr))
                        : std::move(match_expr);
      } while (match("~"));
      result->relation_expression = true;
      return result;
    }
    return left;
  }

  ExprPtr parse_add() {
    auto left = parse_multiply();
    while (!at_end() && (peek().text == "+" || peek().text == "-")) {
      const std::string op = take().text;
      left = make_binary(op, std::move(left), parse_multiply());
    }
    return left;
  }

  ExprPtr parse_multiply() {
    auto left = parse_unary();
    while (!at_end() && (peek().text == "*" || peek().text == "/")) {
      const std::string op = take().text;
      left = make_binary(op, std::move(left), parse_unary());
    }
    return left;
  }

  ExprPtr parse_unary() {
    if (match("not")) {
      return make_unary("not", parse_unary());
    }
    if (match("-")) {
      return make_unary("-", parse_unary());
    }
    return parse_primary();
  }

  ExprPtr parse_primary() {
    if (match("(")) {
      auto first = parse_implication();
      // v0 migration input.  Canonical tuple literals use <...>; retaining
      // this parser arm keeps old artifacts readable without leaving an
      // ambiguity in the new relation-filter grammar.
      if (match(",")) {
        auto tuple = std::make_shared<Expr>();
        tuple->kind = Expr::Kind::Construct;
        tuple->text = "tuple";
        tuple->line = first->line;
        tuple->column = first->column;
        tuple->children.push_back(std::move(first));
        do tuple->children.push_back(parse_implication()); while (match(","));
        expect(")");
        return tuple;
      }
      expect(")");
      return first;
    }
    if (match("<")) {
      const Token start = tokens_.at(cursor_ - 1U);
      auto tuple = std::make_shared<Expr>();
      tuple->kind = Expr::Kind::Construct;
      tuple->text = "tuple";
      tuple->line = start.line;
      tuple->column = start.column;
      if (match(">")) fail(start, "tuple literal cannot be empty");
      ++tuple_literal_depth_;
      do tuple->children.push_back(parse_implication()); while (match(","));
      --tuple_literal_depth_;
      expect(">");
      return tuple;
    }
    if (match("{")) {
      const Token start = tokens_.at(cursor_ - 1U);
      const auto branch = [&](ExprPtr projection) {
        auto item = std::make_shared<Expr>();
        item->kind = Expr::Kind::Comprehension;
        item->text = "set";
        item->line = start.line;
        item->column = start.column;
        item->left = std::move(projection);
        return item;
      };
      std::vector<ExprPtr> branches;
      ExprPtr current = branch(parse_implication());
      expect(":");
      current->clauses.push_back(comprehension_clause());
      while (match(",")) {
        if (peek().kind == TokenKind::Identifier &&
            cursor_ + 1U < tokens_.size() && tokens_[cursor_ + 1U].text == ":") {
          const Token projection = identifier();
          branches.push_back(std::move(current));
          current = branch(make_name(projection.text, projection.line,
                                     projection.column));
          expect(":");
        }
        current->clauses.push_back(comprehension_clause());
      }
      branches.push_back(std::move(current));
      expect("}");
      if (branches.size() == 1U) return branches.front();
      auto result = std::make_shared<Expr>();
      result->kind = Expr::Kind::Comprehension;
      result->text = "set_union";
      result->line = start.line;
      result->column = start.column;
      result->children = std::move(branches);
      return result;
    }
    if (peek().text == "exists" || peek().text == "E" || peek().text == "all" ||
        peek().text == "A") {
      const Token start = take();
      const std::string quantifier = start.text;
      const std::string variable = identifier().text;
      if (!match("~")) expect("in");
      auto domain = parse_add();
      if (!match("where")) expect(":");
      auto predicate = parse_implication();
      auto result = std::make_shared<Expr>();
      result->kind = quantifier == "exists" || quantifier == "E"
                         ? Expr::Kind::Exists
                         : Expr::Kind::ForAll;
      result->text = variable;
      result->left = std::move(domain);
      result->right = std::move(predicate);
      result->line = start.line;
      result->column = start.column;
      return result;
    }
    if (peek().text == "select") {
      const Token start = take();
      auto result = std::make_shared<Expr>();
      result->kind = Expr::Kind::Select;
      result->text = identifier().text;
      if (!match("~")) expect("in");
      result->left = parse_add();
      if (!match("where")) expect(":");
      result->right = parse_implication();
      expect("by");
      expect("lex");
      expect("(");
      do {
        result->children.push_back(parse_implication());
      } while (match(","));
      expect(")");
      result->line = start.line;
      result->column = start.column;
      return result;
    }
    if (peek().text == "match") {
      const Token start = take();
      auto result = std::make_shared<Expr>();
      result->kind = Expr::Kind::Match;
      result->line = start.line;
      result->column = start.column;
      if (match("(")) {
        result->left = parse_implication();
        expect(")");
      } else {
        std::string scrutinee = identifier().text;
        while (match(".")) scrutinee += "." + path_component().text;
        result->left = make_name(std::move(scrutinee));
      }
      expect("{");
      do {
        MatchArm arm;
        if (match("[")) {
          if (match("]")) {
            arm.constructor = "none";
          } else {
            arm.constructor = "some";
            arm.binding = identifier().text;
            expect("]");
          }
        } else if (match("_")) {
          arm.wildcard = true;
        } else {
          arm.constructor = identifier().text;
          while (match(".")) arm.constructor += "." + identifier().text;
          if (match("(")) {
            arm.binding = identifier().text;
            expect(")");
          }
        }
        expect("->");
        arm.body = parse_implication();
        result->arms.push_back(std::move(arm));
      } while (match(","));
      expect("}");
      return result;
    }
    if (peek().text == "count") {
      const Token start = take();
      expect("(");
      auto result = std::make_shared<Expr>();
      result->kind = Expr::Kind::Count;
      result->left = parse_implication();
      expect(")");
      result->line = start.line;
      result->column = start.column;
      return result;
    }
    if (peek().text == "insert" || peek().text == "erase") {
      const Token start = take();
      const bool inserting = start.text == "insert";
      expect("(");
      auto result = std::make_shared<Expr>();
      result->kind = inserting ? Expr::Kind::SetInsert : Expr::Kind::SetErase;
      result->left = parse_implication();
      expect(",");
      result->right = parse_implication();
      expect(")");
      result->line = start.line;
      result->column = start.column;
      return result;
    }
    if (match("[")) {
      auto result = std::make_shared<Expr>();
      result->kind = Expr::Kind::OptionLiteral;
      if (!match("]")) {
        result->children.push_back(parse_implication());
        expect("]");
      }
      return result;
    }
    if (peek().kind == TokenKind::Integer) {
      const Token token = take();
      try {
        return make_literal(Value(ExactInt::parse(token.text)), token.line, token.column);
      } catch (const Error& error) {
        fail(token, error.what());
      }
    }
    if (peek().kind == TokenKind::String) {
      const Token token = take();
      return make_literal(Value(token.text), token.line, token.column);
    }
    if (peek().text == "true") {
      const Token token = take();
      return make_literal(Value(true), token.line, token.column);
    }
    if (peek().text == "false") {
      const Token token = take();
      return make_literal(Value(false), token.line, token.column);
    }
    Token name = identifier();
    std::string path = std::move(name.text);
    while (match(".")) {
      path += "." + path_component().text;
    }
    std::optional<DataType> type_argument;
    if (begins_type_argument() && match("<")) {
      std::vector<DataType> arguments;
      do arguments.push_back(parse_type()); while (match(","));
      expect(">");
      type_argument = arguments.size() == 1U
                          ? arguments.front()
                          : DataType(DataType::Kind::Tuple, std::move(arguments));
    }
    if (path == "relation" && match("{")) {
      auto result = std::make_shared<Expr>();
      result->kind = Expr::Kind::Comprehension;
      result->text = "relation";
      result->line = name.line;
      result->column = name.column;
      result->left = parse_implication();
      expect(":");
      result->clauses = comprehension_clauses();
      expect("}");
      return result;
    }
    if (match("{")) {
      auto result = std::make_shared<Expr>();
      result->kind = Expr::Kind::RecordConstruct;
      result->text = std::move(path);
      result->line = name.line;
      result->column = name.column;
      if (!match("}")) {
        do {
          result->names.push_back(identifier().text);
          expect(":");
          result->children.push_back(parse_implication());
        } while (match(","));
        expect("}");
      }
      return result;
    }
    if (match("(")) {
      auto result = std::make_shared<Expr>();
      result->kind = Expr::Kind::Construct;
      result->text = std::move(path);
      result->type_argument = std::move(type_argument);
      result->line = name.line;
      result->column = name.column;
      const auto named = types_.find(result->text);
      if (named != types_.end() && named->second.kind == TypeDefinition::Kind::Name) {
        result->kind = Expr::Kind::NameConstruct;
        if (match(")")) fail(peek(), "name constructor requires one atom");
        const Token atom = identifier();
        result->children.push_back(make_literal(Value(atom.text)));
        expect(")");
      } else if (!match(")")) {
        do {
          result->children.push_back(parse_implication());
        } while (match(","));
        expect(")");
      }
      return result;
    }
    if (type_argument) fail(peek(), "type argument requires a constructor call");
    if (const std::size_t dot = path.rfind('.'); dot != std::string::npos) {
      const auto definition = types_.find(path.substr(0, dot));
      if (definition != types_.end() &&
          definition->second.kind == TypeDefinition::Kind::Variant) {
        const std::string constructor = path.substr(dot + 1U);
        const auto found = std::find_if(
            definition->second.constructors.begin(), definition->second.constructors.end(),
            [&](const VariantConstructor& item) { return item.name == constructor; });
        if (found != definition->second.constructors.end() && !found->payload) {
          auto result = std::make_shared<Expr>();
          result->kind = Expr::Kind::Construct;
          result->text = std::move(path);
          result->line = name.line;
          result->column = name.column;
          return result;
        }
      }
    }
    return make_name(std::move(path), name.line, name.column);
  }

  std::shared_ptr<ActionExpr> parse_parallel() {
    std::vector<std::shared_ptr<ActionExpr>> children;
    children.push_back(parse_sequence());
    while (match("|")) {
      children.push_back(parse_sequence());
    }
    if (children.size() == 1) {
      return children.front();
    }
    auto result = std::make_shared<ActionExpr>();
    result->kind = ActionExpr::Kind::Parallel;
    result->children = std::move(children);
    return result;
  }

  std::shared_ptr<ActionExpr> parse_sequence() {
    std::vector<std::shared_ptr<ActionExpr>> children;
    children.push_back(parse_action_primary());
    while (match(",")) {
      children.push_back(parse_action_primary());
    }
    if (children.size() == 1) {
      return children.front();
    }
    auto result = std::make_shared<ActionExpr>();
    result->kind = ActionExpr::Kind::Sequence;
    result->children = std::move(children);
    return result;
  }

  std::shared_ptr<ActionExpr> parse_action_primary() {
    if (match("(")) {
      auto result = parse_parallel();
      expect(")");
      return result;
    }
    auto result = std::make_shared<ActionExpr>();
    const Token first = identifier();
    if (match("(")) {
      result->kind = ActionExpr::Kind::DoCall;
      result->function = first.text;
    } else {
      result->label = first.text;
      expect(":");
      if (match("$")) {
        result->kind = ActionExpr::Kind::Call;
        result->function = identifier().text;
        while (match(".")) {
          result->function += "." + identifier().text;
        }
      } else {
        result->kind = ActionExpr::Kind::DoCall;
        result->function = identifier().text;
      }
      expect("(");
    }
    if (!match(")")) {
      do {
        result->arguments.push_back(parse_implication());
      } while (match(","));
      expect(")");
    }
    if (result->kind == ActionExpr::Kind::Call && match("@")) {
      result->context = identifier().text;
      while (match(".")) {
        result->context += "." + identifier().text;
      }
    }
    return result;
  }

  std::vector<Token> tokens_;
  const TypeRegistry& types_;
  std::size_t cursor_{0};
  std::size_t expression_depth_{0};
  std::size_t type_depth_{0};
  std::size_t tuple_literal_depth_{0};
};

// Temporal predicates use the same expression parser as guards and invariants.
class TemporalParser {
 public:
  TemporalParser(std::vector<Token> tokens, const TypeRegistry& types)
      : tokens_(std::move(tokens)), types_(types) {}

  TemporalExprPtr expression() {
    if (tokens_.empty()) throw Error("empty temporal expression");
    return segment(0U, tokens_.size());
  }

 private:
  [[nodiscard]] std::vector<std::pair<std::size_t, std::size_t>> arguments(
      std::size_t begin, std::size_t end) const {
    std::vector<std::pair<std::size_t, std::size_t>> result;
    std::size_t depth = 0;
    std::size_t product_depth = 0;
    std::size_t item = begin;
    for (std::size_t index = begin; index < end; ++index) {
      if (tokens_[index].text == "(" || tokens_[index].text == "[" ||
          tokens_[index].text == "{") {
        ++depth;
      } else if (tokens_[index].text == ")" || tokens_[index].text == "]" ||
                 tokens_[index].text == "}") {
        if (depth == 0U) fail(tokens_[index], "unmatched temporal delimiter");
        --depth;
      } else if (tokens_[index].text == "<" &&
                 (index == begin || tokens_[index - 1U].text == "(" ||
                  tokens_[index - 1U].text == ",")) {
        ++product_depth;
      } else if (tokens_[index].text == ">" && product_depth != 0U) {
        --product_depth;
      } else if (tokens_[index].text == "," && depth == 0U &&
                 product_depth == 0U) {
        if (item == index) fail(tokens_[index], "empty temporal argument");
        result.emplace_back(item, index);
        item = index + 1U;
      }
    }
    if (depth != 0U || product_depth != 0U) {
      fail(tokens_[begin], "unterminated temporal argument");
    }
    if (item == end) fail(tokens_[end - 1U], "empty temporal argument");
    result.emplace_back(item, end);
    return result;
  }

  [[nodiscard]] bool complete_call(std::size_t begin, std::size_t end) const {
    if (end - begin < 3U || tokens_[begin + 1U].text != "(" ||
        tokens_[end - 1U].text != ")") return false;
    std::size_t depth = 0;
    for (std::size_t index = begin + 1U; index < end; ++index) {
      if (tokens_[index].text == "(") ++depth;
      else if (tokens_[index].text == ")") {
        if (depth == 0U) return false;
        --depth;
        if (depth == 0U && index + 1U != end) return false;
      }
    }
    return depth == 0U;
  }

  TemporalExprPtr segment(std::size_t begin, std::size_t end) {
    if (begin >= end) throw Error("empty temporal expression");
    std::size_t delimiter_depth = 0U;
    std::size_t relation_operator = end;
    for (std::size_t index = begin; index < end; ++index) {
      if (tokens_[index].text == "(" || tokens_[index].text == "[" ||
          tokens_[index].text == "{") {
        ++delimiter_depth;
      } else if (tokens_[index].text == ")" || tokens_[index].text == "]" ||
                 tokens_[index].text == "}") {
        if (delimiter_depth == 0U) fail(tokens_[index], "unmatched temporal delimiter");
        --delimiter_depth;
      } else if (tokens_[index].text == "~" && delimiter_depth == 0U) {
        relation_operator = index;
        break;
      }
    }
    if (relation_operator != end && relation_operator + 2U == end &&
        tokens_[relation_operator + 1U].text == "happens_before") {
      const bool product_subject =
          relation_operator > begin + 2U &&
          ((tokens_[begin].text == "<" &&
            tokens_[relation_operator - 1U].text == ">") ||
           (tokens_[begin].text == "(" &&
            tokens_[relation_operator - 1U].text == ")"));
      if (!product_subject) {
        fail(tokens_[relation_operator],
             "happens_before subject must be an ordered pair '<first, second>'");
      }
      const auto subjects = arguments(begin + 1U, relation_operator - 1U);
      if (subjects.size() != 2U) {
        fail(tokens_[relation_operator], "happens_before needs two temporal subjects");
      }
      return make_trace_relation_match(
          "happens_before",
          segment(subjects[0].first, subjects[0].second),
          segment(subjects[1].first, subjects[1].second));
    }
    const std::string& name = tokens_[begin].text;
    static const std::unordered_set<std::string_view> temporal_calls{
        "always", "eventually", "until", "within", "since", "never",
        "before", "weak_until"};
    if (temporal_calls.contains(name) && complete_call(begin, end)) {
      const auto args = arguments(begin + 2U, end - 1U);
      const auto unary = [&](TemporalExpr::Kind kind) {
        if (args.size() != 1U) fail(tokens_[begin], name + " needs one argument");
        return make_temporal_unary(kind, segment(args[0].first, args[0].second));
      };
      const auto binary = [&](TemporalExpr::Kind kind) {
        if (args.size() != 2U) fail(tokens_[begin], name + " needs two arguments");
        return make_temporal_binary(kind,
                                    segment(args[0].first, args[0].second),
                                    segment(args[1].first, args[1].second));
      };
      if (name == "always") return unary(TemporalExpr::Kind::Always);
      if (name == "eventually") return unary(TemporalExpr::Kind::Eventually);
      if (name == "until") return binary(TemporalExpr::Kind::Until);
      if (name == "since") return binary(TemporalExpr::Kind::Since);
      if (name == "within") {
        if (args.size() != 2U || args[0].second - args[0].first != 1U ||
            tokens_[args[0].first].kind != TokenKind::Integer) {
          fail(tokens_[begin], "within needs an integer bound and one property");
        }
        std::uint64_t bound = 0;
        const Token& token = tokens_[args[0].first];
        const auto parsed = std::from_chars(token.text.data(),
                                            token.text.data() + token.text.size(), bound);
        if (parsed.ec != std::errc{} || parsed.ptr != token.text.data() + token.text.size()) {
          fail(token, "invalid within bound");
        }
        auto result = make_temporal_unary(
            TemporalExpr::Kind::Within, segment(args[1].first, args[1].second));
        result->bound = bound;
        return result;
      }
      if (name == "never") {
        if (args.size() != 1U) fail(tokens_[begin], "never needs one argument");
        return make_temporal_unary(
            TemporalExpr::Kind::Always,
            make_temporal_unary(TemporalExpr::Kind::Not,
                                segment(args[0].first, args[0].second)));
      }
      if (name == "before") {
        if (args.size() != 2U) fail(tokens_[begin], "before needs two arguments");
        return make_trace_relation_match(
            "happens_before",
            segment(args[0].first, args[0].second),
            segment(args[1].first, args[1].second));
      }
      // weak_until(p, q) is a library-level definition: (p until q) or
      // always(p).  The Solver sees only core operators.
      if (args.size() != 2U) fail(tokens_[begin], "weak_until needs two arguments");
      TemporalExprPtr left = segment(args[0].first, args[0].second);
      TemporalExprPtr right = segment(args[1].first, args[1].second);
      return make_temporal_binary(
          TemporalExpr::Kind::Or,
          make_temporal_binary(TemporalExpr::Kind::Until, left, right),
          make_temporal_unary(TemporalExpr::Kind::Always, left));
    }
    std::vector<Token> atom(tokens_.begin() + static_cast<std::ptrdiff_t>(begin),
                            tokens_.begin() + static_cast<std::ptrdiff_t>(end));
    return make_temporal_atom(parse_expression(std::move(atom), types_));
  }

  std::vector<Token> tokens_;
  const TypeRegistry& types_;
};

}  // namespace

ExprPtr parse_expression(std::vector<Token> tokens, const TypeRegistry& types) {
  FlatParser parser(std::move(tokens), types);
  auto result = parser.expression();
  parser.expect_end();
  return result;
}

std::vector<ComprehensionClause> parse_clauses(std::vector<Token> tokens,
                                              const TypeRegistry& types) {
  FlatParser parser(std::move(tokens), types);
  auto result = parser.comprehension_clauses();
  parser.expect_end();
  return result;
}

TemporalExprPtr parse_temporal(std::vector<Token> tokens, const TypeRegistry& types) {
  return TemporalParser(std::move(tokens), types).expression();
}

std::shared_ptr<ActionExpr> parse_action(std::vector<Token> tokens, const TypeRegistry& types) {
  return FlatParser(std::move(tokens), types).action();
}

}  // namespace dtessl::internal
