// Independent oracle over all labelled directed graphs on three vertices.
// Each edge gets its own deterministic transition. No Solver graph, monitor
// or runtime evaluator is used to decide the expected answers.
#include "dtessl/solver.hpp"

#include <array>
#include <iostream>
#include <sstream>
#include <string>

namespace {
using namespace dtessl;
using Status = ClaimSolveStatus;

struct Graph {
  unsigned edges;
  unsigned labels;

  bool goal(unsigned v) const { return (labels & (1U << v)) != 0; }
  bool edge(unsigned u, unsigned v) const {
    return (edges & (1U << (3U * u + v))) != 0;
  }
  bool live(unsigned u) const { return ((edges >> (3U * u)) & 7U) != 0; }

  // A shortest path to a target has <=2 edges. A path of 3 edges
  // avoiding done repeats a vertex and can be extended forever.
  bool always_clear(unsigned v, unsigned remaining) const {
    if (goal(v)) return false;
    if (remaining == 0) return true;
    for (unsigned w = 0; w < 3; ++w) {
      if (edge(v, w) && !always_clear(w, remaining - 1)) return false;
    }
    return true;
  }

  bool all_reach(unsigned v, unsigned remaining) const {
    if (goal(v)) return true;
    if (!live(v) || remaining == 0) return false;
    for (unsigned w = 0; w < 3; ++w) {
      if (edge(v, w) && !all_reach(w, remaining - 1)) return false;
    }
    return true;
  }

  Program program() const {
    std::ostringstream src;
    for (unsigned v = 0; v < 3; ++v) {
      src << "state S" << v << " @ sys" << (v == 0 ? " initial" : "")
          << ":\n  done: bool = " << (goal(v) ? "true" : "false") << '\n';
    }
    for (unsigned u = 0; u < 3; ++u) {
      for (unsigned v = 0; v < 3; ++v) {
        if (edge(u, v) || (edges == 0 && u == 0 && v == 0)) {
          src << "transition T" << u << v << "():\n  case go (S" << u
              << " @ sys) -> (S" << v << " @ sys):\n    where:\n      "
              << (edges ? "true" : "false") << '\n';
        }
      }
    }
    src << R"(procedure P @ sys:
  initial (S0 @ sys)
Claim A @ procedure P:
  always(not done)
Claim F @ procedure P:
  eventually(done)
Claim W @ procedure P:
  within(2, done)
)";
    return parse(src.str());
  }
};

Status verdict(bool holds) {
  return holds ? Status::Verified : Status::Counterexample;
}

bool check(SolverEncoding encoding) {
  std::array<unsigned, 5> mismatches{};
  unsigned models = 0;
  unsigned different = 0;
  for (unsigned edges = 0; edges < 512; ++edges) {
    for (unsigned labels = 0; labels < 8; ++labels) {
      const Graph g{edges, labels};
      const Program program = g.program();
      const auto expect = [&](std::size_t slot, const char* name,
                              Status actual, Status expected) {
        if (actual == expected) return;
        if (++mismatches[slot] == 1) {
          std::cerr << name << " edges=" << edges << " labels=" << labels
                    << " expected=" << claim_solve_status_name(expected)
                    << " got=" << claim_solve_status_name(actual) << '\n';
        }
      };
      SolverLimits one;
      one.max_embeddings = 1;
      const auto cold = Solver(program, encoding).verify_claim("F", one);
      Solver shared(program, encoding);
      const auto full = shared.verify_claim("F");
      const auto warm = shared.verify_claim("F", one);
      const auto limited = g.goal(0) ? Status::Verified
          : (!g.live(0) || g.edge(0, 0)) ? Status::Counterexample
                                        : Status::BoundedVerified;
      const auto safety = Solver(program, encoding).verify_claim("A");
      const auto within = Solver(program, encoding).verify_claim("W");
      for (const auto* result : {&safety, &full, &within, &cold, &warm}) {
        if (result->status == Status::Counterexample) {
          (void)validate_counterexample(program, *result, encoding);
        }
      }
      expect(0, "always", safety.status,
             verdict(g.always_clear(0, 2)));
      expect(1, "eventually", full.status, verdict(g.all_reach(0, 3)));
      expect(2, "within", within.status,
             verdict(g.all_reach(0, 2)));
      expect(3, "cold", cold.status, limited);
      expect(4, "warm", warm.status, limited);
      if (cold.status != warm.status) ++different;
      ++models;
    }
  }
  std::cout << "models=" << models << " always=" << mismatches[0]
            << " eventually=" << mismatches[1] << " within=" << mismatches[2]
            << " cold=" << mismatches[3] << " warm=" << mismatches[4]
            << " cache_disagreements=" << different << '\n';
  return models == 4096 && different == 0 && mismatches == std::array<unsigned, 5>{};
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::string_view mode(argv[1]);
  if (mode == "dense") return check(dtessl::SolverEncoding::DenseIds) ? 0 : 1;
  if (mode == "reference") return check(dtessl::SolverEncoding::ReferenceStrings) ? 0 : 1;
  return 2;
}
