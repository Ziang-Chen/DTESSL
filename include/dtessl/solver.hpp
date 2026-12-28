#pragma once

#include "dtessl/dtessl.hpp"
#include "dtessl/value_codec.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dtessl {

// One semantic embedding of a source-level StateSchema.  The implementation
// may store control and value slots densely, but that raw layout is not the
// semantic object exposed to exploration, monitoring, or export.
struct Embedding {
  // One selected control value per schema choice slot. Descendant selections
  // remain as typed latent/history slots when an ancestor alternative is not
  // active; structural matching verifies the ancestor chain explicitly.
  std::map<std::string, std::string, std::less<>> control_slots;
  std::map<std::string, Value, std::less<>> values;

  friend bool operator==(const Embedding&, const Embedding&) = default;
};

struct EmbeddingCodecLimits {
  std::size_t max_bytes{32U * 1024U * 1024U};
  std::size_t max_entries{1024U * 1024U};
  std::size_t max_name_bytes{1024U * 1024U};
  ValueCodecLimits value_limits{};
};

// DTESSL Embedding v1. Entries are strictly sorted, values reuse
// Canonical Value Format v1, and decoding rejects alternate encodings.
[[nodiscard]] std::vector<std::uint8_t> encode_embedding(
    const Embedding& embedding, EmbeddingCodecLimits limits = {});
[[nodiscard]] Embedding decode_embedding(
    std::span<const std::uint8_t> bytes,
    EmbeddingCodecLimits limits = {});
[[nodiscard]] std::string embedding_digest(
    const Embedding& embedding, EmbeddingCodecLimits limits = {});
[[nodiscard]] EmbeddingDelta diff_embedding(const Embedding& before,
                                             const Embedding& after);
[[nodiscard]] Embedding apply_embedding_delta(const Embedding& before,
                                               const EmbeddingDelta& delta);

enum class RawSlotKind { Control, Value };

struct RawKeySlot {
  RawSlotKind kind{RawSlotKind::Control};
  std::string semantic_path;
  std::size_t offset{0};

  friend bool operator==(const RawKeySlot&, const RawKeySlot&) = default;
};

// Lowering layout from a semantic StateSchema/Embedding path to an offset in
// the implementation's raw embedding vector.  It describes representation;
// it is not an Embedding identity, digest, or search node key.
class RawKeyMap {
 public:
  [[nodiscard]] std::size_t add(RawSlotKind kind, std::string semantic_path);
  [[nodiscard]] std::optional<std::size_t> offset_of(
      RawSlotKind kind, std::string_view semantic_path) const;
  [[nodiscard]] const std::vector<RawKeySlot>& slots() const noexcept {
    return slots_;
  }
  [[nodiscard]] std::size_t size() const noexcept { return slots_.size(); }

 private:
  std::vector<RawKeySlot> slots_;
  std::map<std::pair<RawSlotKind, std::string>, std::size_t> offsets_;
};

struct EmbeddingRecord {
  std::string digest;
  std::vector<std::uint8_t> raw_key;
  Embedding embedding;
  // This is one discovery/witness predecessor, not the topology of the
  // reachable graph. Back-edges and joins are stored by the Solver separately.
  std::optional<std::size_t> witness_parent;
  std::string transition;
  EmbeddingDelta witness_delta;
  std::size_t depth{0};
};

// Exact content-addressed deduplication scoped to one Solver search.
class EmbeddingStore {
 public:
  struct InsertResult {
    std::size_t index{0};
    bool inserted{false};
  };

  [[nodiscard]] InsertResult insert(Embedding embedding,
                                    std::optional<std::size_t> witness_parent = {},
                                    std::string transition = {},
                                    EmbeddingDelta witness_delta = {});
  [[nodiscard]] const EmbeddingRecord& at(std::size_t index) const;
  [[nodiscard]] std::optional<std::size_t> find(const Embedding& embedding) const;
  [[nodiscard]] std::vector<std::size_t> path_to(std::size_t index) const;
  [[nodiscard]] std::size_t size() const noexcept { return nodes_.size(); }

 private:
  std::vector<EmbeddingRecord> nodes_;
  // Exact canonical raw bytes -> node offset. This is deliberately not named
  // RawKeyMap: RawKeyMap is the schema-to-vector layout above.
  std::map<std::vector<std::uint8_t>, std::size_t> raw_content_index_;
};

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

struct SolverLimits {
  std::size_t max_embeddings{100000};
  std::size_t max_depth{1000};
  SolverExplorationProfile profile{SolverExplorationProfile::SingleTransition};
  // 0 selects the profile default: 1 for single-input profiles, 2 for
  // atomic-bag profiles.
  std::size_t max_batch_size{0};
  // Upper bound on multiset round candidates probed per base Embedding.
  std::size_t max_round_candidates{4096};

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
