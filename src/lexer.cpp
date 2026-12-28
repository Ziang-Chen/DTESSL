#include "lexer.hpp"
#include "dtessl/dtessl.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace dtessl::internal {

[[noreturn]] void fail(const Token& token, const std::string& message) {
  throw Error(message, token.line, token.column);
}

namespace {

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

}  // namespace

std::vector<Token> lex(std::string_view source,
                       std::vector<HighlightToken>* highlights) {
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

}  // namespace dtessl::internal
