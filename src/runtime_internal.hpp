#pragma once

#include "program_ast.hpp"

namespace dtessl::internal {

using RoundInput = std::pair<Event, std::string>;

// Borrow the immutable program and request for the duration of one step.
// Only the engine commits writes, after every candidate and merge has passed.
struct RouteChoice {
  const Transition& family;
  const TransitionRoute& route;
};

struct PreparedStep {
  RouteChoice choice;
  const RoundInput& request;
  std::map<std::string, Value, std::less<>> writes;
  ActionPlan actions;
  std::optional<Value> optimized_score;
};

struct RoundPreparation {
  const Program::Impl& program;
  const Engine& engine;
  const std::vector<StateId>& active_ids;
  std::string_view procedure;
  SolverEncoding encoding;
  std::uint64_t round_id;

  std::vector<PreparedStep> prepare(const std::vector<RoundInput>& inputs) const;

 private:
  std::vector<RouteChoice> enabled_routes(const RoundInput& input) const;
  PreparedStep propose(RouteChoice choice, const RoundInput& input) const;
  PreparedStep select(const RoundInput& input) const;
};

bool transition_input_less(const TransitionInput& left, const TransitionInput& right);

using Injections = std::vector<std::pair<std::string, TransitionInput>>;
Injections procedure_inputs(const std::vector<OccurrenceInput>& inputs);
TraceSnapshot capture_seeds(const TraceDeclaration& declaration);
std::set<std::string, std::less<>> replay_procedure_names(const TraceDeclaration& trace);

struct CaptureSelection;
void verify_slice(const Program& program, TraceSnapshot& snapshot,
                  const CaptureSelection& selection);

}  // namespace dtessl::internal
