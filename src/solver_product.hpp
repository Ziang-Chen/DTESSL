#pragma once

#include "solver_internal.hpp"

namespace dtessl::internal {

struct ProductEdgeInfo {
  std::size_t target{0};
  std::string summary;
  std::vector<std::string> transitions;
  std::vector<OccurrenceInput> inputs;
  EmbeddingDelta delta;
};
struct ProductNode {
  std::size_t embedding{0};
  ClaimMonitorState monitor;
  std::vector<ActiveObligation> obligations;
  std::optional<std::size_t> parent;
  std::size_t incoming{0};
  std::size_t depth{0};
  std::vector<ProductEdgeInfo> edges;
  // Empty for unrestricted search or a state without complete admission.
  std::vector<bool> enabled{};
};

using ProductArc = std::pair<std::size_t, std::size_t>;  // source, outgoing index
std::vector<ProductArc> fair_cycle(const std::vector<ProductNode>& nodes,
                                   std::vector<bool> eligible,
                                   const SolverLimits& limits);

}  // namespace dtessl::internal
