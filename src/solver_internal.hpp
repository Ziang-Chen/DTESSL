#pragma once

#include "dtessl/solver.hpp"
#include "trace_semantics.hpp"

namespace dtessl::internal {

// Search and replay share typed admission rules. Validation never reads a
// solver cache, visited set or product graph.
Embedding embedding_of(const Engine& engine);
std::string round_transition_summary(std::span<const std::string> transitions);
std::size_t resolve_effective_batch_size(const SolverLimits& limits);
Engine make_claim_initial_engine(const Program& program,
                                 const Program::Impl& impl,
                                 const ClaimDeclaration& claim,
                                 SolverEncoding encoding);
std::vector<OccurrenceInput> generate_single_candidate_inputs(
    const Program::Impl& program, const ClaimDeclaration& claim,
    const Engine& base_engine, SolverExplorationProfile profile,
    bool& parameterized_inputs);
bool terminal_state_exhausted(const Program::Impl& program, const ClaimDeclaration& claim,
                              const SolverLimits& limits, std::size_t batch_size,
                              const Engine& engine);

inline std::size_t fair_count(const SolverLimits& limits) {
  return limits.weak_fair.size() + limits.strong_fair.size();
}
inline bool has_fairness(const SolverLimits& limits) { return fair_count(limits) != 0; }
void validate_fairness(const Program::Impl& program, const ClaimDeclaration& claim,
                       const SolverLimits& limits);
void record_fair_actions(const SolverLimits& limits, std::span<const std::string> paths,
                         std::vector<bool>& mask);
std::vector<bool> fair_enabled_at(const Program::Impl& program,
                                  const ClaimDeclaration& claim,
                                  const SolverLimits& limits, const Engine& engine);

bool claim_uses_time(const Program::Impl& program, const ClaimDeclaration& claim);
struct TransitionObligationSpec {
  std::string trigger;
  PropertyUse use;
  ClaimMonitorSpec monitor;
};

struct ActiveObligation {
  bool active{false};
  ClaimMonitorState state;
};

std::optional<std::vector<TransitionObligationSpec>> compile_obligations(
    const Program::Impl& program);
std::string obligation_key(const std::vector<ActiveObligation>& obligations);
std::vector<ActiveObligation> advance_obligations(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& previous, const Engine& successor,
    std::span<const std::string> transitions);
std::optional<std::size_t> obligation_with_disposition(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& obligations,
    PropertyDisposition disposition);
bool requires_witness(MonitorGoal goal);
std::optional<std::size_t> pending_terminal_obligation(
    const std::vector<TransitionObligationSpec>& specs,
    const std::vector<ActiveObligation>& obligations);

}  // namespace dtessl::internal
