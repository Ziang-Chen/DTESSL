#pragma once

#include "dtessl/embedding.hpp"

#include <set>
#include <utility>

namespace dtessl {

enum class SolverExplorationProfile {
  // Explicit named single TransitionId input per edge (default).
  SingleTransition,
  // Open Event dispatch per edge: transition families sharing an Event compete
  // through ordinary runtime dispatch.
  OpenEvent,
  // Bounded simultaneous atomic round bags (1..max_batch_size) of named
  // TransitionInputs evaluated against one shared before-snapshot.
  AtomicTransitionBag,
  // Bounded simultaneous atomic round bags (1..max_batch_size) of open Events
  // evaluated against one shared before-snapshot.
  AtomicEventBag,
};

// Footprints are for explicitly named single-transition scheduling.
// A barrier is dependent with everything, even when the listed keys differ.
struct TransitionDependencies {
  std::string family;
  std::string path;
  std::set<std::string> reads, writes;
  std::set<std::string> barriers;
  [[nodiscard]] bool conflicts_with(const TransitionDependencies& other) const;
};

[[nodiscard]] std::vector<TransitionDependencies> transition_dependencies(const Program& program);

struct SolverLimits {
  std::size_t max_embeddings{100000};
  std::size_t max_depth{1000};
  SolverExplorationProfile profile{SolverExplorationProfile::SingleTransition};
  // 0 selects the profile default: 1 for single-input profiles, 2 for
  // atomic-bag profiles.
  std::size_t max_batch_size{0};
  // Upper bound on multiset round candidates probed per base Embedding.
  std::size_t max_round_candidates{4096};

  // Fairness applies only to infinite paths. Names identify transition
  // families, including all their routes, inputs and admitted batch members.
  std::vector<std::string> weak_fair{};
  std::vector<std::string> strong_fair{};

  // Opt-in reductions. Disjoint field pairs form one simultaneous
  // permutation. The solver checks the transition system and property.
  bool partial_order_reduction{false};
  bool dynamic_partial_order_reduction{false};
  std::size_t max_dpor_probes{16384};
  std::vector<std::pair<std::string, std::string>> symmetry{};

  // Each row names one instance. All rows have the same layout.
  std::vector<std::vector<std::string>> symmetry_group{};

  friend bool operator==(const SolverLimits&, const SolverLimits&) = default;
};

enum class ClaimSolveStatus {
  Counterexample,
  Verified,
  BoundedVerified,
  Inconclusive,
};

struct CounterexampleFrame {
  std::size_t depth{0};
  std::string embedding_digest;
  std::string transition;
  std::vector<std::string> transitions;
  std::vector<OccurrenceInput> inputs;
  EmbeddingDelta delta;
  Embedding embedding;
};

enum class CounterexampleKind { None, Finite, Deadlock, Lasso };

struct SolverCoverage {
  // Completeness of the alphabet and candidate enumeration for expansions
  // actually attempted. Neither field on its own establishes graph closure.
  bool input_domain_complete{false};
  bool candidate_enumeration_complete{false};
  bool depth_limited{false};
  bool embedding_limited{false};
  bool candidate_limited{false};

  [[nodiscard]] bool truncated() const noexcept {
    return depth_limited || embedding_limited || candidate_limited;
  }
};

struct ClaimSolveResult {
  std::string claim;
  ClaimSolveStatus status{ClaimSolveStatus::Inconclusive};
  SolverExplorationProfile profile{SolverExplorationProfile::SingleTransition};
  std::size_t effective_max_batch_size{1};
  std::size_t explored_embeddings{0};
  std::size_t explored_edges{0};
  // Product nodes are (Embedding, ClaimMonitorState).  This can exceed
  // explored_embeddings for history-sensitive `since`, bounded `within`, and
  // counting monitors without duplicating the base EmbeddingExpand node.
  std::size_t explored_product_states{0};
  // Exactly one executable Engine snapshot is retained per unique base
  // Embedding. Product nodes reference these snapshots and never own copies.
  std::size_t executable_embedding_snapshots{0};
  std::size_t claim_monitor_states{0};
  std::size_t cached_embedding_hits{0};
  std::size_t max_depth_reached{0};
  std::vector<CounterexampleFrame> counterexample;
  std::string detail;
  SolverLimits limits;
  SolverCoverage coverage;
  std::string source_digest;
  std::string solver_version;
  CounterexampleKind witness_kind{CounterexampleKind::None};
  // Either the Claim name or the triggered route's .ensure property.
  std::string violated_property;
  // Index of the first frame on the loop. The last frame closes the loop.
  std::optional<std::size_t> loop_start;
  std::size_t por_pruned_edges{0};
  std::size_t dpor_pruned_edges{0};
  std::size_t dpor_probes{0};
  std::size_t dpor_backtracks{0};
  std::size_t dpor_fallbacks{0};
  std::size_t symmetry_pruned_edges{0};
};

// High-performance semantic layer between the typed frontend and execution or
// exploration backends. It searches enabled transitions over Embeddings;
// it does not mutate source-level state declarations or perform ActionPlans.
class Solver {
 public:
  explicit Solver(Program program,
                  SolverEncoding encoding = SolverEncoding::DenseIds);

  [[nodiscard]] Embedding initial_embedding() const;
  [[nodiscard]] const RawKeyMap& raw_key_map() const;
  [[nodiscard]] ClaimSolveResult verify_claim(
      std::string_view claim, SolverLimits limits = {}) const;
  [[nodiscard]] std::size_t cached_base_embeddings() const noexcept;

 private:
  struct Cache;
  Program program_;
  SolverEncoding encoding_{SolverEncoding::DenseIds};
  mutable std::shared_ptr<Cache> cache_;
};

[[nodiscard]] std::string_view claim_solve_status_name(
    ClaimSolveStatus status) noexcept;
[[nodiscard]] std::string_view solver_exploration_profile_name(
    SolverExplorationProfile profile) noexcept;
[[nodiscard]] std::string_view counterexample_kind_name(CounterexampleKind kind) noexcept;

// Bind untrusted results to an independently supplied query. A fresh Engine
// replays the witness and fresh monitors must establish the named violation.
// Throws Error on any discrepancy. No Solver graph or cached verdict is used.
[[nodiscard]] TraceResult validate_counterexample(
    const Program& program, std::string_view expected_claim,
    const SolverLimits& expected_limits, const ClaimSolveResult& result,
    SolverEncoding encoding = SolverEncoding::DenseIds);
// Convenience overload for callers who trust the result's query identity.
[[nodiscard]] TraceResult validate_counterexample(
    const Program& program, const ClaimSolveResult& result,
    SolverEncoding encoding = SolverEncoding::DenseIds);
// Existing replay callers receive the same semantic checks.
[[nodiscard]] TraceResult replay_counterexample(
    const Program& program, const ClaimSolveResult& result,
    SolverEncoding encoding = SolverEncoding::DenseIds);

}  // namespace dtessl
