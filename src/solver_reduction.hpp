#pragma once

#include "dtessl/solver.hpp"

#include <set>

namespace dtessl::internal {

struct ClaimDeclaration;

std::vector<TransitionDependencies> analyze_dependencies(const Program::Impl& program);

struct ReductionPlan {
  bool requested{false};
  bool liveness{false};
  std::map<std::string, TransitionDependencies> dependencies;
  std::set<std::string> progress, invisible;
  std::set<std::string> movers;
  std::vector<std::vector<std::string>> instances;
  std::vector<std::string> fixed;
  [[nodiscard]] std::string orbit(const Embedding& embedding) const;
};

ReductionPlan plan_reductions(const Program::Impl& program, const ClaimDeclaration& claim,
                              const SolverLimits& limits);

}  // namespace dtessl::internal
