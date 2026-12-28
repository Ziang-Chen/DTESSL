// Independent finite-set oracle. Each of 512 graphs has 8 different
// sets of vertices from which Grant can leave the graph for Done.
// Enumerate all possible sets of infinitely recurring vertices directly.
#include "dtessl/solver.hpp"

#include <iostream>
#include <sstream>

namespace {
using namespace dtessl;

struct Case {
  unsigned graph;
  unsigned grant;

  unsigned successors(unsigned i) const { return (graph >> (3U * i)) & 7U; }

  unsigned reach(unsigned from, unsigned allowed) const {
    unsigned reached = from;
    for (unsigned pass = 0; pass < 2; ++pass) {
      for (unsigned i = 0; i < 3; ++i) {
        if (reached & (1U << i)) reached |= successors(i) & allowed;
      }
    }
    return reached;
  }

  bool drains(bool strong) const {
    const auto accessible = reach(1, 7);
    for (unsigned i = 0; i < 3; ++i) {
      if ((accessible & (1U << i)) && !successors(i) && !(grant & (1U << i))) {
        return false;  // finite deadlock
      }
    }
    for (unsigned subset = 1; subset <= 7; ++subset) {
      if ((subset & accessible) != subset) continue;
      if (strong ? (subset & grant) != 0 : (subset & grant) == subset) continue;
      bool recurrent = true;
      for (unsigned i = 0; i < 3; ++i) {
        if (!(subset & (1U << i))) continue;
        recurrent &= (successors(i) & subset) != 0 && reach(1U << i, subset) == subset;
      }
      if (recurrent) return false;
    }
    return true;
  }

  Program program() const {
    std::ostringstream out;
    for (unsigned i = 0; i < 3; ++i) {
      out << "state V" << i << " @ sys" << (i ? "" : " initial") << ":\n  done: bool = false\n";
    }
    out << "state End @ sys:\n  done: bool = true\ntransition Grant():\n";
    for (unsigned i = 0; i < 3; ++i) {
      out << "  case g" << i << " (V" << i << " @ sys) -> (End @ sys):\n    where:\n      "
          << ((grant & (1U << i)) ? "true" : "false") << '\n';
    }
    for (unsigned i = 0; i < 3; ++i) {
      for (unsigned j = 0; j < 3; ++j) {
        if (successors(i) & (1U << j)) {
          out << "transition Edge" << i << j << "():\n  case go (V" << i << " @ sys) -> (V" << j
              << " @ sys):\n    where:\n      true\n";
        }
      }
    }
    out << "procedure P @ sys:\n  initial (V0 @ sys)\nClaim F @ procedure P:\n  "
           "eventually(done)\n";
    return parse(out.str());
  }
};
}  // namespace

int main(int argc, char** argv) try {
  const bool dense = argc == 2 && std::string_view(argv[1]) == "dense";
  if (!dense && (argc != 2 || std::string_view(argv[1]) != "reference")) return 2;
  const auto ids = SolverEncoding::DenseIds;
  const auto strings = SolverEncoding::ReferenceStrings;
  unsigned models = 0;
  unsigned replays = 0;
  for (unsigned graph = 0; graph < 512; ++graph) {
    for (unsigned grant = 0; grant < 8; ++grant) {
      const Case c{graph, grant};
      const auto p = c.program();
      Solver solver(p, dense ? ids : strings);
      for (bool strong : {false, true}) {
        SolverLimits limits;
        (strong ? limits.strong_fair : limits.weak_fair).push_back("Grant");
        const auto result = solver.verify_claim("F", limits);
        if (result.status != (c.drains(strong) ? ClaimSolveStatus::Verified
                                               : ClaimSolveStatus::Counterexample)) {
          std::cerr << "graph=" << graph << " grant=" << grant << " strong=" << strong << '\n';
          return 1;
        }
        if (result.status == ClaimSolveStatus::Counterexample) {
          (void)validate_counterexample(p, "F", limits, result, dense ? strings : ids);
          ++replays;
        }
      }
      ++models;
    }
  }
  std::cout << "fairness models=" << models << " weak=0 strong=0 replays=" << replays << '\n';
  return models == 4096 ? 0 : 1;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
