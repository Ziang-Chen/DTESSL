#include "dtessl/dtessl.hpp"
#include "dtessl/language_service.hpp"

#include <iostream>

namespace {
using namespace dtessl;

void require(bool ok, const char* message) {
  if (!ok) throw Error(message);
}

void check_verification() {
  constexpr auto invalid = R"(state First @ left initial:
  total: int = 1
state Second @ right initial:
  total: int = 0
  invariant:
    total > 0
transition Tick():
  case stay (First @ left) -> (First @ left):
    where:
      true
)";
  const auto analysis = analyze_source(invalid, "test://second-invariant", 1);
  try {
    (void)parse(invalid);
  } catch (const Error& error) {
    require(std::string_view(error.what()).find("invariant failed in state 'Second'") !=
                std::string_view::npos,
            "fixture failed before the second initial invariant");
    require(!analysis.valid() && analysis.diagnostics.front().message == error.what(),
            "language service skipped the second initial invariant");
    return;
  }
  throw Error("parse skipped the second initial invariant");
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc != 2) return 2;
    const std::string_view suite(argv[1]);
    if (suite == "verification") check_verification();
    else return 2;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
