#include "verification.hpp"

#include <algorithm>
#include <unordered_set>

namespace dtessl::internal {

namespace {

void verify_invariant_types(const Program::Impl& program) {
  for (const State& state : program.states) {
    TypeEnvironment state_types;
    for (const Field& field : state.fields) state_types.emplace(field.name, *field.type);
    for (const ExprPtr& invariant : state.invariants) {
      if (infer_type(invariant, state_types, {}, {}, program.types).kind != DataType::Kind::Bool) {
        throw Error("invariant in state '" + state.name + "' must be bool", invariant->line,
                    invariant->column);
      }
    }
  }
}

void verify_traces_and_claims(Program::Impl& program) {
  std::unordered_set<std::string> names;
  std::set<std::string, std::less<>> qualified_paths;
  for (const Transition& transition : program.transitions) {
    for (const auto& route : transition.routes) {
      if (!route.name.empty()) qualified_paths.insert(transition.path(route));
    }
  }
  const auto known_path = [&](const std::string& path) {
    return program.transition_index.contains(path) || qualified_paths.contains(path);
  };
  for (TraceDeclaration& trace : program.traces) {
    if (!names.insert(trace.name).second) {
      throw Error("duplicate trace '" + trace.name + "'", trace.line, trace.column);
    }
    for (StateBinding& binding : trace.capture) {
      const State& state = find_state(program, binding.state);
      if (binding.context != state.context) {
        throw Error("trace capture '" + binding.state + "' belongs to @" + state.context,
                    binding.line, binding.column);
      }
    }
    for (const std::string& path : trace.paths) {
      if (!known_path(path)) {
        throw Error("trace captures unknown transition path '" + path + "'",
                    trace.line, trace.column);
      }
    }
    for (const std::string& procedure : trace.captured_procedures) {
      if (!program.procedures.contains(procedure)) {
        throw Error("capture filter references unknown procedure '" + procedure + "'",
                    trace.line, trace.column);
      }
    }
    if (trace.temporal_rule) {
      if (trace.capture.empty() && trace.paths.empty() &&
          trace.captured_procedures.empty()) {
        throw Error("eventually capture requires a state, transition, or procedure seed",
                    trace.line, trace.column);
      }
      if (trace.temporal_rule->target_kind ==
          CaptureTemporalTargetKind::State) {
        const State& target = find_state(program, trace.temporal_rule->target);
        if (target.context != trace.temporal_rule->context) {
          throw Error("eventually target '" + trace.temporal_rule->target +
                          "' belongs to @" + target.context,
                      trace.line, trace.column);
        }
      } else {
        const std::string& target = trace.temporal_rule->target;
        if (!known_path(target)) {
          throw Error("eventually captures unknown transition path '" + target + "'",
                      trace.line, trace.column);
        }
      }
    }
    for (const auto& round : trace.replay) {
      for (const ReplayInjection& injection : round) {
        const std::string& procedure = injection.procedure;
        if (!program.procedures.contains(procedure)) {
          throw Error("replay references unknown procedure '" + procedure + "'",
                      trace.line, trace.column);
        }
      }
    }
  }
  names.clear();
  TypeEnvironment claim_types;
  const bool single_context = program.context_names.size() == 1U;
  for (const State& state : program.states) {
    for (const Field& field : state.fields) {
      const std::string key = state_key(state.context, field.name);
      const auto [found, inserted] = claim_types.emplace(key, *field.type);
      if (!inserted && found->second != *field.type) {
        throw Error("states in context @" + state.context +
                    " disagree on claim field type '" + field.name + "'");
      }
      if (single_context) claim_types.emplace(field.name, *field.type);
    }
  }
  for (const auto& [procedure, declaration] : program.procedures) {
    static_cast<void>(declaration);
    for (const State& state : program.states) {
      for (const Field& field : state.fields) {
        claim_types.emplace(procedure + "." + state_key(state.context, field.name),
                            *field.type);
        if (single_context) {
          claim_types.emplace(procedure + "." + field.name, *field.type);
        }
      }
    }
  }
  for (ClaimDeclaration& claim : program.claims) {
    if (!names.insert(claim.name).second) {
      throw Error("duplicate Claim '" + claim.name + "'", claim.line, claim.column);
    }
    const State* claimed_state = nullptr;
    if (claim.target_kind == ClaimDeclaration::TargetKind::Trace) {
      if (std::none_of(program.traces.begin(), program.traces.end(),
                       [&](const TraceDeclaration& trace) {
                         return trace.name == claim.target;
                       })) {
        throw Error("Claim references unknown trace '" + claim.target + "'",
                    claim.line, claim.column);
      }
    } else if (claim.target_kind == ClaimDeclaration::TargetKind::State) {
      claimed_state = &find_state(program, claim.target);
    } else if (claim.target_kind == ClaimDeclaration::TargetKind::Relation) {
      if (!program.relations.contains(claim.target)) {
        throw Error("Claim references unknown relation '" + claim.target + "'",
                    claim.line, claim.column);
      }
    } else if (!program.procedures.contains(claim.target)) {
      throw Error("Claim references unknown procedure '" + claim.target + "'",
                  claim.line, claim.column);
    }
    std::set<std::string, std::less<>> selected_contexts;
    for (const std::string& context : claim.contexts) {
      if (!program.context_index.contains(context)) {
        throw Error("Claim selects unknown context @" + context,
                    claim.line, claim.column);
      }
      if (!selected_contexts.insert(context).second) {
        throw Error("Claim selects context @" + context + " more than once",
                    claim.line, claim.column);
      }
    }
    if (claimed_state != nullptr && !claim.contexts.empty() &&
        !selected_contexts.contains(claimed_state->context)) {
      throw Error("state Claim scope omits @" + claimed_state->context,
                  claim.line, claim.column);
    }
    if (claim.target_kind == ClaimDeclaration::TargetKind::Procedure &&
        !claim.contexts.empty()) {
      std::set<std::string, std::less<>> procedure_contexts;
      for (const StateBinding& binding :
           program.procedures.at(claim.target).initial_states) {
        procedure_contexts.insert(binding.context);
      }
      for (const std::string& context : claim.contexts) {
        if (!procedure_contexts.contains(context)) {
          throw Error("procedure Claim scope @" + context +
                          " is not in its initial state combination",
                      claim.line, claim.column);
        }
      }
    }
    if (claim.count_at_most) {
      if (claim.target_kind == ClaimDeclaration::TargetKind::Relation) {
        throw Error("relation Claim requires a typed relation property, not transition count",
                    claim.line, claim.column);
      }
      if (!known_path(claim.transition)) {
        throw Error("Claim references unknown transition '" + claim.transition + "'",
                    claim.line, claim.column);
      }
    } else verify_temporal_expression(claim.property, claim_types, program.types);
  }
}

}  // namespace

// Parsing and language analysis use this same order, including initial values.
// Keep the function, relation and type registries active for every pass.
void verify_program(Program::Impl& program) {
  if (program.states.empty()) throw Error("program must define at least one state");
  FunctionScope function_scope(program.functions, &program.relations, &program.types);
  verify_relations_and_functions(program);
  const auto action_ports = verify_actions(program);
  index_states(program);
  verify_routes(program, action_ports);
  index_routes(program);
  verify_invariant_types(program);
  verify_traces_and_claims(program);
  for (const State& state : program.states) {
    if (state.initial) verify_invariants(state, initial_values(state), 0);
  }
}

}  // namespace dtessl::internal
