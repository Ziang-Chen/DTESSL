#pragma once

#include "dtessl/solver.hpp"

namespace dtessl::internal {

struct ClaimDeclaration;
struct ReductionPlan;

struct CachedOutgoingEdge {
  std::size_t target_embedding{0};
  std::string summary;
  std::vector<std::string> transitions;
  std::vector<OccurrenceInput> inputs;
  EmbeddingDelta delta;
};

struct EnumerationStatus {
  bool parameterized_inputs{false};
  bool candidate_limited{false};
  std::optional<std::string> fatal_error;
};

struct ExpandedRoundStep {
  std::string summary;
  std::vector<std::string> transitions;
  std::vector<OccurrenceInput> inputs;
  EmbeddingDelta delta;
  Engine successor;
};

std::vector<ExpandedRoundStep> enumerate_rounds(
    const Program::Impl& program, const ClaimDeclaration& claim,
    SolverExplorationProfile profile, std::size_t effective_max_batch_size,
    std::size_t max_round_candidates, const Engine& base_engine,
    EnumerationStatus& expansion);

void reduce_dynamic(const Program::Impl& program, const ClaimDeclaration& claim,
                    const ReductionPlan& plan, std::vector<ExpandedRoundStep>& steps,
                    ClaimSolveResult& result);

struct CachedEmbeddingExpansion : EnumerationStatus {
  bool expanded{false};
  // An admitted edge may have been discarded for lack of storage.
  bool admitted_any{false};
  std::vector<CachedOutgoingEdge> edges;
};

struct BaseGraphCache {
  EmbeddingStore embeddings;
  std::vector<Engine> engines;
  std::vector<CachedEmbeddingExpansion> expansions;
};

void expand_base_embedding(const Program::Impl& program,
                           const ClaimDeclaration& claim,
                           SolverExplorationProfile profile,
                           std::size_t effective_max_batch_size,
                           std::size_t max_round_candidates,
                           BaseGraphCache& base_cache,
                           std::size_t embedding_index,
                           std::size_t max_base_embeddings,
                           const ReductionPlan& plan, ClaimSolveResult& result);

}  // namespace dtessl::internal
