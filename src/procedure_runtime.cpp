#include "runtime_internal.hpp"
#include "internal_ast.hpp"
#include "trace_semantics.hpp"

#include <algorithm>
#include <limits>

namespace dtessl {
using namespace internal;

namespace internal {

TraceSnapshot capture_seeds(const TraceDeclaration& declaration) {
  TraceSnapshot result;
  result.name = declaration.name;
  result.root_context = declaration.root_context;
  result.mode = declaration.capture_mode;
  for (const StateBinding& binding : declaration.capture) {
    result.captured_contexts.insert(binding.context);
    result.captured_states.emplace(binding.context, binding.state);
  }
  result.captured_paths = declaration.paths;
  result.captured_procedures = declaration.captured_procedures;
  result.temporal_rule = declaration.temporal_rule;
  return result;
}

}  // namespace internal

namespace {

TraceArtifact make_trace_artifact(
    const std::vector<ParallelStepResult>& rounds,
    std::uint64_t last_round,
    std::map<std::string, std::string, std::less<>> procedure_contexts = {}) {
  TraceArtifact artifact;
  artifact.procedure_contexts = std::move(procedure_contexts);
  for (const ParallelStepResult& round : rounds) {
    if (round.round > last_round) break;
    TraceArtifactRound saved;
    saved.round = round.round;
    for (const StepResult& step : round.transitions) {
      saved.inputs.push_back(step.input);
    }
    saved.expected = round;
    if (!saved.inputs.empty()) artifact.rounds.push_back(std::move(saved));
  }
  return artifact;
}

CaptureSelection filter_capture(const Program& program, TraceSnapshot& snapshot) {
  const bool closed_mode = snapshot.mode == TraceCaptureMode::Closed;
  auto selection = select_capture_occurrences(
      snapshot, snapshot.rounds, closed_mode, snapshot.closed);
  snapshot.temporal_intervals = std::move(selection.intervals);
  snapshot.captured_procedures = selection.procedures;
  // Replay needs the original prefix, including unselected occurrences.
  if (closed_mode && !selection.rounds.empty()) {
    snapshot.trace_artifact = make_trace_artifact(
        snapshot.rounds, *selection.rounds.rbegin(), snapshot.procedure_contexts);
    snapshot.replayable = snapshot.closed && !snapshot.trace_artifact->rounds.empty();
    if (snapshot.closed) verify_slice(program, snapshot, selection);
  }
  for (auto& round : snapshot.rounds) {
    std::erase_if(round.transitions, [&](const StepResult& step) {
      return !selection.occurrences.contains(step.id);
    });
  }
  std::erase_if(snapshot.rounds, [](const auto& round) { return round.transitions.empty(); });
  return selection;
}

}  // namespace

struct RuntimeContext::Impl {
  explicit Impl(Program source) : program(std::move(source)) {}

  Program program;
  std::uint64_t round{0};
  struct Instance {
    Engine engine;
    ProcedureArtifact artifact;
    std::uint64_t revision{0};
    std::vector<ProcedureTraceFrame> history;
  };
  std::map<std::string, Instance, std::less<>> instances;
  std::vector<ParallelStepResult> rounds;
};

RuntimeContext::RuntimeContext(Program program)
    : impl_(std::make_unique<Impl>(std::move(program))) {
  if (impl_->program.empty()) throw Error("cannot construct an empty RuntimeContext");
}

RuntimeContext::~RuntimeContext() = default;
RuntimeContext::RuntimeContext(RuntimeContext&&) noexcept = default;
RuntimeContext& RuntimeContext::operator=(RuntimeContext&&) noexcept = default;

void RuntimeContext::start(std::string_view procedure_name) {
  const std::string name(procedure_name);
  if (impl_->instances.contains(name)) {
    throw Error("procedure '" + name + "' is already started");
  }
  const auto declaration = impl_->program.implementation()->procedures.find(name);
  if (declaration == impl_->program.implementation()->procedures.end()) {
    throw Error("unknown procedure '" + name + "'");
  }
  Engine engine = Engine::from_procedure(impl_->program, name);
  // Capture is performed over aggregate rounds. Retaining each private
  // Engine's traces would copy its entire history on every admission attempt.
  engine.captured_traces_.clear();
  ProcedureArtifact artifact;
  artifact.procedure = name;
  artifact.initial_context = declaration->second.initial_context;
  for (const StateBinding& binding : declaration->second.initial_states) {
    artifact.initial_states.emplace(binding.context, binding.state);
  }
  impl_->instances.emplace(
      name, Impl::Instance{std::move(engine), std::move(artifact), 0, {}});
}

ParallelStepResult RuntimeContext::inject(
    const std::vector<std::pair<std::string, TransitionInput>>& transitions) {
  if (impl_->round == std::numeric_limits<std::uint64_t>::max()) {
    throw Error("RuntimeContext round overflow");
  }
  return inject_at(transitions, impl_->round + 1U);
}

ParallelStepResult RuntimeContext::inject_at(
    const std::vector<std::pair<std::string, TransitionInput>>& transitions,
    std::uint64_t round_id) {
  if (transitions.empty()) throw Error("a RuntimeContext round needs an injected transition");
  if (transitions.size() > event_batch_size_limit) {
    throw Error("RuntimeContext round exceeds transition limit");
  }
  if (round_id == 0U || round_id <= impl_->round) {
    throw Error("RuntimeContext RoundId must advance monotonically");
  }
  std::map<std::string, std::vector<TransitionInput>, std::less<>> grouped;
  for (const auto& [procedure, transition] : transitions) {
    if (!impl_->instances.contains(procedure)) {
      throw Error("procedure '" + procedure + "' is not started");
    }
    grouped[procedure].push_back(transition);
  }
  for (auto& [procedure, pending] : grouped) {
    static_cast<void>(procedure);
    std::stable_sort(pending.begin(), pending.end(), transition_input_less);
  }

  ParallelStepResult aggregate;
  aggregate.round = round_id;
  std::map<std::string, Engine, std::less<>> candidates;
  for (const auto& [procedure, pending] : grouped) {
    const auto& instance = impl_->instances.at(procedure);
    auto candidate = candidates.emplace(procedure, instance.engine).first;
    ParallelStepResult local = candidate->second.step_transitions_at(pending, round_id);
    const std::uint64_t revision = instance.revision + 1U;
    for (StepResult& step : local.transitions) {
      step.procedure = procedure;
      step.procedure_revision = revision;
      step.id = procedure + "/" + step.id;
      std::set<std::string, std::less<>> predecessors;
      for (const std::string& predecessor : step.causal_predecessors) {
        predecessors.insert(procedure + "/" + predecessor);
      }
      step.causal_predecessors = std::move(predecessors);
      aggregate.transitions.push_back(std::move(step));
    }
  }
  for (auto& [procedure, candidate] : candidates) {
    auto& instance = impl_->instances.at(procedure);
    instance.engine = std::move(candidate);
    ++instance.revision;
  }
  std::sort(aggregate.transitions.begin(), aggregate.transitions.end(),
            [](const StepResult& left, const StepResult& right) {
              return std::tie(left.procedure, left.transition, left.id) <
                     std::tie(right.procedure, right.transition, right.id);
            });
  const bool single = impl_->instances.size() == 1U;
  for (auto& [procedure, instance] : impl_->instances) {
    const auto& engine = instance.engine;
    for (const auto& [field, value] : engine.values()) {
      aggregate.state.emplace(procedure + "." + field, value);
      if (single) aggregate.state.emplace(field, value);
    }
    if (auto pending = grouped.find(procedure); pending != grouped.end()) {
      for (auto& transition : pending->second) {
        instance.artifact.injections.push_back({round_id, std::move(transition)});
      }
    }
    ProcedureTraceFrame frame;
    frame.round = round_id;
    frame.procedure_revision = instance.revision;
    frame.context = engine.initial_context();
    frame.active_states = engine.current_states();
    frame.state = engine.values();
    frame.before_active_states = frame.active_states;
    frame.before_state = frame.state;
    for (const StepResult& step : aggregate.transitions) {
      if (step.procedure == procedure) {
        if (frame.inputs.empty()) {
          frame.before_active_states = step.before_active_states;
          frame.before_state = step.before_state;
        }
        frame.transitions.push_back(step.transition);
        frame.inputs.push_back(step.input);
      }
    }
    instance.history.push_back(std::move(frame));
  }
  impl_->round = round_id;
  impl_->rounds.push_back(aggregate);
  return aggregate;
}

std::uint64_t RuntimeContext::current_round() const noexcept { return impl_->round; }

ProcedureArtifact RuntimeContext::artifact(std::string_view procedure) const {
  const auto found = impl_->instances.find(procedure);
  if (found == impl_->instances.end()) {
    throw Error("procedure '" + std::string(procedure) + "' is not started");
  }
  return found->second.artifact;
}

TraceSnapshot RuntimeContext::snapshot(std::string_view name) const {
  const auto& traces = impl_->program.implementation()->traces;
  const auto declaration = std::find_if(traces.begin(), traces.end(),
      [&](const TraceDeclaration& trace) { return trace.name == name; });
  const bool filtered = declaration != traces.end() &&
                        declaration->capture_mode != TraceCaptureMode::Static;
  TraceSnapshot result;
  if (filtered) {
    result = capture_seeds(*declaration);
  } else {
    result.name = std::string(name);
    result.mode = TraceCaptureMode::Closed;
  }
  result.closed = true;
  result.rounds = impl_->rounds;
  for (const auto& [procedure, instance] : impl_->instances) {
    result.procedure_contexts.emplace(procedure, instance.engine.initial_context());
  }
  if (!filtered) {
    for (const auto& [procedure, instance] : impl_->instances) {
      result.captured_procedures.insert(procedure);
      result.procedure_states.emplace(procedure, instance.engine.values());
      result.procedure_artifacts.emplace(procedure, instance.artifact);
      if (!instance.history.empty()) result.procedure_history.emplace(procedure, instance.history);
    }
    if (!result.rounds.empty()) {
      result.final_state = result.rounds.back().state;
      result.trace_artifact = make_trace_artifact(
          result.rounds, result.rounds.back().round, result.procedure_contexts);
      result.reduced_trace_artifact = result.trace_artifact;
      result.replayable = !result.trace_artifact->rounds.empty();
      result.independent_slice_replayable = result.replayable;
      result.slice_replay_detail = "complete runtime history replays independently";
    }
    return result;
  }

  const auto selection = filter_capture(impl_->program, result);
  // Only materialize selected frames. Artifacts need the entire input prefix,
  // while projected views must not copy replay history into the snapshot.
  for (const auto& procedure : selection.procedures) {
    const auto& instance = impl_->instances.at(procedure);
    const auto last_round = *selection.rounds.rbegin();
    const auto last = std::lower_bound(
        instance.history.begin(), instance.history.end(), last_round,
        [](const auto& frame, auto id) { return frame.round < id; });
    if (last == instance.history.end() || last->round != last_round) {
      throw Error("missing procedure frame at last selected RoundId");
    }
    result.procedure_states.emplace(procedure, last->state);
    if (result.mode == TraceCaptureMode::Projected) continue;
    auto& frames = result.procedure_history[procedure];
    for (const auto& frame : instance.history) {
      if (frame.round > last_round) break;
      if (selection.rounds.contains(frame.round)) frames.push_back(frame);
    }
    const auto& source = instance.artifact;
    auto& artifact = result.procedure_artifacts[procedure];
    artifact.procedure = source.procedure;
    artifact.initial_context = source.initial_context;
    artifact.initial_states = source.initial_states;
    for (const auto& injection : source.injections) {
      if (injection.round > last_round) break;
      artifact.injections.push_back(injection);
    }
  }
  project_procedure_capture(result, selection);
  return result;
}

TraceSnapshot Engine::captured_trace(std::string_view name, bool close) const {
  const auto found = captured_traces_.find(name);
  if (found == captured_traces_.end()) {
    throw Error("unknown dynamic trace '" + std::string(name) + "'");
  }
  TraceSnapshot result = found->second;
  result.closed = close;
  filter_capture(program_, result);
  if (!result.rounds.empty()) result.final_state = result.rounds.back().state;
  else result.final_state.clear();
  return result;
}

}  // namespace dtessl
