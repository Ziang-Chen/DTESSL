#pragma once

#include "dtessl/language_service.hpp"

namespace dtessl::internal {

enum class TokenKind { Identifier, Integer, String, Symbol, Newline, Indent, Dedent, End };

struct Token {
  TokenKind kind;
  std::string text;
  std::size_t line;
  std::size_t column;
  std::size_t offset{0};
  std::size_t length{0};
};

SourcePosition position_at(std::string_view source, std::size_t offset);
[[noreturn]] void fail(const Token& token, const std::string& message);
std::vector<Token> lex(std::string_view source, std::vector<HighlightToken>* highlights = nullptr);

}  // namespace dtessl::internal
