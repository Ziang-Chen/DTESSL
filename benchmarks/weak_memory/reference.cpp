// Independently dispatch by string and replay any witness with dense IDs.
// No expected outcomes, solver graph, or primary-run traces enter this process.
#include "dtessl/solver.hpp"

#include <fstream>
#include <iostream>
#include <sstream>

int main(int argc, char** argv) try {
  if (argc < 3) return 2;
  std::ifstream source(argv[1]);
  if (!source) throw dtessl::Error("cannot read litmus model");
  std::ostringstream text;
  text << source.rdbuf();
  const auto program = dtessl::parse(text.str());
  const dtessl::Solver solver(program, dtessl::SolverEncoding::ReferenceStrings);
  for (int i = 2; i < argc; ++i) {
    const auto result = solver.verify_claim(argv[i]);
    if (result.coverage.truncated() || !result.coverage.candidate_enumeration_complete) {
      throw dtessl::Error("incomplete reference coverage");
    }
    if (result.status == dtessl::ClaimSolveStatus::Counterexample) {
      (void)dtessl::validate_counterexample(program, argv[i], {}, result,
                                           dtessl::SolverEncoding::DenseIds);
    } else if (result.status != dtessl::ClaimSolveStatus::Verified) {
      throw dtessl::Error("inconclusive reference query");
    }
    std::cout << argv[i] << " " << dtessl::claim_solve_status_name(result.status) << "\n";
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
