#include "internal_ast.hpp"
#include "dtessl/language_service.hpp"

#include <charconv>
#include <cctype>
#include <iterator>

namespace dtessl {
using namespace internal;
namespace internal {
namespace {

enum class TokenKind { Identifier, Integer, String, Symbol, Newline, Indent, Dedent, End };

struct Token {
  TokenKind kind;
  std::string text;
  std::size_t line;
  std::size_t column;
  std::size_t offset{0};
  std::size_t length{0};
};

[[noreturn]] void fail(const Token& token, const std::string& message) {
  throw Error(message, token.line, token.column);
}

SyntaxClass identifier_syntax(std::string_view text) {
  static const std::unordered_set<std::string_view> builtin_types{
      "bool", "int", "rational", "string", "list", "set", "map", "bag",
      "tuple", "relation", "option", "result", "typetrait", "int8",
      "uint8", "int16", "uint16", "int32", "uint32", "int64", "uint64"};
  static const std::unordered_set<std::string_view> keywords{
      "name", "record", "variant", "enum", "newtype", "port", "state", "initial",
      "invariant", "transition", "from", "to", "where", "do", "merge",
      "equal", "union", "and", "or", "not", "in", "exists", "select",
      "by", "lex", "match", "E", "A", "true", "false", "none", "some",
      "ok", "err", "round", "trace", "replay", "capture", "closed",
      "projected", "Claim", "always", "eventually", "until", "within",
      "since", "never", "before", "weak_until", "case", "function",
      "procedure", "initial", "inject", "when", "ensure", "trans",
      "optimized_score", "fixed", "inherited", "idempotent_by",
      "consistent_by", "nondeterministic", "opaque", "delivery",
      "at_most_once", "at_least_once", "ordering", "ordered_by",
      "unordered", "retry", "safe", "forbidden", "reconcile", "suppress",
      "reinject"};
  if (builtin_types.contains(text)) return SyntaxClass::BuiltinType;
  if (keywords.contains(text)) return SyntaxClass::Keyword;
  return SyntaxClass::Identifier;
}

SourceRange source_range(std::size_t line, std::size_t column,
                         std::size_t offset, std::size_t length) {
  return {{line, column, offset}, {line, column + length, offset + length}};
}

std::vector<Token> lex(std::string_view source,
                       std::vector<HighlightToken>* highlights = nullptr) {
  std::vector<Token> result;
  std::vector<std::size_t> indents{0};
  std::size_t offset = 0;
  std::size_t line_number = 1;
  std::size_t delimiter_depth = 0;

  const auto highlight = [&](SyntaxClass syntax, std::size_t column,
                             std::size_t absolute_offset, std::size_t length) {
    if (highlights != nullptr && length != 0) {
      highlights->push_back(
          {syntax, source_range(line_number, column, absolute_offset, length)});
    }
  };

  while (offset <= source.size()) {
    const std::size_t line_end = source.find('\n', offset);
    const std::size_t count = line_end == std::string_view::npos
                                  ? source.size() - offset
                                  : line_end - offset;
    std::string_view line = source.substr(offset, count);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    std::size_t indent = 0;
    while (indent < line.size() && line[indent] == ' ') {
      ++indent;
    }
    if (indent < line.size() && line[indent] == '\t') {
      throw Error("tabs are not allowed for indentation", line_number, indent + 1);
    }

    std::size_t first = indent;
    while (first < line.size() && std::isspace(static_cast<unsigned char>(line[first])) != 0) {
      ++first;
    }
    const bool comment_only = first < line.size() && line.substr(first, 2) == "//";
    if (comment_only) {
      highlight(SyntaxClass::Comment, first + 1, offset + first, line.size() - first);
    }
    const bool blank = first == line.size() || comment_only;
    if (!blank) {
      if (delimiter_depth == 0) {
        if (indent > indents.back()) {
          indents.push_back(indent);
          result.push_back({TokenKind::Indent, "<indent>", line_number, 1, offset, 0});
        } else {
          while (indent < indents.back()) {
            indents.pop_back();
            result.push_back({TokenKind::Dedent, "<dedent>", line_number, 1, offset, 0});
          }
          if (indent != indents.back()) {
            throw Error("indentation does not match an outer block", line_number, 1);
          }
        }
      }

      std::size_t cursor = indent;
      while (cursor < line.size()) {
        const unsigned char ch = static_cast<unsigned char>(line[cursor]);
        if (std::isspace(ch) != 0) {
          ++cursor;
          continue;
        }
        if (line.substr(cursor, 2) == "//") {
          highlight(SyntaxClass::Comment, cursor + 1, offset + cursor,
                    line.size() - cursor);
          break;
        }
        const std::size_t column = cursor + 1;
        if (std::isalpha(ch) != 0 || ch == '_') {
          const std::size_t begin = cursor++;
          while (cursor < line.size()) {
            const unsigned char next = static_cast<unsigned char>(line[cursor]);
            if (std::isalnum(next) == 0 && next != '_') {
              break;
            }
            ++cursor;
          }
          const std::string text(line.substr(begin, cursor - begin));
          result.push_back({TokenKind::Identifier, text, line_number, column,
                            offset + begin, cursor - begin});
          highlight(identifier_syntax(text), column, offset + begin, cursor - begin);
          continue;
        }
        if (std::isdigit(ch) != 0) {
          const std::size_t begin = cursor++;
          while (cursor < line.size() &&
                 std::isdigit(static_cast<unsigned char>(line[cursor])) != 0) {
            ++cursor;
          }
          result.push_back({TokenKind::Integer, std::string(line.substr(begin, cursor - begin)),
                            line_number, column, offset + begin, cursor - begin});
          highlight(SyntaxClass::Number, column, offset + begin, cursor - begin);
          continue;
        }
        if (ch == '"') {
          const std::size_t begin = cursor;
          ++cursor;
          std::string value;
          bool closed = false;
          while (cursor < line.size()) {
            char item = line[cursor++];
            if (item == '"') {
              closed = true;
              break;
            }
            if (item == '\\') {
              if (cursor == line.size()) {
                throw Error("unfinished string escape", line_number, column);
              }
              const char escaped = line[cursor++];
              switch (escaped) {
                case 'n': value.push_back('\n'); break;
                case 'r': value.push_back('\r'); break;
                case 't': value.push_back('\t'); break;
                case '\\': value.push_back('\\'); break;
                case '"': value.push_back('"'); break;
                default: throw Error("unsupported string escape", line_number, cursor);
              }
            } else {
              value.push_back(item);
            }
          }
          if (!closed) {
            throw Error("unterminated string", line_number, column);
          }
          result.push_back({TokenKind::String, std::move(value), line_number, column,
                            offset + begin, cursor - begin});
          highlight(SyntaxClass::String, column, offset + begin, cursor - begin);
          continue;
        }

        const std::string_view two = line.substr(cursor, 2);
        if (two == "<=" || two == ">=" || two == "!=" || two == "==" || two == "->") {
          result.push_back({TokenKind::Symbol, std::string(two), line_number, column,
                            offset + cursor, 2});
          highlight(SyntaxClass::Operator, column, offset + cursor, 2);
          cursor += 2;
          continue;
        }
        static constexpr std::string_view symbols = "@:$,|;&(){}[]<>=+-.*~/";
        if (symbols.find(static_cast<char>(ch)) != std::string_view::npos) {
          if (ch == '(' || ch == '[' || ch == '{') {
            ++delimiter_depth;
          } else if (ch == ')' || ch == ']' || ch == '}') {
            if (delimiter_depth == 0) {
              throw Error("unmatched closing delimiter", line_number, column);
            }
            --delimiter_depth;
          }
          result.push_back({TokenKind::Symbol, std::string(1, static_cast<char>(ch)), line_number,
                            column, offset + cursor, 1});
          static constexpr std::string_view operators = "|<>=+-*/~";
          highlight(operators.find(static_cast<char>(ch)) != std::string_view::npos
                        ? SyntaxClass::Operator
                        : SyntaxClass::Punctuation,
                    column, offset + cursor, 1);
          ++cursor;
          continue;
        }
        throw Error("unexpected character", line_number, column);
      }
      if (delimiter_depth == 0) {
        result.push_back({TokenKind::Newline, "<newline>", line_number, line.size() + 1,
                          offset + line.size(), 0});
      }
    }

    if (line_end == std::string_view::npos) {
      break;
    }
    offset = line_end + 1;
    ++line_number;
  }

  while (indents.size() > 1) {
    indents.pop_back();
    result.push_back({TokenKind::Dedent, "<dedent>", line_number, 1,
                      source.size(), 0});
  }
  if (delimiter_depth != 0) throw Error("unterminated delimiter", line_number, 1);
  result.push_back({TokenKind::End, "<end>", line_number, 1, source.size(), 0});
  return result;
}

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

// Compact functional temporal syntax, for example
// always(since(active, accepted)) or within(5, done).  Predicate leaves are
// parsed by FlatParser, so Claim, state and transition logic share one typed
// expression language rather than three similar parsers.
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
    FlatParser parser(std::move(atom), types_);
    ExprPtr expression = parser.expression();
    parser.expect_end();
    return make_temporal_atom(std::move(expression));
  }

  std::vector<Token> tokens_;
  const TypeRegistry& types_;
};

class Parser {
 public:
  explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

  std::shared_ptr<Program::Impl> program();

 private:
  const Token& peek() const { return tokens_[cursor_]; }
  const Token& peek(std::size_t offset) const {
    return tokens_[std::min(cursor_ + offset, tokens_.size() - 1U)];
  }
  bool at(TokenKind kind) const { return peek().kind == kind; }
  bool at(std::string_view text) const { return peek().text == text; }

  Token take() { return tokens_[cursor_++]; }
  bool match(std::string_view text) {
    if (at(text)) {
      ++cursor_;
      return true;
    }
    return false;
  }
  void expect(std::string_view text) {
    if (!match(text)) {
      fail(peek(), "expected '" + std::string(text) + "'");
    }
  }
  void expect(TokenKind kind, std::string_view description) {
    if (!at(kind)) {
      fail(peek(), "expected " + std::string(description));
    }
    ++cursor_;
  }
  std::string identifier() {
    if (!at(TokenKind::Identifier)) {
      fail(peek(), "expected identifier");
    }
    return take().text;
  }
  void newline() { expect(TokenKind::Newline, "end of line"); }
  void indent() { expect(TokenKind::Indent, "an indented block"); }
  void dedent() { expect(TokenKind::Dedent, "end of indented block"); }

  DataType type();
  Value initial_value(DataType type);
  TypeDefinition type_definition();
  RelationDeclaration relation_declaration();
  FunctionDeclaration function_declaration();
  ActionPortDeclaration action_port_declaration();
  DoDeclaration do_declaration();
  ParsedStateDeclaration state();
  Transition transition(bool relation_plan = false);
  TraceDeclaration trace(const std::vector<Transition>& transitions);
  ClaimDeclaration claim();
  ProcedureDeclaration procedure();
  Transition anonymous_transition(std::string_view procedure,
                                  std::size_t ordinal);
  CompactStateDeclaration compact_state();
  CompactTransitionDeclaration compact_transition();
  CompactProcedureDeclaration compact_procedure();
  CompactTraceDeclaration compact_trace();
  void lower_compact(Program::Impl& program,
                     const std::vector<CompactStateDeclaration>& states,
                     const std::vector<CompactTransitionDeclaration>& transitions,
                     const std::vector<CompactProcedureDeclaration>& procedures,
                     const std::vector<CompactTraceDeclaration>& traces);
  ExprPtr line_expression();
  TemporalExprPtr line_temporal_expression();
  TemporalExprPtr block_temporal_expression();
  ExprPtr block_expression();
  std::shared_ptr<ActionExpr> block_action();
  std::vector<Token> take_block_tokens();

  struct DeclarationExtensions {
    CaptureBindings captures;
    ExprPtr optimized_score;
  };
  DeclarationExtensions declaration_extensions(bool allow_optimizer);

  std::vector<Token> tokens_;
  std::size_t cursor_{0};
  TypeRegistry types_;
  std::map<std::string, StateRelationTemplate, std::less<>>
      state_relation_templates_;
};

}  // namespace

DataType Parser::type() {
  DataType result;
  if (match("typetrait")) {
    expect("<");
    const Token trait = take();
    if (trait.kind != TokenKind::Identifier) {
      fail(trait, "typetrait requires a finite specific type");
    }
    expect(">");
    if (trait.text == "bool") {
      result = bool_type();
    } else if (integer_trait_bounds(trait.text)) {
      result = int_type();
    } else {
      const auto definition = types_.find(trait.text);
      if (definition == types_.end() ||
          definition->second.kind != TypeDefinition::Kind::Variant ||
          std::any_of(definition->second.constructors.begin(),
                      definition->second.constructors.end(),
                      [](const VariantConstructor& constructor) {
                        return constructor.payload.has_value();
                      })) {
        fail(trait, "typetrait requires bool, a fixed-width integer, or a payload-free enum");
      }
      result = DataType(DataType::Kind::Named, trait.text);
    }
    result.specific_trait = trait.text;
  } else if (match("bool")) {
    result = bool_type();
  } else if (match("int")) {
    result = int_type();
  } else if (at(TokenKind::Identifier) && integer_trait_bounds(peek().text)) {
    const std::string trait = take().text;
    result = int_type();
    result.specific_trait = trait;
  } else if (match("rational")) {
    result = rational_type();
  } else if (match("string")) {
    result = string_type();
  } else if (match("[")) {
    DataType item = type();
    expect("]");
    result = DataType(DataType::Kind::Option, std::move(item));
  } else if (match("<")) {
    std::vector<DataType> elements;
    do elements.push_back(type()); while (match(","));
    expect(">");
    if (elements.empty() || elements.size() > relation_arity_limit) {
      fail(peek(), "tuple type exceeds arity limit");
    }
    result = DataType(DataType::Kind::Tuple, std::move(elements));
  } else if (match("~")) {
    std::vector<DataType> elements;
    if (match("(")) {
      do {
        elements.push_back(type());
        if (elements.size() > relation_arity_limit) {
          fail(peek(), "relation type exceeds arity limit");
        }
      } while (match(","));
      expect(")");
    } else {
      elements.push_back(type());
    }
    const bool direct = elements.size() == 1U;
    result = DataType(DataType::Kind::Relation, std::move(elements));
    result.direct_relation_row = direct;
  } else if (match("list")) {
    expect("<");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::List, std::move(item));
  } else if (match("set")) {
    expect("<");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::Set, std::move(item));
  } else if (match("map")) {
    expect("<");
    DataType key = type();
    expect(",");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::Map, std::move(key), std::move(item));
  } else if (match("bag")) {
    expect("<");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::Bag, std::move(item));
  } else if (match("option")) {
    expect("<");
    DataType item = type();
    expect(">");
    result = DataType(DataType::Kind::Option, std::move(item));
  } else if (match("result")) {
    expect("<");
    DataType item = type();
    expect(",");
    DataType error = type();
    expect(">");
    result = DataType(DataType::Kind::Result, std::move(item), std::move(error));
  } else if (match("tuple")) {
    expect("<");
    std::vector<DataType> elements;
    do {
      elements.push_back(type());
      if (elements.size() > relation_arity_limit) {
        fail(peek(), "tuple/relation type exceeds arity limit");
      }
    } while (match(","));
    expect(">");
    result = DataType(DataType::Kind::Tuple, std::move(elements));
  } else if (match("relation")) {
    std::vector<DataType> elements;
    bool direct = true;
    if (match("<")) {
      direct = false;  // v0 tuple-row compatibility form
      do elements.push_back(type()); while (match(","));
      expect(">");
    } else if (match("(")) {
      do elements.push_back(type()); while (match(","));
      expect(")");
    } else {
      elements.push_back(type());
    }
    if (elements.empty() || elements.size() > relation_arity_limit) {
      fail(peek(), "relation type exceeds arity limit");
    }
    result = DataType(DataType::Kind::Relation, std::move(elements));
    result.direct_relation_row = direct && result.elements.size() == 1U;
  } else if (at(TokenKind::Identifier)) {
    const Token name = take();
    if (!types_.contains(name.text)) fail(name, "unknown nominal type '" + name.text + "'");
    result = DataType(DataType::Kind::Named, name.text);
    if (match("<")) {
      do result.elements.push_back(type()); while (match(","));
      expect(">");
      if (types_.at(result.name).kind != TypeDefinition::Kind::Name) {
        fail(name, "type arguments currently require a name/typed-class declaration");
      }
    }
  } else {
    fail(peek(), "expected a primitive, collection, tuple, relation, option, result, nominal type, or finite type");
  }

  if (match("{")) {
    auto domain = std::make_shared<FiniteDomainSpec>();
    domain->kind = FiniteDomainSpec::Kind::Enumeration;
    DataType item_type = result;
    item_type.finite_domain.reset();
    if (!match("}")) {
      do {
        if (domain->values.size() == finite_domain_value_limit) {
          fail(peek(), "finite enumeration exceeds value limit");
        }
        domain->values.push_back(initial_value(item_type));
      } while (match(","));
      expect("}");
    }
    if (domain->values.empty()) fail(peek(), "finite enumeration cannot be empty");
    std::sort(domain->values.begin(), domain->values.end(),
              [](const Value& left, const Value& right) {
                return canonical_compare(left, right) < 0;
              });
    const auto duplicate = std::adjacent_find(domain->values.begin(),
                                              domain->values.end());
    if (duplicate != domain->values.end()) {
      fail(peek(), "finite enumeration repeats a value");
    }
    for (const Value& value : domain->values) {
      if (!finite_trait_accepts(value, item_type, types_)) {
        fail(peek(), "finite enumeration value violates its specific type trait");
      }
    }
    result.finite_domain = std::move(domain);
  } else if (match("[")) {
    if (result.kind != DataType::Kind::Int) {
      fail(peek(), "finite range requires an integer type");
    }
    const auto signed_integer = [&]() {
      const bool negative = match("-");
      if (!at(TokenKind::Integer)) fail(peek(), "finite range requires an integer bound");
      ExactInt value = ExactInt::parse(take().text);
      return negative ? -value : value;
    };
    auto domain = std::make_shared<FiniteDomainSpec>();
    domain->kind = FiniteDomainSpec::Kind::IntegerRange;
    domain->begin = signed_integer();
    expect(":");
    ExactInt middle = signed_integer();
    if (match(":")) {
      domain->stride = std::move(middle);
      domain->end = signed_integer();
    } else {
      domain->stride = ExactInt(1);
      domain->end = std::move(middle);
    }
    expect("]");
    if (domain->stride.is_zero()) fail(peek(), "finite range stride cannot be zero");
    if ((!domain->stride.is_negative() &&
         compare(domain->begin, domain->end) > 0) ||
        (domain->stride.is_negative() &&
         compare(domain->begin, domain->end) < 0)) {
      fail(peek(), "finite range stride points away from its end");
    }
    DataType trait_only = result;
    trait_only.finite_domain.reset();
    if (!finite_trait_accepts(Value(domain->begin), trait_only, types_) ||
        !finite_trait_accepts(Value(domain->end), trait_only, types_)) {
      fail(peek(), "finite range bound violates its specific type trait");
    }
    result.finite_domain = std::move(domain);
  }
  return result;
}

TypeDefinition Parser::type_definition() {
  TypeDefinition result;
  if (match("name")) {
    result.kind = TypeDefinition::Kind::Name;
    result.name = identifier();
    newline();
    return result;
  }
  if (match("newtype")) {
    result.kind = TypeDefinition::Kind::Newtype;
    result.name = identifier();
    expect("=");
    result.underlying = type();
    newline();
    return result;
  }
  const bool record = match("record");
  const bool variant = !record && match("variant");
  const bool enumeration = !record && !variant && match("enum");
  if (!record && !variant && !enumeration) fail(peek(), "expected type declaration");
  result.kind = record ? TypeDefinition::Kind::Record : TypeDefinition::Kind::Variant;
  result.name = identifier();
  expect(":");
  newline();
  indent();
  std::unordered_set<std::string> members;
  while (!at(TokenKind::Dedent)) {
    if (record) {
      TypeField field;
      field.name = identifier();
      if (!members.insert(field.name).second) fail(peek(), "duplicate record field");
      expect(":");
      field.type = type();
      newline();
      result.fields.push_back(std::move(field));
    } else {
      VariantConstructor constructor;
      constructor.name = identifier();
      if (!members.insert(constructor.name).second) fail(peek(), "duplicate constructor");
      if (match("(")) {
        if (enumeration) fail(peek(), "enum constructors cannot carry payloads");
        constructor.payload = type();
        expect(")");
      }
      newline();
      result.constructors.push_back(std::move(constructor));
    }
  }
  dedent();
  if ((record && result.fields.empty()) || (!record && result.constructors.empty())) {
    fail(peek(), "type declaration must not be empty");
  }
  return result;
}

RelationDeclaration Parser::relation_declaration() {
  const Token start = peek();
  expect("relation");
  RelationDeclaration result;
  result.line = start.line;
  result.column = start.column;
  const bool tuple_first_compact = match("<");
  bool name_first_compact = false;

  if (!tuple_first_compact) {
    result.name = identifier();
    if (match("@")) result.context = identifier();
    name_first_compact = match("<");
    if (name_first_compact) {
      // `relation Name<a: A, b: B>:` is the name-first compact spelling.
      // The tuple-first `<...> ~ Name` form is an equal, permanent projection
      // of the same typed RelationDeclaration rather than a deprecated alias.
    } else if (match("(")) {
      // Long rule form continues below.
    } else {
      if (match("@")) {
        if (!result.context.empty()) fail(peek(), "relation repeats context");
        result.context = identifier();
      }
      if (!match(":")) fail(peek(), "expected '(', '<', or ':'");
      result.type = type();
      if (result.type.kind != DataType::Kind::Relation) {
        fail(start, "derived relation declaration requires a relation result type");
      }
      expect("=");
      std::vector<Token> expression_tokens;
      while (!at(TokenKind::Newline)) {
        if (at(TokenKind::End)) fail(peek(), "derived relation must end on one line");
        expression_tokens.push_back(take());
      }
      newline();
      if (expression_tokens.empty()) {
        fail(start, "derived relation declaration needs an algebra expression");
      }
      FlatParser expression_parser(std::move(expression_tokens), types_);
      result.derived_expression = expression_parser.expression();
      expression_parser.expect_end();
      result.enumerable = true;
      return result;
    }
  }
  const bool compact = tuple_first_compact || name_first_compact;
  std::set<std::string, std::less<>> parameter_names;
  if ((compact && !at(">")) || (!compact && !at(")"))) {
    do {
      Parameter parameter;
      const Token parameter_start = peek();
      parameter.name = identifier();
      parameter.line = parameter_start.line;
      parameter.column = parameter_start.column;
      if (!parameter_names.insert(parameter.name).second) {
        fail(parameter_start, "duplicate relation parameter");
      }
      expect(":");
      parameter.type = type();
      result.parameters.push_back(std::move(parameter));
    } while (match(","));
  }
  expect(compact ? ">" : ")");
  if (result.parameters.empty()) {
    fail(start, "relation declaration needs at least one typed parameter");
  }
  if (result.parameters.size() > relation_arity_limit) {
    fail(start, "relation declaration exceeds arity limit");
  }
  if (tuple_first_compact) {
    expect("~");
    result.name = identifier();
  }
  if (match("@")) {
    if (!result.context.empty()) fail(peek(), "relation repeats context");
    result.context = identifier();
  }
  expect(":");

  std::vector<Token> body;
  if (compact) {
    while (!at(";")) {
      if (at(TokenKind::End) || at(TokenKind::Newline)) {
        fail(peek(), "compact relation must end with ';' on one line");
      }
      body.push_back(take());
    }
    expect(";");
    newline();
  } else {
    body = take_block_tokens();
  }
  if (body.empty()) fail(start, "relation declaration needs a rule body");
  FlatParser body_parser(std::move(body), types_);
  result.clauses = body_parser.comprehension_clauses();
  body_parser.expect_end();

  std::vector<DataType> columns;
  columns.reserve(result.parameters.size());
  for (const Parameter& parameter : result.parameters) {
    columns.push_back(parameter.type);
  }
  result.type = DataType(DataType::Kind::Relation, std::move(columns));
  result.type.direct_relation_row = result.parameters.size() == 1U;

  std::set<std::string, std::less<>> generated;
  for (const ComprehensionClause& clause : result.clauses) {
    if (clause.kind == ComprehensionClause::Kind::Generator) {
      if (!parameter_names.contains(clause.binding)) {
        fail(start, "relation generator binds unknown parameter '" +
                        clause.binding + "'");
      }
      generated.insert(clause.binding);
    }
  }
  result.enumerable = std::all_of(
      result.parameters.begin(), result.parameters.end(),
      [&](const Parameter& parameter) {
        return generated.contains(parameter.name) ||
               generate_static_constraint_domain(parameter.type, types_).has_value();
      });
  return result;
}

ActionPortDeclaration Parser::action_port_declaration() {
  const Token start = peek();
  expect("port");
  ActionPortDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  while (match(".")) result.name += "." + identifier();
  expect("(");
  if (!match(")")) {
    do {
      result.parameters.push_back(type());
    } while (match(","));
    expect(")");
  }
  newline();
  return result;
}

DoDeclaration Parser::do_declaration() {
  const Token start = peek();
  expect("do");
  DoDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  expect("(");
  if (!match(")")) {
    do {
      Parameter parameter;
      const Token parameter_start = peek();
      parameter.line = parameter_start.line;
      parameter.column = parameter_start.column;
      parameter.name = identifier();
      expect(":");
      parameter.type = type();
      result.parameters.push_back(std::move(parameter));
    } while (match(","));
    expect(")");
  }
  if (match("@")) {
    result.context = identifier();
    while (match(".")) result.context += "." + identifier();
  }

  const auto contract_expression = [&](const Token& key) {
    expect("(");
    std::vector<Token> tokens;
    std::size_t depth = 1U;
    while (depth != 0U) {
      if (at(TokenKind::End) || at(TokenKind::Newline)) {
        fail(key, "unterminated do contract expression");
      }
      Token token = take();
      if (token.text == "(") ++depth;
      else if (token.text == ")") --depth;
      if (depth != 0U) tokens.push_back(std::move(token));
    }
    if (tokens.empty()) fail(key, "do contract expression cannot be empty");
    FlatParser parser(std::move(tokens), types_);
    ExprPtr expression = parser.expression();
    parser.expect_end();
    return expression;
  };

  std::set<std::string, std::less<>> seen;
  if (match("[")) {
    bool first = true;
    while (!at("]")) {
      if (!first) expect(",");
      first = false;
      const Token key_token = peek();
      const std::string key = identifier();
      if (!seen.insert(key).second) {
        fail(key_token, "do contract repeats '" + key + "'");
      }
      expect("=");
      if (key == "context") {
        const std::string value = identifier();
        if (value == "fixed") result.contract.context = EffectContextPolicy::Fixed;
        else if (value == "inherited") {
          result.contract.context = EffectContextPolicy::Inherited;
        } else fail(key_token, "context must be fixed or inherited");
      } else if (key == "idempotent_by") {
        result.contract.idempotency_key = contract_expression(key_token);
      } else if (key == "result") {
        const std::string value = identifier();
        if (value == "opaque") {
          result.contract.result = EffectResultPolicy::Opaque;
        } else if (value == "nondeterministic") {
          result.contract.result = EffectResultPolicy::Nondeterministic;
        } else if (value == "consistent_by") {
          result.contract.result = EffectResultPolicy::Consistent;
          result.contract.consistency_key = contract_expression(key_token);
        } else {
          fail(key_token,
               "result must be opaque, nondeterministic, or consistent_by(...)");
        }
      } else if (key == "delivery") {
        const std::string value = identifier();
        if (value == "at_most_once") {
          result.contract.delivery = EffectDeliveryPolicy::AtMostOnce;
        } else if (value == "at_least_once") {
          result.contract.delivery = EffectDeliveryPolicy::AtLeastOnce;
        } else fail(key_token, "delivery must be at_most_once or at_least_once");
      } else if (key == "ordering") {
        const std::string value = identifier();
        if (value == "unordered") {
          result.contract.ordering = EffectOrderingPolicy::Unordered;
        } else if (value == "ordered_by") {
          result.contract.ordering = EffectOrderingPolicy::Ordered;
          result.contract.ordering_key = contract_expression(key_token);
        } else fail(key_token, "ordering must be unordered or ordered_by(...)");
      } else if (key == "retry") {
        const std::string value = identifier();
        if (value == "forbidden") result.contract.retry = EffectRetryPolicy::Forbidden;
        else if (value == "safe") result.contract.retry = EffectRetryPolicy::Safe;
        else if (value == "reconcile") {
          result.contract.retry = EffectRetryPolicy::Reconcile;
        } else fail(key_token, "retry must be forbidden, safe, or reconcile");
      } else if (key == "replay") {
        const std::string value = identifier();
        if (value == "suppress") result.contract.replay = EffectReplayPolicy::Suppress;
        else if (value == "reinject") {
          result.contract.replay = EffectReplayPolicy::Reinject;
        } else fail(key_token, "replay must be suppress or reinject");
      } else {
        fail(key_token, "unknown do contract property '" + key + "'");
      }
    }
    expect("]");
    if (first) fail(start, "do contract cannot be empty");
  }
  expect(":");
  result.body = block_action();
  return result;
}

FunctionDeclaration Parser::function_declaration() {
  const Token start = peek();
  expect("function");
  FunctionDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();
  expect("(");
  if (!match(")")) {
    do {
      Parameter parameter;
      const Token parameter_start = peek();
      parameter.name = identifier();
      parameter.line = parameter_start.line;
      parameter.column = parameter_start.column;
      expect(":");
      parameter.type = type();
      result.parameters.push_back(std::move(parameter));
    } while (match(","));
    expect(")");
  }
  expect("->");
  result.result = type();
  expect(":");
  result.body = block_expression();
  return result;
}

Value Parser::initial_value(DataType expected_type) {
  if (expected_type.kind == DataType::Kind::Bool) {
    if (match("true")) return Value(true);
    if (match("false")) return Value(false);
    fail(peek(), "expected boolean literal");
  }
  if (expected_type.kind == DataType::Kind::Int) {
    bool negative = match("-");
    if (!at(TokenKind::Integer)) fail(peek(), "expected integer literal");
    const Token token = take();
    try {
      ExactInt value = ExactInt::parse(token.text);
      return Value(negative ? -value : value);
    } catch (const Error& error) {
      fail(token, error.what());
    }
  }
  if (expected_type.kind == DataType::Kind::Rational) {
    Value numerator = initial_value(int_type());
    expect("/");
    Value denominator = initial_value(int_type());
    return Value(Rational(numerator.as_exact_int(), denominator.as_exact_int()));
  }
  if (expected_type.kind == DataType::Kind::String) {
    if (!at(TokenKind::String)) fail(peek(), "expected string literal");
    return Value(take().text);
  }
  if (expected_type.kind == DataType::Kind::List) {
    match("list");
    expect("[");
    ValueList value;
    if (!match("]")) {
      do {
        value.values.push_back(initial_value(*expected_type.first));
      } while (match(","));
      expect("]");
    }
    return Value(std::move(value));
  }
  if (expected_type.kind == DataType::Kind::Set) {
    expect("{");
    if (expected_type.first->kind == DataType::Kind::String) {
      StringSet value;
      if (!match("}")) {
        do {
          Value item = initial_value(*expected_type.first);
          if (!value.values.insert(item.as_string()).second) {
            fail(tokens_[cursor_ - 1], "duplicate set element");
          }
        } while (match(","));
        expect("}");
      }
      return Value(std::move(value));
    }
    ValueSet value;
    if (!match("}")) {
      do {
        value.values.push_back(initial_value(*expected_type.first));
      } while (match(","));
      expect("}");
    }
    return Value(std::move(value));
  }
  if (expected_type.kind == DataType::Kind::Map) {
    expect("{");
    ValueMap value;
    if (!match("}")) {
      do {
        Value key = initial_value(*expected_type.first);
        expect(":");
        Value item = initial_value(*expected_type.second);
        value.entries.emplace_back(std::move(key), std::move(item));
      } while (match(","));
      expect("}");
    }
    return Value(std::move(value));
  }
  if (expected_type.kind == DataType::Kind::Tuple) {
    const bool canonical = match("<");
    if (!canonical) expect("(");
    ValueTuple tuple;
    for (std::size_t index = 0; index < expected_type.elements.size(); ++index) {
      if (index != 0) expect(",");
      tuple.fields.push_back(initial_value(expected_type.elements[index]));
    }
    expect(canonical ? ">" : ")");
    return Value(std::move(tuple));
  }
  if (expected_type.kind == DataType::Kind::Relation) {
    if (!at("{")) {
      if (!match("~")) expect("relation");
    }
    expect("{");
    ValueRelation relation{expected_type.elements.size(), {}};
    const DataType row_type(DataType::Kind::Tuple, expected_type.elements);
    if (!match("}")) {
      do {
        if (relation.rows.size() == relation_row_limit) {
          fail(peek(), "relation literal exceeds row budget");
        }
        if (expected_type.direct_relation_row) {
          ValueTuple row;
          row.fields.push_back(initial_value(expected_type.elements.front()));
          relation.rows.push_back(std::move(row));
        } else {
          relation.rows.push_back(initial_value(row_type).as_tuple());
        }
      } while (match(","));
      expect("}");
    }
    return Value(std::move(relation));
  }
  if (expected_type.kind == DataType::Kind::Named) {
    const TypeDefinition& definition = types_.at(expected_type.name);
    expect(definition.name);
    if (!expected_type.elements.empty()) {
      expect("<");
      for (std::size_t index = 0; index < expected_type.elements.size(); ++index) {
        if (index != 0U) expect(",");
        const DataType argument = type();
        if (argument != expected_type.elements[index]) {
          fail(peek(), "typed-class constructor type argument mismatch");
        }
      }
      expect(">");
    }
    if (definition.kind == TypeDefinition::Kind::Name) {
      expect("(");
      const std::string atom = identifier();
      expect(")");
      DataType runtime_type = expected_type;
      runtime_type.finite_domain.reset();
      runtime_type.specific_trait.clear();
      return Value(ValueName{type_identity(runtime_type), atom});
    }
    if (definition.kind == TypeDefinition::Kind::Newtype) {
      expect("(");
      Value item = initial_value(*definition.underlying);
      expect(")");
      return Value(ValueNewtype{definition.name, {std::move(item)}});
    }
    if (definition.kind == TypeDefinition::Kind::Record) {
      expect("{");
      ValueRecord record{definition.name, {}};
      std::map<std::string, const TypeField*, std::less<>> fields;
      for (const TypeField& field : definition.fields) fields.emplace(field.name, &field);
      std::unordered_set<std::string> seen;
      if (!match("}")) {
        do {
          const Token name = peek();
          const std::string field_name = identifier();
          const auto found = fields.find(field_name);
          if (found == fields.end()) fail(name, "unknown record field '" + field_name + "'");
          if (!seen.insert(field_name).second) fail(name, "duplicate record field");
          expect(":");
          record.fields.emplace_back(field_name, initial_value(found->second->type));
        } while (match(","));
        expect("}");
      }
      if (seen.size() != definition.fields.size()) fail(peek(), "record literal is missing fields");
      return Value(std::move(record));
    }
    expect(".");
    const Token constructor_token = peek();
    const std::string constructor_name = identifier();
    const auto found = std::find_if(
        definition.constructors.begin(), definition.constructors.end(),
        [&](const VariantConstructor& item) { return item.name == constructor_name; });
    if (found == definition.constructors.end()) {
      fail(constructor_token, "unknown constructor '" + constructor_name + "'");
    }
    ValueVariant variant{definition.name, constructor_name, {}};
    if (found->payload) {
      expect("(");
      variant.payload.push_back(initial_value(*found->payload));
      expect(")");
    }
    return Value(std::move(variant));
  }
  if (expected_type.kind == DataType::Kind::Option) {
    if (match("[")) {
      if (match("]")) {
        return Value(ValueVariant{type_identity(expected_type), "none", {}});
      }
      Value item = initial_value(*expected_type.first);
      expect("]");
      return Value(ValueVariant{type_identity(expected_type), "some", {std::move(item)}});
    }
    if (match("none")) {
      return Value(ValueVariant{type_identity(expected_type), "none", {}});
    }
    expect("some");
    expect("(");
    Value item = initial_value(*expected_type.first);
    expect(")");
    return Value(ValueVariant{type_identity(expected_type), "some", {std::move(item)}});
  }
  if (expected_type.kind == DataType::Kind::Result) {
    const bool success = match("ok");
    if (!success) expect("err");
    expect("(");
    Value item = initial_value(success ? *expected_type.first : *expected_type.second);
    expect(")");
    return Value(ValueVariant{type_identity(expected_type), success ? "ok" : "err",
                              {std::move(item)}});
  }
  expect("bag");
  expect("{");
  ValueBag value;
  if (!match("}")) {
    do {
      Value item = initial_value(*expected_type.first);
      expect(":");
      if (!at(TokenKind::Integer)) fail(peek(), "bag multiplicity must be a positive integer");
      const Token token = take();
      std::uint64_t count = 0;
      const auto parsed = std::from_chars(token.text.data(), token.text.data() + token.text.size(),
                                          count);
      if (parsed.ec != std::errc{} || count == 0) fail(token, "invalid bag multiplicity");
      value.entries.emplace_back(std::move(item), count);
    } while (match(","));
    expect("}");
  }
  return Value(std::move(value));
}

std::vector<Token> Parser::take_block_tokens() {
  newline();
  indent();
  std::vector<Token> result;
  int nested = 0;
  while (!(at(TokenKind::Dedent) && nested == 0)) {
    if (at(TokenKind::End)) fail(peek(), "unterminated block");
    Token token = take();
    if (token.kind == TokenKind::Indent) {
      ++nested;
    } else if (token.kind == TokenKind::Dedent) {
      --nested;
    } else if (token.kind != TokenKind::Newline) {
      result.push_back(std::move(token));
    }
  }
  dedent();
  return result;
}

ExprPtr Parser::line_expression() {
  std::vector<Token> flat;
  while (!at(TokenKind::Newline)) {
    if (at(TokenKind::End)) fail(peek(), "expected end of line");
    flat.push_back(take());
  }
  newline();
  FlatParser parser(std::move(flat), types_);
  auto result = parser.expression();
  parser.expect_end();
  return result;
}

TemporalExprPtr Parser::line_temporal_expression() {
  std::vector<Token> flat;
  while (!at(TokenKind::Newline)) {
    if (at(TokenKind::End)) fail(peek(), "expected end of temporal expression");
    flat.push_back(take());
  }
  newline();
  TemporalParser parser(std::move(flat), types_);
  return parser.expression();
}

TemporalExprPtr Parser::block_temporal_expression() {
  TemporalParser parser(take_block_tokens(), types_);
  return parser.expression();
}

ExprPtr Parser::block_expression() {
  FlatParser parser(take_block_tokens(), types_);
  auto result = parser.expression();
  parser.expect_end();
  return result;
}

std::shared_ptr<ActionExpr> Parser::block_action() {
  FlatParser parser(take_block_tokens(), types_);
  return parser.action();
}

Parser::DeclarationExtensions Parser::declaration_extensions(
    bool allow_optimizer) {
  DeclarationExtensions result;
  expect("[");
  bool first = true;
  while (!at("]")) {
    if (!first) expect(",");
    first = false;
    const Token key_token = peek();
    const std::string key = identifier();
    expect("=");
    if (key == "capture") {
      do {
        CaptureBinding binding;
        binding.trace = identifier();
        if (match("/")) binding.session = identifier();
        if (!result.captures.insert(binding).second) {
          fail(key_token, "capture extension repeats Trace/Session target");
        }
      } while (match("|"));
      continue;
    }
    if (key == "optimized_score") {
      if (!allow_optimizer) {
        fail(key_token, "optimized_score is valid only on a transition");
      }
      if (result.optimized_score) {
        fail(key_token, "extension repeats optimized_score");
      }
      std::vector<Token> expression_tokens;
      std::size_t depth = 0U;
      while (!(depth == 0U && (at(",") || at("]")))) {
        if (at(TokenKind::End) || at(TokenKind::Newline)) {
          fail(key_token, "unterminated optimized_score extension");
        }
        Token token = take();
        if (token.text == "(" || token.text == "[" || token.text == "{") {
          ++depth;
        } else if (token.text == ")" || token.text == "]" || token.text == "}") {
          if (depth == 0U) fail(token, "unbalanced optimized_score extension");
          --depth;
        }
        expression_tokens.push_back(std::move(token));
      }
      if (expression_tokens.empty()) {
        fail(key_token, "optimized_score needs an expression");
      }
      FlatParser parser(std::move(expression_tokens), types_);
      result.optimized_score = parser.expression();
      parser.expect_end();
      continue;
    }
    fail(key_token, "unknown declaration extension '" + key + "'");
  }
  expect("]");
  if (first) fail(peek(), "declaration extension cannot be empty");
  return result;
}

ParsedStateDeclaration Parser::state() {
  const Token start = peek();
  expect("state");
  ParsedStateDeclaration result;
  StateSchema& schema = result.schema;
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
    field.type = type();
    expect("=");
    field.initial = initial_value(field.type);
    if (!static_type_constraint_accepts(field.initial, field.type, types_)) {
      fail(field_start, "initial value is outside the declared finite domain");
    }
    if (match("merge")) {
      if (match("equal")) field.merge = Field::Merge::Equal;
      else if (match("union")) field.merge = Field::Merge::Union;
      else fail(peek(), "expected equal or union merge relation");
      if (field.merge == Field::Merge::Union && field.type.kind != DataType::Kind::Set) {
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
    FlatParser parser(std::move(expression_tokens), types_);
    ExprPtr result = parser.expression();
    parser.expect_end();
    return result;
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

  constexpr std::size_t schema_depth_limit = 64U;
  constexpr std::size_t schema_node_limit = 4096U;
  std::size_t node_count = 1U;
  std::set<std::string, std::less<>> canonical_paths;
  canonical_paths.insert(schema.name);
  std::function<void(StateSchemaNode&, std::string_view, std::size_t)> validate =
      [&](StateSchemaNode& node, std::string_view parent, std::size_t depth) {
        if (depth > schema_depth_limit) {
          throw Error("recursive state schema exceeds depth limit", node.line, node.column);
        }
        if (++node_count > schema_node_limit) {
          throw Error("recursive state schema exceeds node limit", node.line, node.column);
        }
        node.canonical_path = std::string(parent) + "." + node.name;
        if (!canonical_paths.insert(node.canonical_path).second) {
          throw Error("recursive state path is duplicated: '" + node.canonical_path + "'",
                      node.line, node.column);
        }
        std::set<std::string, std::less<>> sibling_names;
        for (StateSchemaNode& child : node.children) {
          if (!sibling_names.insert(child.name).second) {
            throw Error("recursive state repeats child '" + child.name + "'",
                        child.line, child.column);
          }
          validate(child, node.canonical_path, depth + 1U);
        }
        if (node.kind == StateSchemaNode::Kind::Choice) {
          if (node.children.size() < 2U ||
              std::any_of(node.children.begin(), node.children.end(),
                          [](const StateSchemaNode& child) {
                            return child.kind != StateSchemaNode::Kind::Control;
                          })) {
            throw Error("recursive choice must contain control alternatives",
                        node.line, node.column);
          }
        }
        if (node.kind == StateSchemaNode::Kind::Value && !node.children.empty()) {
          throw Error("typed state value cannot contain child states", node.line, node.column);
        }
      };
  std::set<std::string, std::less<>> root_names;
  for (StateSchemaNode& child : schema.root.children) {
    if (!root_names.insert(child.name).second) {
      throw Error("state schema repeats root child '" + child.name + "'",
                  child.line, child.column);
    }
    validate(child, schema.name, 1U);
  }

  State root;
  root.name = schema.name;
  root.context = schema.context;
  root.initial = schema.initial;
  root.invariants = schema.invariants;
  root.captures = schema.captures;
  root.line = schema.line;
  root.column = schema.column;
  const auto append_owned_members = [&](const StateSchemaNode& owner,
                                        State& lowered) {
    std::function<void(const StateSchemaNode&, std::string)> visit =
        [&](const StateSchemaNode& node, std::string prefix) {
          if (node.kind == StateSchemaNode::Kind::Choice) return;
          if (node.kind == StateSchemaNode::Kind::Value) {
            Field field = *node.value;
            if (!prefix.empty()) field.name = prefix + "." + field.name;
            lowered.fields.push_back(std::move(field));
            return;
          }
          lowered.invariants.insert(lowered.invariants.end(),
                                    node.invariants.begin(),
                                    node.invariants.end());
          for (const StateSchemaNode& child : node.children) {
            std::string child_prefix = prefix;
            if (child.kind == StateSchemaNode::Kind::Control) {
              child_prefix += (child_prefix.empty() ? "" : ".") + child.name;
            }
            visit(child, std::move(child_prefix));
          }
        };
    for (const StateSchemaNode& child : owner.children) {
      if (child.kind == StateSchemaNode::Kind::Choice) continue;
      visit(child, {});
    }
  };
  append_owned_members(schema.root, root);
  result.lowered_states.push_back(std::move(root));

  std::function<void(const StateSchemaNode&, std::vector<std::string>)> lower =
      [&](const StateSchemaNode& node, std::vector<std::string> ancestors) {
    if (node.kind == StateSchemaNode::Kind::Choice) {
      const std::string context = schema.context + "::" + node.canonical_path;
      for (std::size_t index = 0; index < node.children.size(); ++index) {
        const StateSchemaNode& alternative = node.children[index];
        State state;
        state.name = alternative.canonical_path;
        state.context = context;
        state.initial = index == 0U;
        state.ancestors = ancestors;
        state.line = alternative.line;
        state.column = alternative.column;
        state.invariants = alternative.invariants;
        state.captures = schema.captures;
        if (alternative.product_branch) {
          std::function<void(const StateSchemaNode&)> collect_aliases =
              [&](const StateSchemaNode& structural) {
                if (structural.kind == StateSchemaNode::Kind::Choice) return;
                if (structural.kind == StateSchemaNode::Kind::Control) {
                  const std::string relative = structural.canonical_path.substr(
                      alternative.canonical_path.size());
                  state.aliases.push_back(node.canonical_path + relative);
                }
                for (const StateSchemaNode& child : structural.children) {
                  collect_aliases(child);
                }
              };
          for (const StateSchemaNode& child : alternative.children) {
            collect_aliases(child);
          }
        }
        append_owned_members(alternative, state);
        result.lowered_states.push_back(std::move(state));
        auto child_ancestors = ancestors;
        child_ancestors.push_back(alternative.canonical_path);
        for (const StateSchemaNode& child : alternative.children) {
          lower(child, child_ancestors);
        }
      }
      return;
    }
    for (const StateSchemaNode& child : node.children) lower(child, ancestors);
  };
  for (const StateSchemaNode& child : schema.root.children) lower(child, {});
  return result;
}

Transition Parser::transition(bool relation_plan) {
  const Token start = peek();
  expect(relation_plan ? "relation" : "transition");
  Transition result;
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
        parameter.type = type();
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
      FlatParser parser(std::move(expression_tokens), types_);
      assignment.value = parser.expression();
      parser.expect_end();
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
    expect("(");
    std::vector<Token> tokens;
    std::size_t depth = 1U;
    while (depth != 0U) {
      if (at(TokenKind::End) || at(TokenKind::Newline)) {
        fail(key, "unterminated transition branch extension");
      }
      Token token = take();
      if (token.text == "(") ++depth;
      else if (token.text == ")") --depth;
      if (depth != 0U) tokens.push_back(std::move(token));
    }
    if (tokens.empty()) fail(key, "transition branch extension cannot be empty");
    return tokens;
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
        FlatParser parser(parenthesized_extension_tokens(key_token), types_);
        condition = parser.expression();
        parser.expect_end();
        continue;
      }
      if (key == "do") {
        if (has_action) fail(key_token, "transition branch repeats do");
        has_action = true;
        FlatParser parser(parenthesized_extension_tokens(key_token), types_);
        action = parser.action();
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
    FlatParser parser(std::move(tokens), types_);
    action = parser.action();
  };
  const auto route_body = [&](std::vector<TransitionTarget>& targets,
                              ExprPtr& condition,
                              std::shared_ptr<ActionExpr>& action,
                              TemporalExprPtr& obligation,
                              bool& has_where,
                              bool& has_action) {
    while (!at(TokenKind::Dedent)) {
      if (match("where")) {
        if (has_where) fail(peek(), "transition branch repeats where");
        has_where = true;
        expect(":");
        condition = block_expression();
        continue;
      }
      if (match("set")) {
        const auto attach = [&](std::string_view context,
                                const Assignment& update) {
          const auto found = std::find_if(
              targets.begin(), targets.end(), [&](const TransitionTarget& target) {
                return target.binding.context == context;
              });
          if (found == targets.end()) {
            fail(peek(), "set @" + std::string(context) +
                             " has no matching path target");
          }
          found->assignments.push_back(update);
        };
        if (match("@")) {
          const std::string context = identifier();
          expect(":");
          newline();
          indent();
          const std::vector<Assignment> updates = assignments();
          dedent();
          for (const Assignment& update : updates) attach(context, update);
        } else {
          expect(":");
          newline();
          indent();
          const auto updates = scoped_assignments();
          dedent();
          for (const auto& [context, update] : updates) attach(context, update);
        }
        continue;
      }
      if (match("do")) {
        if (has_action) fail(peek(), "transition branch repeats do");
        has_action = true;
        expect(":");
        action = block_action();
        continue;
      }
      if (match("ensure")) {
        if (obligation) fail(peek(), "transition branch repeats ensure");
        expect(":");
        obligation = block_temporal_expression();
        continue;
      }
      fail(peek(), "transition relation branch requires where, set, do, or ensure");
    }
  };
  const auto append_template_route = [&](std::string label,
                                      const std::vector<StateBinding>& sources,
                                      const std::vector<TransitionTarget>& targets,
                                      const ExprPtr& condition,
                                      const std::shared_ptr<ActionExpr>& action,
                                      const TemporalExprPtr& obligation,
                                      std::string context,
                                      std::vector<RelationConstraint> constraints) {
    if (result.from.empty()) {
      result.case_name = std::move(label);
      result.from = sources;
      result.to = targets;
      result.condition = condition;
      result.action = action;
      result.obligation = obligation;
      result.route_context = std::move(context);
      result.relation_constraints = std::move(constraints);
      return;
    }
    result.alternatives.push_back(TransitionAlternative{
        std::move(label), sources, targets, condition, action, obligation,
        {}, {}, std::move(context), std::move(constraints)});
  };
  const auto is_named_relation_reference = [&]() {
    std::size_t offset = 0U;
    if (peek(offset).text == "|") ++offset;
    if (peek(offset).text == "(") ++offset;
    return peek(offset).kind == TokenKind::Identifier &&
           state_relation_templates_.contains(peek(offset).text);
  };
  while (!at(TokenKind::Dedent)) {
    if (relation_plan && (at("{") || at("|") ||
                          at(TokenKind::Identifier))) {
      if (match("|") && result.from.empty()) {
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
      append_template_route(std::move(label), sources, {}, condition, nullptr,
                            nullptr, result.declaration_context, {});
      continue;
    }
    if (relation_plan && at("<")) {
      fail(peek(),
           "relation template has no after-Embedding; move '<before,after>' "
           "and every set update into a transition");
    }
    if (is_named_relation_reference()) {
      if (!result.from.empty() && !result.relation_surface) {
        fail(peek(), "transition cannot mix case/from syntax with named relations");
      }
      result.relation_surface = true;
      if (match("|") && result.from.empty()) {
        fail(peek(), "transition relation union needs a left branch");
      }
      struct ParsedMatcher {
        std::vector<StateBinding> sources;
        std::vector<RelationConstraint> constraints;
      };
      std::function<std::vector<ParsedMatcher>()> relation_union;
      std::function<std::vector<ParsedMatcher>()> relation_conjunction;
      std::function<std::vector<ParsedMatcher>()> relation_factor;
      const auto named_factor = [&]() {
        const std::string relation_name = identifier();
        const StateRelationTemplate& plan =
            state_relation_templates_.at(relation_name);
        std::vector<ParsedMatcher> alternatives;
        const auto append = [&](std::string label,
                                const std::vector<StateBinding>& from,
                                const ExprPtr& condition,
                                std::string context) {
          alternatives.push_back(ParsedMatcher{
              from, {RelationConstraint{std::move(label), from, condition,
                                        std::move(context), {}}}});
        };
        for (const StateRelationRoute& route : plan.routes) {
          append(route.name.empty()
                     ? relation_name
                     : relation_name + "_" + route.name,
                 route.pattern, route.condition, route.lexical_context);
        }
        return alternatives;
      };
      relation_factor = [&]() {
        std::vector<ParsedMatcher> plans;
        if (match("(")) {
          plans = relation_union();
          expect(")");
        } else {
          plans = named_factor();
        }
        return plans;
      };
      relation_conjunction = [&]() {
        std::vector<ParsedMatcher> current = relation_factor();
        while (match(",")) {
          std::vector<ParsedMatcher> right = relation_factor();
          std::vector<ParsedMatcher> product;
          for (const ParsedMatcher& left_plan : current) {
            for (const ParsedMatcher& right_plan : right) {
              ParsedMatcher composed = left_plan;
              for (const StateBinding& source : right_plan.sources) {
                const auto same_context = std::find_if(
                    composed.sources.begin(), composed.sources.end(),
                    [&](const StateBinding& existing) {
                      const std::string& left_context = existing.context;
                      const std::string& right_context = source.context;
                      return !left_context.empty() &&
                             left_context == right_context;
                    });
                if (same_context != composed.sources.end()) {
                  if (same_context->state != source.state) {
                    fail(peek(),
                         "conjoined relation templates require incompatible "
                         "states in the same context");
                  }
                  continue;
                }
                composed.sources.push_back(source);
              }
              composed.constraints.insert(composed.constraints.end(),
                                          right_plan.constraints.begin(),
                                          right_plan.constraints.end());
              product.push_back(std::move(composed));
            }
          }
          current = std::move(product);
        }
        return current;
      };
      relation_union = [&]() {
        std::vector<ParsedMatcher> alternatives = relation_conjunction();
        while (match("|")) {
          std::vector<ParsedMatcher> right = relation_conjunction();
          alternatives.insert(alternatives.end(),
                              std::make_move_iterator(right.begin()),
                              std::make_move_iterator(right.end()));
        }
        return alternatives;
      };
      std::vector<ParsedMatcher> alternatives = relation_union();
      expect("->");
      std::vector<TransitionTarget> targets = relation_target_set();
      std::string explicit_label;
      ExprPtr condition = make_literal(Value(true));
      std::shared_ptr<ActionExpr> action;
      TemporalExprPtr obligation;
      bool has_where = false;
      bool has_action = false;
      relation_branch_do(action, has_action);
      relation_branch_extensions(explicit_label, condition, action, has_where,
                                 has_action);
      if (match(":")) {
        newline();
        indent();
        route_body(targets, condition, action, obligation, has_where,
                   has_action);
        dedent();
      } else if (!at("|")) {
        newline();
      }
      for (ParsedMatcher& matcher : alternatives) {
        std::string label;
        for (const RelationConstraint& constraint : matcher.constraints) {
          if (!label.empty()) label += "_and_";
          label += constraint.name;
        }
        if (!explicit_label.empty()) label = explicit_label;
        append_template_route(label, matcher.sources, targets, condition,
                              action, obligation, result.declaration_context,
                              std::move(matcher.constraints));
      }
      continue;
    }
    if (at("<") || at("|")) {
      if (!result.from.empty() && !result.relation_surface) {
        fail(peek(), "transition cannot mix case/from syntax with relation branches");
      }
      result.relation_surface = true;
      for (;;) {
        if (match("|")) {
          if (result.from.empty()) {
            fail(peek(), "transition relation union needs a left branch");
          }
        }
        const Token branch_start = peek();
        expect("<");
        std::vector<StateBinding> sources = relation_source_set();
        expect(",");
        std::vector<TransitionTarget> targets = relation_target_set();
        expect(">");
        std::string label;
        ExprPtr condition = make_literal(Value(true), branch_start.line,
                                         branch_start.column);
        std::shared_ptr<ActionExpr> action;
        TemporalExprPtr obligation;
        bool has_where = false;
        bool has_action = false;
        relation_branch_do(action, has_action);
        relation_branch_extensions(label, condition, action, has_where,
                                   has_action);
        if (match(":")) {
          newline();
          indent();
          route_body(targets, condition, action, obligation, has_where,
                     has_action);
          dedent();
        } else if (!at("|")) {
          newline();
        }

        if (result.from.empty()) {
          result.case_name = std::move(label);
          result.from = std::move(sources);
          result.to = std::move(targets);
          result.condition = std::move(condition);
          result.action = std::move(action);
          result.obligation = std::move(obligation);
        } else {
          result.alternatives.push_back(TransitionAlternative{
              std::move(label), std::move(sources), std::move(targets),
              std::move(condition), std::move(action), std::move(obligation),
              {}, {}, {}, {}});
        }
        if (!at("|")) break;
      }
      continue;
    }
    if (match("case")) {
      if (result.relation_surface) {
        fail(peek(), "transition cannot mix relation branches with case syntax");
      }
      bool first_route = result.from.empty();
      std::string case_name;
      if (!at("(")) case_name = identifier();
      auto sources = source_patterns();
      expect("->");
      auto targets = exact_targets();
      expect(":");
      newline();
      indent();
      ExprPtr condition = make_literal(Value(true));
      std::shared_ptr<ActionExpr> action;
      TemporalExprPtr obligation;
      bool has_where = false;
      bool has_action = false;
      route_body(targets, condition, action, obligation, has_where, has_action);
      dedent();
      for (auto& source : sources) {
        if (first_route) {
          result.from = std::move(source);
          result.to = targets;
          result.case_name = case_name;
          result.condition = condition;
          result.action = action;
          result.obligation = obligation;
          first_route = false;
        } else {
          result.alternatives.push_back(TransitionAlternative{
              case_name, std::move(source), targets, condition, action,
              obligation, {}, {}, {}, {}});
        }
      }
      continue;
    }
    if (match("set")) {
      const auto attach = [&](std::vector<TransitionTarget>& targets,
                              std::string_view context,
                              const Assignment& update) {
        const auto found = std::find_if(targets.begin(), targets.end(),
                                        [&](const TransitionTarget& target) {
                                          return target.binding.context == context;
                                        });
        if (found == targets.end()) {
          fail(peek(), "set @" + std::string(context) +
                           " has no matching target context");
        }
        found->assignments.push_back(update);
      };
      const auto attach_all = [&](std::string_view context, const Assignment& update) {
        attach(result.to, context, update);
        for (TransitionAlternative& alternative : result.alternatives) {
          attach(alternative.to, context, update);
        }
      };
      if (match("@")) {
        const std::string context = identifier();
        expect(":");
        newline();
        indent();
        const std::vector<Assignment> updates = assignments();
        dedent();
        for (const Assignment& update : updates) attach_all(context, update);
      } else {
        expect(":");
        newline();
        indent();
        const auto updates = scoped_assignments();
        dedent();
        for (const auto& [context, update] : updates) attach_all(context, update);
      }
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
          result.from.push_back(binding());
          newline();
        }
        dedent();
      } else {
        result.from.push_back(binding());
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
          result.to.push_back(std::move(target));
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
        result.to.push_back(std::move(target));
      }
      continue;
    }
    if (match("where")) {
      expect(":");
      ExprPtr global_condition = block_expression();
      if (result.relation_surface) {
        result.condition = make_binary("and", std::move(result.condition),
                                       global_condition);
        for (TransitionAlternative& alternative : result.alternatives) {
          alternative.condition = make_binary(
              "and", std::move(alternative.condition), global_condition);
        }
      } else {
        result.condition = std::move(global_condition);
      }
      continue;
    }
    if (match("do")) {
      expect(":");
      std::shared_ptr<ActionExpr> global_action = block_action();
      if (result.relation_surface) {
        const bool already_attached = result.action || std::any_of(
            result.alternatives.begin(), result.alternatives.end(),
            [](const TransitionAlternative& alternative) {
              return static_cast<bool>(alternative.action);
            });
        if (already_attached) {
          fail(peek(), "global do cannot overwrite a branch-local ActionPlan lowering");
        }
        result.action = global_action;
        for (TransitionAlternative& alternative : result.alternatives) {
          alternative.action = global_action;
        }
      } else {
        result.action = std::move(global_action);
      }
      continue;
    }
    if (match("ensure")) {
      expect(":");
      TemporalExprPtr obligation = block_temporal_expression();
      if (result.obligation || std::any_of(
              result.alternatives.begin(), result.alternatives.end(),
              [](const TransitionAlternative& alternative) {
                return static_cast<bool>(alternative.obligation);
              })) {
        fail(peek(), "global ensure cannot overwrite a branch-local obligation");
      }
      result.obligation = obligation;
      for (TransitionAlternative& alternative : result.alternatives) {
        alternative.obligation = obligation;
      }
      continue;
    }
    fail(peek(), "expected case, set, from, to, where, do, or ensure");
  }
  dedent();
  if (relation_plan) {
    if (result.from.empty()) {
      fail(start, "named state relation requires at least one matcher pattern");
    }
    const bool owns_after = !result.to.empty() || std::any_of(
        result.alternatives.begin(), result.alternatives.end(),
        [](const TransitionAlternative& alternative) {
          return !alternative.to.empty();
        });
    const bool owns_effect = result.action || std::any_of(
        result.alternatives.begin(), result.alternatives.end(),
        [](const TransitionAlternative& alternative) {
          return static_cast<bool>(alternative.action);
        });
    const bool owns_obligation = result.obligation || std::any_of(
        result.alternatives.begin(), result.alternatives.end(),
        [](const TransitionAlternative& alternative) {
          return static_cast<bool>(alternative.obligation);
        });
    if (owns_after || owns_effect || owns_obligation) {
      fail(start,
           "named relation is a pure current-Embedding template; attach "
           "after/set/do/ensure to a transition or Claim");
    }
    result.route_context = result.declaration_context;
    for (TransitionAlternative& alternative : result.alternatives) {
      alternative.lexical_context = result.declaration_context;
    }
  }
  return result;
}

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
    result.has_replay = true;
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
        return found->case_name == path ||
               std::any_of(found->alternatives.begin(), found->alternatives.end(),
                           [&](const TransitionAlternative& alternative) {
                             return alternative.name == path;
                           });
      };
      const bool declares_named_paths = !found->case_name.empty() ||
          std::any_of(found->alternatives.begin(), found->alternatives.end(),
                      [](const TransitionAlternative& alternative) {
                        return !alternative.name.empty();
                      });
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
      EventBatch batch;
      std::vector<std::string> paths;
      std::vector<std::string> procedures;
      std::vector<std::string> injected_transitions;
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
        Event event;
        event.name = transition->event;
        expect("(");
        for (std::size_t index = 0; index < transition->parameters.size(); ++index) {
          if (index != 0) expect(",");
          event.fields.emplace(transition->parameters[index].name,
                               initial_value(transition->parameters[index].type));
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
        batch.events.push_back(std::move(event));
        paths.push_back(std::move(expected_path));
        procedures.push_back(procedure_name);
        injected_transitions.push_back(occurrence_name);
        if (!match("|")) break;
      }
      result.events.rounds.push_back(std::move(batch));
      result.replay_paths.push_back(std::move(paths));
      result.replay_procedures.push_back(std::move(procedures));
      result.replay_transitions.push_back(std::move(injected_transitions));
      static_cast<void>(match(","));
      newline();
    }
    dedent();
  };
  const auto parse_capture = [&]() {
    result.has_capture = true;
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
  if (!result.has_replay && !result.has_capture) {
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
    do result.from.push_back(binding()); while (match(","));
    expect(")");
  }
  expect("->");
  expect("(");
  if (!match(")")) {
    do result.to.push_back(TransitionTarget{binding(), {}}); while (match(","));
    expect(")");
  }
  expect(":");
  newline();
  indent();
  while (!at(TokenKind::Dedent)) {
    if (match("where")) {
      expect(":");
      result.condition = block_expression();
      continue;
    }
    if (match("set")) {
      expect("@");
      const Token context_token = peek();
      const std::string context = identifier();
      const auto target = std::find_if(
          result.to.begin(), result.to.end(), [&](const TransitionTarget& item) {
            return item.binding.context == context;
          });
      if (target == result.to.end()) {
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
      result.action = block_action();
      continue;
    }
    if (match("ensure")) {
      expect(":");
      result.obligation = block_temporal_expression();
      continue;
    }
    fail(peek(), "anonymous transition requires where, set, do, or ensure");
  }
  dedent();
  if (result.from.empty() || result.to.empty()) {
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
    result.anonymous_transitions.push_back(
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

CompactStateDeclaration Parser::compact_state() {
  const Token start = peek();
  expect("state");
  CompactStateDeclaration result;
  result.line = start.line;
  result.column = start.column;
  do {
    if (at(TokenKind::Newline) || at(TokenKind::End)) {
      fail(peek(), "compact state declaration must end with ';' on the same line");
    }
    result.names.push_back(identifier());
  } while (match(","));
  expect(";");
  newline();
  return result;
}

CompactTransitionDeclaration Parser::compact_transition() {
  const Token start = peek();
  expect("trans");
  CompactTransitionDeclaration result;
  result.line = start.line;
  result.column = start.column;
  const std::string first = identifier();
  if (match(":")) {
    result.family = first;
    if (!at("<") && !at("{")) result.from = identifier();
  } else {
    result.from = first;
  }
  if (at("<") || at("{")) {
    const auto element_tokens = [&](std::string_view close) {
      std::vector<Token> tokens;
      std::size_t nested = 0;
      while (!(at(",") && nested == 0U) && !(at(close) && nested == 0U)) {
        if (at(TokenKind::End) || at(TokenKind::Newline)) {
          fail(peek(), "compact pattern container must stay on one line");
        }
        Token token = take();
        if (token.text == "(" || token.text == "[" || token.text == "{" ||
            token.text == "<") {
          ++nested;
        } else if (token.text == ")" || token.text == "]" || token.text == "}" ||
                   token.text == ">") {
          if (nested == 0U) fail(token, "unbalanced compact pattern element");
          --nested;
        }
        tokens.push_back(std::move(token));
      }
      return tokens;
    };

    const auto add_pattern = [&](std::vector<Token> tokens) {
      if (tokens.empty() || tokens.front().kind != TokenKind::Identifier) {
        fail(peek(), "compact transition pattern needs a leading state name");
      }
      const std::string state = tokens.front().text;
      if (std::find(result.from_states.begin(), result.from_states.end(), state) ==
          result.from_states.end()) {
        result.from_states.push_back(state);
      }
      FlatParser parser(std::move(tokens), types_);
      ExprPtr predicate = parser.expression();
      parser.expect_end();
      auto leaf = std::make_shared<AnonymousRelationPattern>();
      leaf->kind = AnonymousRelationPattern::Kind::Predicate;
      leaf->predicate = predicate;
      result.condition = result.from_states.size() == 1U &&
                                 result.condition->kind == Expr::Kind::Literal &&
                                 result.condition->literal->as_bool()
                             ? predicate
                             : make_binary("and", std::move(result.condition),
                                           predicate);
      return leaf;
    };
    std::function<std::shared_ptr<AnonymousRelationPattern>()> pattern_group = [&]() {
      const std::string open = take().text;
      const std::string close = open == "<" ? ">" : "}";
      auto group = std::make_shared<AnonymousRelationPattern>();
      group->kind = open == "<" ? AnonymousRelationPattern::Kind::Product
                                  : AnonymousRelationPattern::Kind::Union;
      if (match(close)) return group;
      do {
        group->children.push_back(at("<") || at("{")
                                      ? pattern_group()
                                      : add_pattern(element_tokens(close)));
      } while (match(","));
      expect(close);
      if (group->kind == AnonymousRelationPattern::Kind::Union) {
        std::sort(group->children.begin(), group->children.end(),
                  [](const auto& left, const auto& right) {
                    const std::string left_key = left->predicate ? left->predicate->text : "";
                    const std::string right_key = right->predicate ? right->predicate->text : "";
                    return left_key < right_key;
                  });
      }
      return group;
    };
    result.unordered_from = at("{");
    result.anonymous_relation = pattern_group();
    if (result.unordered_from) {
      std::sort(result.from_states.begin(), result.from_states.end());
    }
    if (result.from_states.empty()) fail(start, "compact pattern cannot be empty");
    result.from = result.from_states.front();
    expect("->");
    if (!at("<") && !at("{")) {
      fail(peek(), "compact pattern transition needs a target container");
    }
    const auto add_update = [&](std::vector<Token> tokens) {
      if (tokens.empty()) fail(start, "compact update needs a value expression");
      std::size_t local_cursor = 0;
      const auto local_take = [&]() -> const Token& {
        if (local_cursor >= tokens.size()) fail(start, "incomplete compact update");
        return tokens[local_cursor++];
      };
      CompactTransitionDeclaration::Update update;
      const Token item = local_take();
      if (item.kind != TokenKind::Identifier) {
        fail(item, "compact update needs a leading state name");
      }
      update.line = item.line;
      update.column = item.column;
      update.state = item.text;
      if (local_take().text != ".") fail(item, "compact update needs 'state.field'");
      const Token field = local_take();
      if (field.kind != TokenKind::Identifier) fail(field, "compact update needs a field name");
      update.field = field.text;
      if (local_take().text != "=") fail(item, "compact update needs '='");
      std::vector<Token> value_tokens;
      while (local_cursor < tokens.size()) {
        value_tokens.push_back(std::move(tokens[local_cursor++]));
      }
      if (value_tokens.empty()) fail(item, "compact update needs a value expression");
      FlatParser parser(std::move(value_tokens), types_);
      update.value = parser.expression();
      parser.expect_end();
      if (std::find(result.to_states.begin(), result.to_states.end(), update.state) ==
          result.to_states.end()) {
        result.to_states.push_back(update.state);
      }
      result.updates.push_back(std::move(update));
    };
    std::function<void()> update_group = [&]() {
      const std::string open = take().text;
      const std::string close = open == "<" ? ">" : "}";
      if (match(close)) return;
      do {
        if (at("<") || at("{")) update_group();
        else add_update(element_tokens(close));
      } while (match(","));
      expect(close);
    };
    result.unordered_to = at("{");
    update_group();
    if (result.unordered_to) {
      std::sort(result.to_states.begin(), result.to_states.end());
    }
    if (result.to_states.empty()) fail(start, "compact update container cannot be empty");
    result.to = result.to_states.front();
  } else {
    result.from_states.push_back(result.from);
    expect("->");
    result.to = identifier();
    result.to_states.push_back(result.to);
  }
  if (match("when")) {
    std::vector<Token> expression_tokens;
    std::size_t depth = 0;
    while (!at(";")) {
      if (at(TokenKind::Newline) || at(TokenKind::End)) {
        fail(peek(), "compact trans declaration must end with ';' on the same line");
      }
      Token token = take();
      if (token.text == "(" || token.text == "[" || token.text == "{") {
        ++depth;
      } else if (token.text == ")" || token.text == "]" || token.text == "}") {
        if (depth != 0) --depth;
      } else if (token.text == "," && depth == 0) {
        token.kind = TokenKind::Identifier;
        token.text = "and";
      }
      expression_tokens.push_back(std::move(token));
    }
    if (expression_tokens.empty()) fail(start, "compact trans when clause is empty");
    FlatParser parser(std::move(expression_tokens), types_);
    ExprPtr condition = parser.expression();
    parser.expect_end();
    result.condition = make_binary("and", std::move(result.condition),
                                   std::move(condition));
  }
  expect(";");
  newline();
  return result;
}

CompactProcedureDeclaration Parser::compact_procedure() {
  const Token start = peek();
  expect("procedure");
  CompactProcedureDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.name = identifier();

  const auto compact_literal = [&]() -> std::pair<DataType, Value> {
    if (match("true")) return {bool_type(), Value(true)};
    if (match("false")) return {bool_type(), Value(false)};
    if (at(TokenKind::String)) return {string_type(), Value(take().text)};
    const bool negative = match("-");
    if (!at(TokenKind::Integer)) {
      fail(peek(), "compact procedure field requires a bool, integer, rational, or string literal");
    }
    const Token numerator_token = take();
    ExactInt numerator;
    try {
      numerator = ExactInt::parse(numerator_token.text);
    } catch (const Error& error) {
      fail(numerator_token, error.what());
    }
    if (negative) numerator = -numerator;
    if (!match("/")) return {int_type(), Value(std::move(numerator))};
    const bool denominator_negative = match("-");
    if (!at(TokenKind::Integer)) fail(peek(), "expected rational denominator");
    const Token denominator_token = take();
    ExactInt denominator;
    try {
      denominator = ExactInt::parse(denominator_token.text);
    } catch (const Error& error) {
      fail(denominator_token, error.what());
    }
    if (denominator_negative) denominator = -denominator;
    try {
      return {rational_type(),
              Value(Rational(std::move(numerator), std::move(denominator)))};
    } catch (const Error& error) {
      fail(denominator_token, error.what());
    }
  };

  bool need_item = true;
  while (!at("&") && !at(";")) {
    if (at(TokenKind::Newline) || at(TokenKind::End)) {
      fail(peek(), "compact procedure declaration must end with ';' on the same line");
    }
    if (!need_item) expect(",");
    const Token item_start = peek();
    const std::string state_name = identifier();
    if (match(".")) {
      const std::string field_name = identifier();
      expect("=");
      auto [type, value] = compact_literal();
      result.fields.push_back(CompactFieldInitialization{
          state_name, field_name, std::move(type), std::move(value),
          item_start.line, item_start.column});
    } else {
      result.active_states.push_back(state_name);
    }
    need_item = false;
  }
  if (result.active_states.empty()) {
    fail(start, "compact procedure requires at least one initial state");
  }
  if (match("&")) {
    expect("inject");
    result.injection = identifier();
  }
  expect(";");
  newline();
  return result;
}

CompactTraceDeclaration Parser::compact_trace() {
  const Token start = peek();
  expect("trace");
  expect("@");
  CompactTraceDeclaration result;
  result.line = start.line;
  result.column = start.column;
  result.procedure = identifier();
  expect(";");
  newline();
  return result;
}

void Parser::lower_compact(
    Program::Impl& program,
    const std::vector<CompactStateDeclaration>& states,
    const std::vector<CompactTransitionDeclaration>& transitions,
    const std::vector<CompactProcedureDeclaration>& procedures,
    const std::vector<CompactTraceDeclaration>& traces) {
  if (states.empty() && transitions.empty() && procedures.empty() && traces.empty()) return;

  std::map<std::string, std::string, std::less<>> parent;
  std::map<std::string, std::pair<std::size_t, std::size_t>, std::less<>> locations;
  for (const CompactStateDeclaration& declaration : states) {
    for (const std::string& name : declaration.names) {
      if (!parent.emplace(name, name).second) {
        throw Error("duplicate compact state '" + name + "'", declaration.line,
                    declaration.column);
      }
      locations.emplace(name, std::pair{declaration.line, declaration.column});
    }
  }
  if (parent.empty()) {
    const auto& declaration = !transitions.empty()
                                  ? std::pair{transitions.front().line,
                                              transitions.front().column}
                                  : !procedures.empty()
                                        ? std::pair{procedures.front().line,
                                                    procedures.front().column}
                                        : std::pair{traces.front().line,
                                                    traces.front().column};
    throw Error("compact model must declare states before use", declaration.first,
                declaration.second);
  }

  const auto find_root = [&](std::string name) {
    while (parent.at(name) != name) name = parent.at(name);
    return name;
  };
  const auto require_state = [&](std::string_view name, std::size_t line,
                                 std::size_t column) {
    if (!parent.contains(name)) {
      throw Error("compact model references unknown state '" + std::string(name) + "'",
                  line, column);
    }
  };
  for (const CompactTransitionDeclaration& transition : transitions) {
    for (const std::string& state : transition.from_states) {
      require_state(state, transition.line, transition.column);
    }
    for (const std::string& state : transition.to_states) {
      require_state(state, transition.line, transition.column);
    }
    if (transition.from_states.size() != transition.to_states.size()) {
      throw Error("compact pattern/update containers must cover the same state axes",
                  transition.line, transition.column);
    }
    if (transition.unordered_from || transition.unordered_to) {
      std::set<std::string, std::less<>> sources(transition.from_states.begin(),
                                                 transition.from_states.end());
      std::set<std::string, std::less<>> targets(transition.to_states.begin(),
                                                 transition.to_states.end());
      if (sources != targets) {
        throw Error("unordered compact containers pair state axes by name",
                    transition.line, transition.column);
      }
      continue;
    }
    for (std::size_t index = 0; index < transition.from_states.size(); ++index) {
      const std::string left = find_root(transition.from_states[index]);
      const std::string right = find_root(transition.to_states[index]);
      if (left != right) {
        const std::string keep = std::min(left, right);
        const std::string merge = std::max(left, right);
        parent[merge] = keep;
      }
    }
  }
  for (auto& [name, root] : parent) root = find_root(name);

  std::map<std::string, std::string, std::less<>> contexts;
  for (const auto& [name, root] : parent) {
    static_cast<void>(name);
    contexts.try_emplace(root, "compact_" + root);
  }
  const auto context_for = [&](std::string_view state) -> const std::string& {
    return contexts.at(parent.at(std::string(state)));
  };

  struct CompactField {
    DataType type;
    Value value;
    std::size_t line;
    std::size_t column;
  };
  std::map<std::pair<std::string, std::string>, CompactField> fields;
  for (const CompactProcedureDeclaration& procedure : procedures) {
    for (const std::string& state : procedure.active_states) {
      require_state(state, procedure.line, procedure.column);
    }
    for (const CompactFieldInitialization& field : procedure.fields) {
      require_state(field.state, field.line, field.column);
      const auto key = std::pair{parent.at(field.state), field.field};
      const auto [found, inserted] = fields.emplace(
          key, CompactField{field.type, field.value, field.line, field.column});
      if (!inserted &&
          (found->second.type != field.type || !(found->second.value == field.value))) {
        throw Error("compact procedures disagree on default field '" + field.field +
                        "' for state axis @" + context_for(field.state),
                    field.line, field.column);
      }
    }
  }

  std::map<std::string, std::string, std::less<>> first_state;
  for (const auto& [name, root] : parent) first_state.try_emplace(root, name);
  for (const auto& [name, root] : parent) {
    const auto [line, column] = locations.at(name);
    State state;
    state.name = name;
    state.context = context_for(name);
    state.initial = first_state.at(root) == name;
    state.line = line;
    state.column = column;
    for (const auto& [key, field] : fields) {
      if (key.first != root) continue;
      state.fields.push_back(Field{key.second, field.type, field.value, Field::Merge::Reject,
                                   field.line, field.column});
    }
    program.states.push_back(std::move(state));
  }

  const std::function<void(const ExprPtr&)> rewrite_names = [&](const ExprPtr& expression) {
    if (!expression) return;
    if (expression->kind == Expr::Kind::RelationMatch && expression->text == "~" &&
        expression->left && expression->left->kind == Expr::Kind::Name &&
        parent.contains(expression->left->text) && expression->right &&
        expression->right->kind == Expr::Kind::Name) {
      if (const auto relation = program.relations.find(expression->right->text);
          relation != program.relations.end() &&
          relation->second.type.direct_relation_row &&
          relation->second.type.elements.front().kind == DataType::Kind::Named &&
          relation->second.type.elements.front().elements.empty() &&
          types_.at(relation->second.type.elements.front().name).kind ==
              TypeDefinition::Kind::Name) {
        expression->left = make_literal(
            Value(ValueName{relation->second.type.elements.front().name,
                            expression->left->text}),
            expression->line, expression->column);
      }
    }
    if (expression->kind == Expr::Kind::Name) {
      const std::size_t dot = expression->text.find('.');
      if (dot != std::string::npos) {
        const std::string state = expression->text.substr(0, dot);
        if (parent.contains(state)) {
          expression->text = contexts.size() == 1U
                                 ? expression->text.substr(dot + 1U)
                                 : context_for(state) + expression->text.substr(dot);
        }
      }
    }
    rewrite_names(expression->left);
    rewrite_names(expression->right);
    rewrite_names(expression->third);
    for (const ExprPtr& child : expression->children) rewrite_names(child);
    for (const MatchArm& arm : expression->arms) rewrite_names(arm.body);
    for (const ComprehensionClause& clause : expression->clauses) {
      rewrite_names(clause.expression);
    }
  };
  for (const CompactTransitionDeclaration& transition : transitions) {
    rewrite_names(transition.condition);
    for (const CompactTransitionDeclaration::Update& update : transition.updates) {
      rewrite_names(update.value);
    }
  }

  std::set<std::string, std::less<>> explicit_families;
  for (const CompactTransitionDeclaration& transition : transitions) {
    if (!transition.family.empty()) explicit_families.insert(transition.family);
  }
  std::vector<std::pair<std::string, std::vector<const CompactTransitionDeclaration*>>>
      transition_families;
  std::map<std::string, std::size_t, std::less<>> family_indexes;
  std::map<std::string, std::size_t, std::less<>> generated_ordinals;
  for (const CompactTransitionDeclaration& transition : transitions) {
    std::string family_name = transition.family;
    if (family_name.empty()) {
      const std::string base = transition.from + "_to_" + transition.to;
      family_name = base;
      std::size_t& ordinal = generated_ordinals[base];
      while (explicit_families.contains(family_name) || family_indexes.contains(family_name)) {
        family_name = base + "_" + std::to_string(++ordinal + 1U);
      }
    }
    auto found = family_indexes.find(family_name);
    if (found == family_indexes.end()) {
      const std::size_t index = transition_families.size();
      family_indexes.emplace(family_name, index);
      transition_families.push_back({family_name, {}});
      found = family_indexes.find(family_name);
    }
    transition_families[found->second].second.push_back(&transition);
  }
  for (const CompactProcedureDeclaration& procedure : procedures) {
    if (!procedure.injection.empty() && !family_indexes.contains(procedure.injection)) {
      throw Error("compact procedure inject references undefined transition '" +
                      procedure.injection + "'",
                  procedure.line, procedure.column);
    }
  }

  for (const auto& [family_name, routes] : transition_families) {
    Transition family;
    family.name = family_name;
    family.event = family_name;
    family.line = routes.front()->line;
    family.column = routes.front()->column;
    std::map<std::string, std::size_t, std::less<>> route_names;
    for (std::size_t index = 0; index < routes.size(); ++index) {
      const CompactTransitionDeclaration& compact = *routes[index];
      std::string route_name = compact.from + "_to_" + compact.to;
      const std::size_t ordinal = ++route_names[route_name];
      if (ordinal != 1U) route_name += "_" + std::to_string(ordinal);
      TransitionAlternative route;
      route.name = std::move(route_name);
      for (const std::string& state : compact.from_states) {
        route.from.push_back(StateBinding{state, context_for(state),
                                          compact.line, compact.column});
      }
      for (const std::string& state : compact.to_states) {
        TransitionTarget target{
            StateBinding{state, context_for(state), compact.line, compact.column}, {}};
        for (const CompactTransitionDeclaration::Update& update : compact.updates) {
          if (update.state != state) continue;
          target.assignments.push_back(
              Assignment{update.field, update.value, update.line, update.column});
        }
        route.to.push_back(std::move(target));
      }
      route.condition = compact.condition;
      if (index == 0) {
        family.case_name = std::move(route.name);
        family.from = std::move(route.from);
        family.to = std::move(route.to);
        family.condition = std::move(route.condition);
      } else {
        family.alternatives.push_back(std::move(route));
      }
    }
    program.transitions.push_back(std::move(family));
  }

  for (const CompactProcedureDeclaration& compact : procedures) {
    ProcedureDeclaration procedure;
    procedure.name = compact.name;
    procedure.initial_context = "compact";
    procedure.line = compact.line;
    procedure.column = compact.column;
    std::set<std::string, std::less<>> selected_contexts;
    for (const std::string& state : compact.active_states) {
      const std::string& context = context_for(state);
      if (!selected_contexts.insert(context).second) continue;
      procedure.initial_states.push_back(
          StateBinding{state, context, compact.line, compact.column});
    }
    if (!program.procedures.emplace(procedure.name, std::move(procedure)).second) {
      throw Error("duplicate procedure declaration '" + compact.name + "'",
                  compact.line, compact.column);
    }
  }

  for (const CompactTraceDeclaration& compact : traces) {
    std::string procedure_name = compact.procedure;
    if (procedure_name == "procedure") {
      if (procedures.size() != 1U) {
        throw Error("trace @procedure requires exactly one compact procedure",
                    compact.line, compact.column);
      }
      procedure_name = procedures.front().name;
    }
    const auto procedure = std::find_if(
        procedures.begin(), procedures.end(), [&](const CompactProcedureDeclaration& item) {
          return item.name == procedure_name;
        });
    if (procedure == procedures.end()) {
      throw Error("compact trace references unknown compact procedure '" + procedure_name +
                      "'",
                  compact.line, compact.column);
    }
    TraceDeclaration trace;
    trace.name = procedure_name;
    trace.root_context = "compact";
    trace.line = compact.line;
    trace.column = compact.column;
    trace.has_capture = true;
    trace.capture_mode = TraceCaptureMode::Closed;
    trace.captured_procedures.insert(procedure_name);
    if (!procedure->injection.empty()) {
      trace.has_replay = true;
      EventBatch batch;
      batch.events.push_back(Event{procedure->injection, {}});
      trace.events.rounds.push_back(std::move(batch));
      trace.replay_paths.push_back({""});
      trace.replay_procedures.push_back({procedure_name});
      trace.replay_transitions.push_back({procedure->injection});
    }
    program.traces.push_back(std::move(trace));
  }
}

std::string capture_instance_name(const CaptureBinding& binding) {
  if (binding.session == "default") return binding.trace;
  return binding.trace + "/" + binding.session;
}

void aggregate_distributed_captures(Program::Impl& program) {
  struct Aggregate {
    std::set<std::pair<std::string, std::string>> states;
    std::set<std::string, std::less<>> transitions;
    std::set<std::string, std::less<>> procedures;
  };
  std::map<CaptureBinding, Aggregate> aggregates;
  for (const State& state : program.states) {
    for (const CaptureBinding& binding : state.captures) {
      aggregates[binding].states.emplace(state.context, state.name);
    }
  }
  for (const Transition& transition : program.transitions) {
    for (const CaptureBinding& binding : transition.captures) {
      aggregates[binding].transitions.insert(transition.name);
    }
  }
  for (const auto& [name, procedure] : program.procedures) {
    for (const CaptureBinding& binding : procedure.captures) {
      aggregates[binding].procedures.insert(name);
    }
  }

  for (const auto& [binding, aggregate] : aggregates) {
    const std::string instance_name = capture_instance_name(binding);
    auto instance = std::find_if(
        program.traces.begin(), program.traces.end(),
        [&](const TraceDeclaration& trace) { return trace.name == instance_name; });
    if (instance == program.traces.end()) {
      TraceDeclaration generated;
      const auto templ = std::find_if(
          program.traces.begin(), program.traces.end(),
          [&](const TraceDeclaration& trace) { return trace.name == binding.trace; });
      if (templ != program.traces.end()) generated = *templ;
      generated.name = instance_name;
      if (!generated.has_capture) {
        generated.has_capture = true;
        generated.capture_mode = TraceCaptureMode::Projected;
      }
      program.traces.push_back(std::move(generated));
      instance = std::prev(program.traces.end());
    } else if (!instance->has_capture) {
      instance->has_capture = true;
      instance->capture_mode = TraceCaptureMode::Projected;
    }
    for (const auto& [context, state] : aggregate.states) {
      const bool duplicate = std::any_of(
          instance->capture.begin(), instance->capture.end(),
          [&](const StateBinding& item) {
            return item.context == context && item.state == state;
          });
      if (!duplicate) instance->capture.push_back(StateBinding{state, context});
    }
    instance->paths.insert(aggregate.transitions.begin(),
                           aggregate.transitions.end());
    instance->captured_procedures.insert(aggregate.procedures.begin(),
                                         aggregate.procedures.end());
  }
}

std::shared_ptr<Program::Impl> Parser::program() {
  auto result = std::make_shared<Program::Impl>();
  std::vector<CompactStateDeclaration> compact_states;
  std::vector<CompactTransitionDeclaration> compact_transitions;
  std::vector<CompactProcedureDeclaration> compact_procedures;
  std::vector<CompactTraceDeclaration> compact_traces;
  while (!at(TokenKind::End)) {
    if (at(TokenKind::Newline)) {
      take();
    } else if (at("record") || at("variant") || at("enum") || at("newtype") ||
               at("name")) {
      TypeDefinition definition = type_definition();
      if (types_.contains(definition.name)) {
        fail(peek(), "duplicate type '" + definition.name + "'");
      }
      types_.emplace(definition.name, std::move(definition));
    } else if (at("port")) {
      result->action_ports.push_back(action_port_declaration());
    } else if (at("do")) {
      DoDeclaration declaration = do_declaration();
      if (!result->dos.emplace(declaration.name, std::move(declaration)).second) {
        fail(peek(), "duplicate do declaration");
      }
    } else if (at("function")) {
      FunctionDeclaration function = function_declaration();
      if (!result->functions.emplace(function.name, std::move(function)).second) {
        fail(peek(), "duplicate function declaration");
      }
    } else if (at("relation")) {
      std::size_t lookahead = 1U;
      const bool has_name = peek(lookahead).kind == TokenKind::Identifier;
      if (has_name) ++lookahead;
      if (peek(lookahead).text == "@") lookahead += 2U;
      const bool state_relation = has_name && peek(lookahead).text == ":" &&
          peek(lookahead + 1U).kind == TokenKind::Newline;
      if (state_relation) {
        Transition parsed = transition(true);
        StateRelationTemplate relation;
        relation.name = std::move(parsed.name);
        relation.context = std::move(parsed.declaration_context);
        relation.line = parsed.line;
        relation.column = parsed.column;
        relation.routes.push_back(StateRelationRoute{
            std::move(parsed.case_name), std::move(parsed.from),
            std::move(parsed.condition), std::move(parsed.route_context)});
        for (TransitionAlternative& alternative : parsed.alternatives) {
          relation.routes.push_back(StateRelationRoute{
              std::move(alternative.name), std::move(alternative.from),
              std::move(alternative.condition),
              std::move(alternative.lexical_context)});
        }
        if (result->relations.contains(relation.name) ||
            result->state_relation_templates.contains(relation.name)) {
          fail(peek(), "duplicate relation declaration");
        }
        state_relation_templates_.emplace(relation.name, relation);
        result->state_relation_templates.emplace(relation.name, std::move(relation));
      } else {
        RelationDeclaration relation = relation_declaration();
        if (result->state_relation_templates.contains(relation.name) ||
            !result->relations.emplace(relation.name, std::move(relation)).second) {
          fail(peek(), "duplicate relation declaration");
        }
      }
    } else if (at("state")) {
      if (peek(2).text == "," || peek(2).text == ";") {
        compact_states.push_back(compact_state());
      } else {
        ParsedStateDeclaration declaration = state();
        result->state_schemas.push_back(std::move(declaration.schema));
        result->states.insert(
            result->states.end(),
            std::make_move_iterator(declaration.lowered_states.begin()),
            std::make_move_iterator(declaration.lowered_states.end()));
      }
    } else if (at("trans")) {
      compact_transitions.push_back(compact_transition());
    } else if (at("transition")) {
      result->transitions.push_back(transition());
    } else if (at("procedure")) {
      if (peek(2).text != "@") {
        compact_procedures.push_back(compact_procedure());
      } else {
        ProcedureDeclaration declaration = procedure();
        result->transitions.insert(
            result->transitions.end(),
            std::make_move_iterator(declaration.anonymous_transitions.begin()),
            std::make_move_iterator(declaration.anonymous_transitions.end()));
        declaration.anonymous_transitions.clear();
        if (!result->procedures.emplace(declaration.name, std::move(declaration)).second) {
          fail(peek(), "duplicate procedure declaration");
        }
      }
    } else if (at("trace")) {
      if (peek(1).text == "@") {
        compact_traces.push_back(compact_trace());
      } else {
        result->traces.push_back(trace(result->transitions));
      }
    } else if (at("Claim")) {
      result->claims.push_back(claim());
    } else {
      fail(peek(), "expected type, name, relation, port, do, function, state, trans, transition, procedure, trace, or Claim declaration");
    }
  }
  lower_compact(*result, compact_states, compact_transitions, compact_procedures,
                compact_traces);
  aggregate_distributed_captures(*result);
  result->types = types_;
  return result;
}

}  // namespace internal

Error::Error(std::string message, std::size_t line, std::size_t column)
    : std::runtime_error(std::move(message)), line_(line), column_(column) {}

Program::Program() = default;
Program::Program(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}
bool Program::empty() const noexcept { return !impl_; }
const std::shared_ptr<const Program::Impl>& Program::implementation() const noexcept { return impl_; }

Program parse(std::string_view source) {
  Parser parser(lex(source));
  auto implementation = parser.program();
  verify_program(*implementation);
  implementation->source_digest = internal::source_digest(source);
  return Program(std::move(implementation));
}

namespace {

SourcePosition position_at(std::string_view source, std::size_t offset) {
  if (offset > source.size()) throw Error("source position is outside the document");
  SourcePosition position{1, 1, offset};
  for (std::size_t index = 0; index < offset; ++index) {
    if (source[index] == '\n') {
      ++position.line;
      position.column = 1;
    } else {
      ++position.column;
    }
  }
  return position;
}

SourcePosition position_from_line_column(std::string_view source, std::size_t line,
                                         std::size_t column) {
  if (line == 0 || column == 0) return position_at(source, 0);
  std::size_t current_line = 1;
  std::size_t offset = 0;
  while (current_line < line && offset < source.size()) {
    if (source[offset++] == '\n') ++current_line;
  }
  if (current_line != line) return position_at(source, source.size());
  const std::size_t line_start = offset;
  while (offset < source.size() && source[offset] != '\n' &&
         offset - line_start + 1 < column) {
    ++offset;
  }
  return position_at(source, offset);
}

Diagnostic error_diagnostic(std::string_view source, const Error& error,
                            std::string code) {
  const SourcePosition start = position_from_line_column(
      source, error.line() == 0 ? 1 : error.line(), error.column() == 0 ? 1 : error.column());
  const std::size_t length =
      start.offset < source.size() && source[start.offset] != '\n' ? 1U : 0U;
  const SourcePosition end = position_at(source, start.offset + length);
  return {std::move(code), DiagnosticSeverity::Error, error.what(), {start, end}};
}

}  // namespace

LanguageAnalysis analyze_source(std::string_view source, std::string uri,
                                std::uint64_t version) {
  LanguageAnalysis result;
  result.uri = std::move(uri);
  result.version = version;
  std::vector<Token> tokens;
  try {
    tokens = lex(source, &result.highlights);
  } catch (const Error& error) {
    result.diagnostics.push_back(error_diagnostic(source, error, "DTESSL1001"));
    return result;
  }

  std::shared_ptr<Program::Impl> implementation;
  try {
    Parser parser(std::move(tokens));
    implementation = parser.program();
  } catch (const Error& error) {
    result.diagnostics.push_back(error_diagnostic(source, error, "DTESSL1002"));
    return result;
  }

  try {
    verify_program(*implementation);
  } catch (const Error& error) {
    result.diagnostics.push_back(error_diagnostic(source, error, "DTESSL2001"));
  }
  return result;
}

}  // namespace dtessl
