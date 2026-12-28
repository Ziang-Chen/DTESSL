#pragma once

#include "dtessl/solver.hpp"

#include <set>

namespace dtessl::internal {

struct ClaimDeclaration;

struct ReductionPlan {
  bool requested{false};
  std::set<std::string> movers;
  std::vector<std::pair<std::string, std::string>> swaps;
};

ReductionPlan plan_reductions(const Program::Impl& program, const ClaimDeclaration& claim,
                              const SolverLimits& limits);

}  // namespace dtessl::internal
