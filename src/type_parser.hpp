#pragma once

#include "type_ref.hpp"
#include "lexer.hpp"

namespace dtessl::internal {

// Both grammars advance the same cursor as their surrounding construct.
// Only declarations can attach a static domain or a specific type trait.
class TypeParser {
 protected:
  TypeParser(std::vector<Token> tokens, const TypeRegistry& types)
      : tokens_(std::move(tokens)), types_(types) {}

  const Token& peek(std::size_t offset = 0) const;
  bool at(TokenKind kind) const { return peek().kind == kind; }
  bool at(std::string_view text) const { return peek().text == text; }
  bool at_end() const { return at(TokenKind::End); }
  Token take();
  bool match(std::string_view text);
  void expect(std::string_view text);
  void expect(TokenKind kind, std::string_view description);
  Token identifier_token();
  std::string identifier() { return identifier_token().text; }

  enum class TypeSite { Declaration, Argument };
  DataType type(TypeSite site = TypeSite::Declaration, std::size_t depth = 0);
  TypeRef declared_type();
  Value initial_value(const DataType& expected_type);

  std::vector<Token> tokens_;
  const TypeRegistry& types_;
  std::size_t cursor_{0};

 private:
  void domain_suffix(DataType& result);
};

}  // namespace dtessl::internal
