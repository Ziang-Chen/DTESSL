#include "runtime_internal.hpp"
#include "internal_ast.hpp"
#include "trace_semantics.hpp"

#include <algorithm>
#include <limits>

namespace dtessl {
using namespace internal;

namespace internal {

Injections procedure_inputs(const std::vector<OccurrenceInput>& inputs) {
  Injections result;
  result.reserve(inputs.size());
  for (const auto& input : inputs) {
    result.emplace_back(input.target_procedure, TransitionInput{input.symbol, input.fields});
  }
  return result;
}

std::set<std::string, std::less<>> replay_procedure_names(const TraceDeclaration& trace) {
  std::set<std::string, std::less<>> names;
  for (const auto& round : trace.replay) {
    for (const auto& injection : round) names.insert(injection.procedure);
  }
  return names;
}

namespace {

struct SliceVerificationResult {
  bool independent{false};
  std::optional<TraceArtifact> artifact;
  std::string detail;
};

SliceVerificationResult verify_independent_capture_slice(
    const Program& program,
    const std::vector<ParallelStepResult>& full_rounds,
    const CaptureSelection& selection,
    const std::map<std::string, std::string, std::less<>>& all_procedure_contexts) {
  SliceVerificationResult outcome;
  if (program.empty() || selection.occurrences.empty() ||
      selection.rounds.empty()) {
    outcome.detail = "capture selection contains no occurrences";
    return outcome;
  }

  struct SelectedRound {
    std::uint64_t round{0};
    std::vector<const StepResult*> steps;
    std::vector<OccurrenceInput> inputs;
  };
  std::vector<SelectedRound> selected_rounds;
  bool has_free = false;
  bool has_procedure = false;
  for (const ParallelStepResult& round : full_rounds) {
    if (!selection.rounds.contains(round.round)) continue;
    SelectedRound entry;
    entry.round = round.round;
    for (const StepResult& step : round.transitions) {
      if (!selection.occurrences.contains(step.id)) continue;
      entry.steps.push_back(&step);
      entry.inputs.push_back(step.input);
      if (step.input.target_procedure.empty()) has_free = true;
      else has_procedure = true;
    }
    if (!entry.steps.empty()) selected_rounds.push_back(std::move(entry));
  }
  if (selected_rounds.empty()) {
    outcome.detail = "capture selection matched no executable rounds";
    return outcome;
  }
  if (has_free && has_procedure) {
    outcome.detail =
        "capture slice mixes free Engine steps and procedure occurrences";
    return outcome;
  }

  const auto matches_original = [&](const StepResult& actual,
                                    const StepResult& original,
                                    std::string& mismatch) {
    if (actual.input != original.input) {
      mismatch = "input mismatch on occurrence " + original.id;
      return false;
    }
    if (actual.transition != original.transition) {
      mismatch = "route changed from " + original.transition + " to " +
                 actual.transition;
      return false;
    }
    if (actual.from_state != original.from_state ||
        actual.to_state != original.to_state) {
      mismatch = "control topology changed for " + original.transition;
      return false;
    }
    if (actual.optimization_scope != original.optimization_scope ||
        actual.optimized_score != original.optimized_score) {
      mismatch = "optimized_score changed for " + original.transition;
      return false;
    }
    if (actual.actions != original.actions) {
      mismatch = "ActionPlan changed for " + original.transition;
      return false;
    }
    for (const std::string& field : original.reads) {
      const auto orig_val = original.before_state.find(field);
      const auto act_val = actual.before_state.find(field);
      if ((orig_val == original.before_state.end()) !=
              (act_val == actual.before_state.end()) ||
          (orig_val != original.before_state.end() &&
           orig_val->second != act_val->second)) {
        mismatch = "read field '" + field + "' diverged before " +
                   original.transition;
        return false;
      }
    }
    for (const std::string& field : original.writes) {
      const auto orig_val = original.state.find(field);
      const auto act_val = actual.state.find(field);
      if ((orig_val == original.state.end()) !=
              (act_val == actual.state.end()) ||
          (orig_val != original.state.end() &&
           orig_val->second != act_val->second)) {
        mismatch = "written field '" + field + "' diverged after " +
                   original.transition;
        return false;
      }
    }
    return true;
  };

  TraceArtifact reduced;
  try {
    std::optional<Engine> engine;
    std::optional<RuntimeContext> runtime;
    if (has_free) {
      engine.emplace(program);
    } else {
      runtime.emplace(program);
      for (const std::string& procedure : selection.procedures) {
        const auto ctx = all_procedure_contexts.find(procedure);
        if (ctx != all_procedure_contexts.end()) {
          reduced.procedure_contexts.emplace(procedure, ctx->second);
        }
        runtime->start(procedure);
      }
    }
    for (const SelectedRound& entry : selected_rounds) {
      ParallelStepResult actual = engine
          ? engine->step_occurrences_at(entry.inputs, entry.round)
          : runtime->inject_at(procedure_inputs(entry.inputs), entry.round);
      if (actual.transitions.size() != entry.steps.size()) {
        outcome.detail = "round " + std::to_string(entry.round) +
                         " decision count changed under reduced replay";
        return outcome;
      }
      for (std::size_t idx = 0; idx < entry.steps.size(); ++idx) {
        std::string mismatch;
        if (!matches_original(actual.transitions[idx], *entry.steps[idx], mismatch)) {
          outcome.detail = "omitted inputs affect round " +
                           std::to_string(entry.round) + ": " + mismatch;
          return outcome;
        }
      }
      // matches_original checked identity and order of every input.
      reduced.rounds.push_back({entry.round, entry.inputs, std::move(actual)});
    }
  } catch (const Error& error) {
    outcome.detail =
        "omitted inputs required for slice admission: " + std::string(error.what());
    return outcome;
  }

  outcome.independent = true;
  outcome.artifact = std::move(reduced);
  outcome.detail =
      "selected causal closure replays independently without omitted inputs";
  return outcome;
}

}  // namespace

void verify_slice(const Program& program, TraceSnapshot& snapshot,
                  const CaptureSelection& selection) {
  auto check = verify_independent_capture_slice(
      program, snapshot.rounds, selection, snapshot.procedure_contexts);
  snapshot.independent_slice_replayable = check.independent;
  snapshot.reduced_trace_artifact = std::move(check.artifact);
  snapshot.slice_replay_detail = std::move(check.detail);
}

}  // namespace internal

TraceResult run_trace(const Program& program, const EventTrace& trace) {
  if (trace.rounds.size() > event_trace_round_limit) {
    throw Error("DTESSL EventTrace exceeds round limit");
  }
  Engine engine(program);
  TraceResult result;
  result.rounds.reserve(trace.rounds.size());
  for (const EventBatch& batch : trace.rounds) {
    if (batch.events.empty()) throw Error("DTESSL EventTrace contains an empty event batch");
    if (batch.events.size() > event_batch_size_limit) {
      throw Error("DTESSL EventTrace batch exceeds event limit");
    }
    result.rounds.push_back(engine.step_parallel(batch.events));
  }
  result.final_state_name = engine.current_state();
  result.final_state = engine.values();
  return result;
}

TraceResult replay_trace(const Program& program, const EventTrace& trace) {
  const TraceResult first = run_trace(program, trace);
  const TraceResult second = run_trace(program, trace);
  if (first != second) throw Error("DTESSL EventTrace replay diverged");
  return first;
}

TraceSnapshot replay_procedures(
    const Program& program, const std::vector<ProcedureArtifact>& artifacts,
    const std::vector<SearchExpectation>& expectations) {
  if (artifacts.empty()) throw Error("procedure replay needs at least one artifact");
  const auto execute = [&]() {
    RuntimeContext runtime(program);
    std::map<std::uint64_t,
             std::vector<std::pair<std::string, TransitionInput>>> rounds;
    std::set<std::string, std::less<>> names;
    for (const ProcedureArtifact& artifact : artifacts) {
      if (!names.insert(artifact.procedure).second) {
        throw Error("procedure replay repeats artifact '" + artifact.procedure + "'");
      }
      const auto declaration = program.implementation()->procedures.find(artifact.procedure);
      if (declaration == program.implementation()->procedures.end()) {
        throw Error("procedure replay references unknown procedure '" +
                    artifact.procedure + "'");
      }
      std::map<std::string, std::string, std::less<>> declared_states;
      for (const StateBinding& binding : declaration->second.initial_states) {
        declared_states.emplace(binding.context, binding.state);
      }
      if (artifact.initial_context != declaration->second.initial_context ||
          artifact.initial_states != declared_states) {
        throw Error("procedure artifact initial embedding does not match '" +
                    artifact.procedure + "'");
      }
      runtime.start(artifact.procedure);
      std::uint64_t previous = 0;
      for (const ProcedureInjection& injection : artifact.injections) {
        if (injection.round == 0U || injection.round < previous) {
          throw Error("procedure artifact injection rounds must not decrease");
        }
        previous = injection.round;
        rounds[injection.round].emplace_back(artifact.procedure, injection.transition);
      }
    }
    for (const auto& [round, contexts] : rounds) {
      static_cast<void>(runtime.inject_at(contexts, round));
    }
    TraceSnapshot result = runtime.snapshot("procedure-replay");
    for (const SearchExpectation& expected : expectations) {
      const auto round = std::find_if(
          result.rounds.begin(), result.rounds.end(), [&](const ParallelStepResult& item) {
            return item.round == expected.round;
          });
      const bool found = round != result.rounds.end() && std::any_of(
          round->transitions.begin(), round->transitions.end(),
          [&](const StepResult& step) {
            return step.procedure == expected.procedure &&
                   step.transition == expected.transition;
          });
      if (!found) {
        throw Error("search replay expectation did not match " + expected.procedure + "/" +
                    expected.transition + " at RoundId " +
                    std::to_string(expected.round));
      }
    }
    return result;
  };
  const TraceSnapshot first = execute();
  const TraceSnapshot second = execute();
  if (first != second) throw Error("procedure replay diverged");
  return first;
}

TraceSnapshot replay_trace_artifact(
    const Program& program, const TraceArtifact& artifact) {
  if (program.empty()) throw Error("cannot replay a trace artifact without a Program");
  if (artifact.rounds.empty()) throw Error("trace artifact has no rounds");
  const auto execute = [&]() {
    bool has_free = false;
    bool has_procedure = !artifact.procedure_contexts.empty();
    std::set<std::string, std::less<>> procedures;
    for (const auto& [procedure, context] : artifact.procedure_contexts) {
      const auto declaration =
          program.implementation()->procedures.find(procedure);
      if (declaration == program.implementation()->procedures.end()) {
        throw Error("trace artifact targets unknown procedure '" + procedure + "'");
      }
      if (declaration->second.initial_context != context) {
        throw Error("trace artifact procedure context does not match declaration");
      }
      procedures.insert(procedure);
    }
    std::uint64_t previous_round = 0U;
    for (const TraceArtifactRound& round : artifact.rounds) {
      if (round.round == 0U || round.round <= previous_round ||
          round.inputs.empty()) {
        throw Error("trace artifact RoundId sequence is invalid");
      }
      previous_round = round.round;
      if (round.expected.round != round.round ||
          round.inputs.size() != round.expected.transitions.size()) {
        throw Error("trace artifact input/decision cardinality differs");
      }
      for (std::size_t index = 0; index < round.inputs.size(); ++index) {
        if (round.expected.transitions[index].input != round.inputs[index]) {
          throw Error("trace artifact input disagrees with expected decision");
        }
      }
      for (const OccurrenceInput& input : round.inputs) {
        if (input.target_procedure.empty()) {
          has_free = true;
        } else {
          has_procedure = true;
          procedures.insert(input.target_procedure);
          const auto declaration =
              program.implementation()->procedures.find(input.target_procedure);
          if (declaration == program.implementation()->procedures.end()) {
            throw Error("trace artifact targets unknown procedure '" +
                        input.target_procedure + "'");
          }
          if (declaration->second.initial_context != input.target_context) {
            throw Error("trace artifact procedure context does not match declaration");
          }
          const auto artifact_context =
              artifact.procedure_contexts.find(input.target_procedure);
          if (artifact_context != artifact.procedure_contexts.end() &&
              artifact_context->second != input.target_context) {
            throw Error("trace artifact input disagrees with procedure context table");
          }
          if (input.kind != OccurrenceInputKind::Transition) {
            throw Error("procedure trace artifact requires exact TransitionId inputs");
          }
        }
      }
    }
    if (has_free && has_procedure) {
      throw Error("trace artifact cannot mix a free Engine and procedure instances");
    }

    const auto verify_round = [](const ParallelStepResult& actual,
                                 const TraceArtifactRound& expected) {
      if (actual != expected.expected) {
        throw Error("trace artifact replay derived a different logical result at RoundId " +
                    std::to_string(expected.round));
      }
    };

    if (has_free) {
      Engine engine(program);
      TraceSnapshot result;
      result.name = "trace-artifact-replay";
      result.mode = TraceCaptureMode::Closed;
      result.closed = true;
      result.replayable = true;
      result.independent_slice_replayable = true;
      result.slice_replay_detail = "verified trace artifact replay";
      result.trace_artifact = artifact;
      result.reduced_trace_artifact = artifact;
      for (const TraceArtifactRound& round : artifact.rounds) {
        ParallelStepResult actual = engine.step_occurrences_at(
            round.inputs, round.round);
        verify_round(actual, round);
        result.rounds.push_back(std::move(actual));
      }
      result.final_state = engine.values();
      return result;
    }

    RuntimeContext runtime(program);
    for (const std::string& procedure : procedures) runtime.start(procedure);
    for (const TraceArtifactRound& round : artifact.rounds) {
      const auto actual = runtime.inject_at(procedure_inputs(round.inputs), round.round);
      verify_round(actual, round);
    }
    TraceSnapshot result = runtime.snapshot("trace-artifact-replay");
    result.trace_artifact = artifact;
    result.reduced_trace_artifact = artifact;
    result.replayable = true;
    result.independent_slice_replayable = true;
    result.slice_replay_detail = "verified trace artifact replay";
    return result;
  };
  const TraceSnapshot first = execute();
  const TraceSnapshot second = execute();
  if (first != second) throw Error("trace artifact replay diverged");
  return first;
}

std::vector<std::string> declared_traces(const Program& program) {
  if (program.empty()) throw Error("cannot inspect traces of an empty program");
  std::vector<std::string> result;
  for (const TraceDeclaration& trace : program.implementation()->traces) {
    result.push_back(trace.name);
  }
  return result;
}

std::vector<std::string> declared_procedures(const Program& program) {
  if (program.empty()) throw Error("cannot inspect procedures of an empty program");
  std::vector<std::string> result;
  for (const auto& [name, procedure] : program.implementation()->procedures) {
    static_cast<void>(procedure);
    result.push_back(name);
  }
  return result;
}

TraceSnapshot run_named_trace(const Program& program, std::string_view name) {
  if (program.empty()) throw Error("cannot run a trace from an empty program");
  const auto& traces = program.implementation()->traces;
  const auto found = std::find_if(traces.begin(), traces.end(),
                                  [&](const TraceDeclaration& trace) {
                                    return trace.name == name;
                                  });
  if (found == traces.end()) throw Error("unknown trace '" + std::string(name) + "'");
  if (found->replay.empty()) {
    throw Error("trace '" + std::string(name) +
                "' has no replay section; inspect its native Engine capture instead");
  }
  if (found->replay.size() > event_trace_round_limit) {
    throw Error("DTESSL replay exceeds round limit");
  }
  auto procedures = replay_procedure_names(*found);
  procedures.insert(found->captured_procedures.begin(), found->captured_procedures.end());
  RuntimeContext execution(program);
  RuntimeContext replay(program);
  for (const auto& procedure : procedures) {
    execution.start(procedure);
    replay.start(procedure);
  }
  for (const auto& round : found->replay) {
    if (round.empty()) throw Error("DTESSL replay contains an empty event batch");
    if (round.size() > event_batch_size_limit) throw Error("DTESSL replay batch exceeds event limit");
    Injections inputs;
    inputs.reserve(round.size());
    for (const ReplayInjection& request : round) {
      inputs.emplace_back(request.procedure, request.input);
    }
    // Compare even rounds that will be hidden by the capture projection.
    const auto actual = execution.inject(inputs);
    if (actual != replay.inject(inputs)) throw Error("named replay diverged");
    std::set<std::pair<std::string, std::string>> selected;
    for (const auto& step : actual.transitions) selected.emplace(step.procedure, step.transition);
    for (const auto& request : round) {
      if (!request.expected_path.empty() &&
          !selected.contains({request.procedure, request.expected_path})) {
        throw Error("replay round " + std::to_string(actual.round) +
                    " selected a different transition path for procedure '" +
                    request.procedure + "'");
      }
    }
  }
  auto result = execution.snapshot(name);
  if (result != replay.snapshot(name)) throw Error("named replay diverged");
  if (found->capture_mode == TraceCaptureMode::Static) {
    result.root_context = found->root_context;
    result.mode = TraceCaptureMode::Static;
    verify_slice(program, result, select_capture_occurrences(result, result.rounds, true, true));
  }
  return result;
}

const ProcedureTraceFrame& captured_procedure_at(
    const TraceSnapshot& trace, std::string_view procedure,
    std::uint64_t round_id) {
  const auto found = trace.procedure_history.find(procedure);
  if (found == trace.procedure_history.end()) {
    throw Error("trace did not capture procedure '" + std::string(procedure) + "'");
  }
  const auto frame = std::lower_bound(
      found->second.begin(), found->second.end(), round_id,
      [](const ProcedureTraceFrame& item, std::uint64_t value) {
        return item.round < value;
      });
  if (frame == found->second.end() || frame->round != round_id) {
    throw Error("captured procedure has no frame at RoundId " +
                std::to_string(round_id));
  }
  return *frame;
}

const ParallelStepResult& captured_round_at(
    const TraceSnapshot& trace, std::uint64_t round_id) {
  const auto round = std::lower_bound(
      trace.rounds.begin(), trace.rounds.end(), round_id,
      [](const ParallelStepResult& item, std::uint64_t value) {
        return item.round < value;
      });
  if (round == trace.rounds.end() || round->round != round_id) {
    throw Error("trace has no captured RoundId " + std::to_string(round_id));
  }
  return *round;
}

}  // namespace dtessl
