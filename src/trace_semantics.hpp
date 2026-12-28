#pragma once

#include "environment.hpp"

#include <span>

namespace dtessl::internal {

struct ClaimDeclaration;

// Occurrence-owned capture selection (capture_semantics.cpp)
struct CaptureSelection {
  std::set<std::string, std::less<>> occurrences;
  std::set<std::string, std::less<>> procedures;
  std::set<std::uint64_t> rounds;
  std::vector<CaptureInterval> intervals;
};

void capture_engine_round(TraceSnapshot& trace, const ParallelStepResult& result,
                          const std::map<std::string, std::string, std::less<>>& active_states,
                          std::string_view procedure);
bool capture_relation_matches(const TraceSnapshot& trace,
                              const StepResult& step,
                              std::string_view procedure);
CaptureSelection select_capture_occurrences(
    const TraceSnapshot& seeds, const std::vector<ParallelStepResult>& rounds,
    bool include_causal_predecessors, bool stream_closed);
void project_procedure_capture(TraceSnapshot& snapshot, const CaptureSelection& selection);

// Finite-trace temporal evaluation (trace_semantics.cpp)
struct TemporalFrame {
  const std::map<std::string, Value, std::less<>>* state;
  std::uint64_t round;
};

using TemporalMemoKey = std::pair<const TemporalExpr*, std::size_t>;

bool evaluate_temporal(const TemporalExprPtr& expression,
                       const std::vector<TemporalFrame>& frames,
                       std::size_t position,
                       std::map<TemporalMemoKey, bool>& memo);
std::uint64_t temporal_witness_round(const TemporalExprPtr& expression,
                                     const std::vector<TemporalFrame>& frames,
                                     bool property_value,
                                     std::map<TemporalMemoKey, bool>& memo);

// Incremental ClaimMonitor compilation and transition (monitor_semantics.cpp)
enum class MonitorGoal {
  Point,
  Always,
  Eventually,
  Until,
  Within,
  WeakUntil,
  CountAtMost,
};

enum class MonitorPhase : std::uint8_t { Waiting, Satisfied, Violated };

struct ClaimMonitorState {
  MonitorPhase phase{MonitorPhase::Waiting};
  std::uint64_t counter{0};
  std::vector<std::uint8_t> since_values;

  friend bool operator==(const ClaimMonitorState&,
                         const ClaimMonitorState&) = default;
};

struct ClaimMonitorSpec {
  MonitorGoal goal{MonitorGoal::Point};
  TemporalExprPtr left;
  TemporalExprPtr right;
  std::uint64_t bound{0};
  std::string counted_transition;
  std::map<const TemporalExpr*, std::size_t> since_slots;
};

std::optional<ClaimMonitorSpec> compile_property_monitor(
    const TemporalExprPtr& source);
ClaimMonitorSpec compile_count_monitor(std::string transition,
                                       std::uint64_t bound);
std::optional<ClaimMonitorSpec> compile_claim_monitor(
    const ClaimDeclaration& claim);
bool transition_matches(std::string_view selected, std::string_view expected);
ClaimMonitorState advance_monitor_round(
    const ClaimMonitorSpec& spec, const ClaimMonitorState& previous,
    const Engine& engine, std::span<const std::string> transitions);
ClaimMonitorState advance_monitor(const ClaimMonitorSpec& spec,
                                  const ClaimMonitorState& previous,
                                  const Engine& engine,
                                  std::string_view transition = {});
std::string monitor_key(const ClaimMonitorState& state);
bool needs_acceptance_cycle(MonitorGoal goal);
bool terminal_satisfaction(MonitorGoal goal);

}  // namespace dtessl::internal
