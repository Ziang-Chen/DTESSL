#include "parser.hpp"
#include "internal_ast.hpp"

namespace dtessl {

using namespace internal;

Error::Error(std::string message, std::size_t line, std::size_t column)
    : std::runtime_error(std::move(message)), line_(line), column_(column) {}

Program::Program() = default;
Program::Program(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}
bool Program::empty() const noexcept { return !impl_; }
const std::shared_ptr<const Program::Impl>& Program::implementation() const noexcept { return impl_; }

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

// Both public entry points run exactly the same passes. The language
// service additionally retains highlighting and classifies the first error.
std::shared_ptr<Program::Impl> compile_source(std::string_view source,
                                              LanguageAnalysis* analysis = nullptr) {
  const char* code = "DTESSL1001";
  try {
    auto tokens = lex(source, analysis ? &analysis->highlights : nullptr);
    code = "DTESSL1002";
    auto program = std::make_shared<Program::Impl>();
    Parser(std::move(tokens), *program).parse_declarations();
    code = "DTESSL2001";
    verify_program(*program);
    return program;
  } catch (const Error& error) {
    if (!analysis) throw;
    analysis->diagnostics.push_back(error_diagnostic(source, error, code));
    return {};
  }
}

}  // namespace

Program parse(std::string_view source) {
  auto implementation = compile_source(source);
  implementation->source_digest = internal::source_digest(source);
  return Program(std::move(implementation));
}

LanguageAnalysis analyze_source(std::string_view source, std::string uri,
                                std::uint64_t version) {
  LanguageAnalysis result;
  result.uri = std::move(uri);
  result.version = version;
  compile_source(source, &result);
  return result;
}

}  // namespace dtessl
