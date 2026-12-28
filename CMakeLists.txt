cmake_minimum_required(VERSION 3.20)

set(DTESSL_VERSION 0.4.14)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(dtessl VERSION ${DTESSL_VERSION} LANGUAGES CXX)
endif()

option(DTESSL_BUILD_TESTS "Build DTESSL tests" ON)

add_library(dtessl
  src/solver.cpp
  src/solver_dependencies.cpp
  src/solver_dpor.cpp
  src/solver_fairness.cpp
  src/solver_reduction.cpp
  src/program_index.cpp
  src/evaluator.cpp
  src/embedding.cpp
  src/backend.cpp)

# Group passes with similar dependencies. Keep the runtime, search and trace
# readers separate from the concrete type model so edits stay local.
set_target_properties(dtessl PROPERTIES UNITY_BUILD_MODE GROUP)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR AND NOT DEFINED CMAKE_UNITY_BUILD)
  set_property(TARGET dtessl PROPERTY UNITY_BUILD ON)
endif()
function(dtessl_group name)
  target_sources(dtessl PRIVATE ${ARGN})
  set_source_files_properties(${ARGN} PROPERTIES UNITY_GROUP "${name}")
endfunction()
# Keep the descriptor independent and schedule this longer compile with the groups.
dtessl_group(descriptor src/semantic_descriptor.cpp)
dtessl_group(engine src/runtime.cpp src/round_preparation.cpp)
dtessl_group(replay src/procedure_runtime.cpp src/trace_replay.cpp src/trace_claims.cpp)
dtessl_group(expansion src/solver_expansion.cpp src/solver_obligations.cpp src/counterexample.cpp)
dtessl_group(lexing src/frontend.cpp src/lexer.cpp src/parser.cpp src/language_service.cpp)
dtessl_group(syntax src/transition_parser.cpp src/trace_parser.cpp src/lowering.cpp)
dtessl_group(types src/type_system.cpp src/type_parser.cpp src/declaration_parser.cpp)
dtessl_group(expressions src/expression_parser.cpp src/state_parser.cpp)
dtessl_group(compact src/compact_parser.cpp src/compact_lowering.cpp)
dtessl_group(inference src/expression_types.cpp src/collection_types.cpp
             src/constructor_types.cpp src/relation_types.cpp)
dtessl_group(verification src/verifier.cpp src/dependency_analysis.cpp
             src/action_verifier.cpp src/route_verifier.cpp)
dtessl_group(collections src/relation_semantics.cpp src/collection_evaluator.cpp src/semantics.cpp)
dtessl_group(traces src/capture_semantics.cpp src/trace_semantics.cpp src/monitor_semantics.cpp)
dtessl_group(values src/value.cpp src/exact_numeric.cpp src/value_codec.cpp)
dtessl_group(actions src/expression_ast.cpp src/action_plan.cpp src/relation_algebra.cpp)

# Only passes that need Program::Impl include internal_ast.hpp.
#   type_parser       shared type syntax, domains and typed initial values
#   expression_ast    expression and temporal node construction
#   frontend          parse and language service entry points
#   lowering          schema, relation and capture expansion
#   compact_lowering  compact declarations and state axes
#   verifier          verification order, invariants, traces and claims
#   verification.hpp  private pass interfaces for typing, dependencies, actions,
#                     state/route indexing and route validation
#   evaluator         expression dispatch, name resolution and local bindings
#   collection_evaluator quantifiers, selection, counts and set operations
#   action_plan       action expansion and canonical dependency ordering
#   semantics         stable typed relations and Property dispositions
#   relation_semantics lazy comprehensions, membership and plan cache
#   relation_algebra  indexed joins, closure and relation properties
#   runtime           engine state, merge, invariant checks and round commit
#   round_preparation independent route indexes, guards and score selection
#   procedure_runtime procedure instances, injection and capture snapshots
#   trace_replay      artifact replay and independent slice verification
#   trace_claims      claim evaluation against captured and named traces
#   capture_semantics occurrence/causal/temporal capture selection
#   trace_semantics   finite trace interpretation
#   monitor_semantics incremental temporal automata
#   solver            product exploration and witness paths
#   solver_fairness   recurring components and fair lasso construction
#   solver_reduction  checked safety reductions for Boolean protocols
#   solver_expansion  finite inputs, round admission and base graph cache
#   solver_obligations time dependencies and transition monitors
#   counterexample    independent replay of finite, terminal and lasso witnesses
#   backend           feature/projection negotiation
configure_file(include/dtessl/version.hpp.in
               generated/dtessl/version.hpp
               @ONLY)
target_include_directories(dtessl PUBLIC
  include
  ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_compile_features(dtessl PUBLIC cxx_std_20)
set_target_properties(dtessl PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(dtessl PRIVATE /W4 /permissive-)
else()
  target_compile_options(dtessl PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
endif()

add_executable(dtessl_cli
  tools/dtessl.cpp
  tools/line_editor.cpp)
target_link_libraries(dtessl_cli PRIVATE dtessl)
set_target_properties(dtessl_cli PROPERTIES OUTPUT_NAME dtessl)
install(TARGETS dtessl_cli RUNTIME DESTINATION bin)

if(DTESSL_BUILD_TESTS)
  enable_testing()
  add_executable(dtessl_exhaustive tests/solver_exhaustive.cpp)
  target_link_libraries(dtessl_exhaustive PRIVATE dtessl)
  add_executable(dtessl_fairness tests/fairness_exhaustive.cpp)
  target_link_libraries(dtessl_fairness PRIVATE dtessl)
  foreach(encoding IN ITEMS dense reference)
    add_test(NAME dtessl.fairness_${encoding} COMMAND dtessl_fairness ${encoding})
    add_test(NAME dtessl.exhaustive_${encoding} COMMAND dtessl_exhaustive ${encoding})
  endforeach()
  add_executable(dtessl_model_tests tests/model_checking.cpp)
  target_link_libraries(dtessl_model_tests PRIVATE dtessl)
  foreach(suite IN ITEMS litmus fairness boundaries reductions combined group)
    add_test(NAME dtessl.model_${suite}
             COMMAND dtessl_model_tests "${CMAKE_CURRENT_SOURCE_DIR}/examples/weak_memory" ${suite})
  endforeach()
  add_executable(dtessl_solver_tests tests/solver_regression.cpp)
  target_link_libraries(dtessl_solver_tests PRIVATE dtessl)
  foreach(suite IN ITEMS boundaries witnesses budget branching_lasso)
    add_test(NAME dtessl.solver_${suite}
             COMMAND dtessl_solver_tests "${CMAKE_CURRENT_SOURCE_DIR}/examples/claims" ${suite})
  endforeach()
  add_executable(dtessl_parity_tests tests/entrypoint_parity.cpp)
  target_link_libraries(dtessl_parity_tests PRIVATE dtessl)
  foreach(suite IN ITEMS verification capture instances routes wildcard verification_order
                         lowering missing_relation inference_scopes type_syntax type_identity evaluation)
    add_test(NAME dtessl.parity_${suite} COMMAND dtessl_parity_tests ${suite})
  endforeach()
  add_executable(dtessl_tests tests/dtessl_test.cpp)
  target_link_libraries(dtessl_tests PRIVATE dtessl)
  add_test(NAME dtessl.minimum_language COMMAND dtessl_tests)
  add_test(NAME dtessl.select_final_minimum COMMAND dtessl_tests select)
  add_test(NAME dtessl.merge_final_domain COMMAND dtessl_tests merge)
  add_test(NAME dtessl.cli_parallel_replay
           COMMAND $<TARGET_FILE:dtessl_cli>
                   replay-batch
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/scheduler.dtessl
                   Submit task=task-1 worker=worker-a
                   --
                   Note text=same-round)
  set_tests_properties(dtessl.cli_parallel_replay PROPERTIES
                       PASS_REGULAR_EXPRESSION "replay ok")
  add_test(NAME dtessl.cli_features
           COMMAND $<TARGET_FILE:dtessl_cli>
                   features
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/scheduler.dtessl)
  set_tests_properties(dtessl.cli_features PROPERTIES
                       PASS_REGULAR_EXPRESSION "parallel-event-bag")
  add_test(NAME dtessl.cli_highlight
           COMMAND $<TARGET_FILE:dtessl_cli>
                   highlight
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/scheduler.dtessl)
  set_tests_properties(dtessl.cli_highlight PROPERTIES
                       PASS_REGULAR_EXPRESSION "keyword state")
  add_test(NAME dtessl.cli_algebraic_replay
           COMMAND $<TARGET_FILE:dtessl_cli>
                   replay
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/algebraic.dtessl
                   Open id=session-1 owner=alice)
  set_tests_properties(dtessl.cli_algebraic_replay PROPERTIES
                       PASS_REGULAR_EXPRESSION "Decision.Accepted")
  add_test(NAME dtessl.cli_exact_numeric_replay
           COMMAND $<TARGET_FILE:dtessl_cli>
                   replay
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/exact_numeric.dtessl
                   Add delta=2)
  set_tests_properties(dtessl.cli_exact_numeric_replay PROPERTIES
                       PASS_REGULAR_EXPRESSION "18446744073709551617")
  add_test(NAME dtessl.cli_relation_replay
           COMMAND $<TARGET_FILE:dtessl_cli>
                   replay
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/relations.dtessl
                   Run minimum=1)
  set_tests_properties(dtessl.cli_relation_replay PROPERTIES
                       PASS_REGULAR_EXPRESSION "paths = relation")
  add_test(NAME dtessl.typed_relation_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/typed_relations.dtessl)
  set_tests_properties(dtessl.typed_relation_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.typed_relation_lazy_algebra
           COMMAND $<TARGET_FILE:dtessl_cli>
                   run
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/typed_relations.dtessl
                   Tick)
  set_tests_properties(dtessl.typed_relation_lazy_algebra PROPERTIES
                       PASS_REGULAR_EXPRESSION "derived = relation.*ID<int>\\(a\\).*ID<int>\\(b\\)")
  add_test(NAME dtessl.compact_pattern_transition
           COMMAND $<TARGET_FILE:dtessl_cli>
                   run
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/compact_pattern_transition.dtessl
                   Step)
  set_tests_properties(dtessl.compact_pattern_transition PROPERTIES
                       PASS_REGULAR_EXPRESSION "compact_b.sub_state: 0 -> 1")
  add_test(NAME dtessl.unordered_nested_pattern_transition
           COMMAND $<TARGET_FILE:dtessl_cli>
                   run
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/compact_pattern_transition.dtessl
                   Scatter)
  set_tests_properties(dtessl.unordered_nested_pattern_transition PROPERTIES
                       PASS_REGULAR_EXPRESSION "compact_b.sub_state: 0 -> 2")
  add_test(NAME dtessl.relation_properties_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/relation_properties.dtessl)
  set_tests_properties(dtessl.relation_properties_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.relation_properties_run
           COMMAND $<TARGET_FILE:dtessl_cli>
                   run
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/relation_properties.dtessl
                   Tick)
  set_tests_properties(dtessl.relation_properties_run PROPERTIES
                       PASS_REGULAR_EXPRESSION "value valid: false -> true")
  add_test(NAME dtessl.relation_claim_verified
           COMMAND $<TARGET_FILE:dtessl_cli>
                   verify-claim
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/relation_properties.dtessl
                   ReachIsTransitive)
  set_tests_properties(dtessl.relation_claim_verified PROPERTIES
                       PASS_REGULAR_EXPRESSION "^verified claim=ReachIsTransitive")
  function(dtessl_verification_test name suite)
    add_test(NAME dtessl.${name}
             COMMAND ${CMAKE_COMMAND}
                     -DCLI=$<TARGET_FILE:dtessl_cli>
                     -DCLAIMS=${CMAKE_CURRENT_SOURCE_DIR}/examples/claims
                     -DRELEASE=${DTESSL_VERSION}
                     -DCASE=${suite}
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_cli.cmake)
  endfunction()
  dtessl_verification_test(verify_models models)
  dtessl_verification_test(relation_claim_counterexample relation)
  add_test(NAME dtessl.relation_property_features
           COMMAND $<TARGET_FILE:dtessl_cli>
                   features
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/relation_properties.dtessl)
  set_tests_properties(dtessl.relation_property_features PROPERTIES
                       PASS_REGULAR_EXPRESSION "derived-relations.*relation-properties.*relation-claims.*higher-order-relations")
  add_test(NAME dtessl.transition_relation_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/transition_relations.dtessl)
  set_tests_properties(dtessl.transition_relation_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.transition_relation_run
           COMMAND $<TARGET_FILE:dtessl_cli>
                   run
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/transition_relations.dtessl
                   Dispatch)
  set_tests_properties(dtessl.transition_relation_run PROPERTIES
                       PASS_REGULAR_EXPRESSION "transition Dispatch.accept")
  add_test(NAME dtessl.transition_relation_replay
           COMMAND $<TARGET_FILE:dtessl_cli>
                   replay
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/transition_relations.dtessl
                   Dispatch)
  set_tests_properties(dtessl.transition_relation_replay PROPERTIES
                       PASS_REGULAR_EXPRESSION "replay ok")
  add_test(NAME dtessl.transition_relation_features
           COMMAND $<TARGET_FILE:dtessl_cli>
                   features
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/transition_relations.dtessl)
  set_tests_properties(dtessl.transition_relation_features PROPERTIES
                       PASS_REGULAR_EXPRESSION "transition-relations")
  add_test(NAME dtessl.transition_relation_plans
           COMMAND $<TARGET_FILE:dtessl_cli>
                   plans
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/transition_relations.dtessl)
  set_tests_properties(dtessl.transition_relation_plans PROPERTIES
                       PASS_REGULAR_EXPRESSION "transition-relation-union rows=2 work=2 deterministic=yes")
  add_test(NAME dtessl.cli_core_logic
           COMMAND $<TARGET_FILE:dtessl_cli>
                   replay
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/core_logic.dtessl
                   Submit minimum=2)
  set_tests_properties(dtessl.cli_core_logic PROPERTIES
                       PASS_REGULAR_EXPRESSION "chosen = .Worker.capacity: 2, id: WorkerId\\(a\\).")
  add_test(NAME dtessl.cli_core_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/core_logic.dtessl)
  set_tests_properties(dtessl.cli_core_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.cli_core_highlight_name
           COMMAND $<TARGET_FILE:dtessl_cli>
                   highlight
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/core_logic.dtessl)
  set_tests_properties(dtessl.cli_core_highlight_name PROPERTIES
                       PASS_REGULAR_EXPRESSION "keyword name")
  add_test(NAME dtessl.cli_core_highlight_relation
           COMMAND $<TARGET_FILE:dtessl_cli>
                   highlight
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/core_logic.dtessl)
  set_tests_properties(dtessl.cli_core_highlight_relation PROPERTIES
                       PASS_REGULAR_EXPRESSION "operator ~")
  add_test(NAME dtessl.cli_core_highlight_option
           COMMAND $<TARGET_FILE:dtessl_cli>
                   highlight
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/core_logic.dtessl)
  set_tests_properties(dtessl.cli_core_highlight_option PROPERTIES
                       PASS_REGULAR_EXPRESSION "punctuation \\[")
  add_test(NAME dtessl.cli_core_highlight_list
           COMMAND $<TARGET_FILE:dtessl_cli>
                   highlight
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/core_logic.dtessl)
  set_tests_properties(dtessl.cli_core_highlight_list PROPERTIES
                       PASS_REGULAR_EXPRESSION "type list")
  add_test(NAME dtessl.cli_search_plans
           COMMAND $<TARGET_FILE:dtessl_cli>
                   plans
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/relations.dtessl)
  set_tests_properties(dtessl.cli_search_plans PROPERTIES
                       PASS_REGULAR_EXPRESSION "select-by-lex.*ambiguity=reject")
  add_test(NAME dtessl.cli_transition_search_indexes
           COMMAND $<TARGET_FILE:dtessl_cli>
                   plans
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/composite_trace.dtessl)
  set_tests_properties(dtessl.cli_transition_search_indexes PROPERTIES
                       PASS_REGULAR_EXPRESSION "transition-id-index")
  add_test(NAME dtessl.semantic_descriptor_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   descriptor-check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/scheduler.semantic)
  set_tests_properties(dtessl.semantic_descriptor_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok descriptor=3b4914466570710f7239db1cb58fb95386bc8caf15e900d4bc3c5026e2a50552 source=8b7b34570f814a0f5d95b590b9468fc07c3fbf746625f6578290ba072846a761")
  add_test(NAME dtessl.semantic_descriptor_manifest
           COMMAND $<TARGET_FILE:dtessl_cli>
                   descriptor-manifest
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/scheduler.semantic)
  set_tests_properties(dtessl.semantic_descriptor_manifest PROPERTIES
                       PASS_REGULAR_EXPRESSION "independent-assurance-claim no")
  add_test(NAME dtessl.semantic_descriptor_replay
           COMMAND $<TARGET_FILE:dtessl_cli>
                   descriptor-replay
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/scheduler.semantic
                   Submit minimum=1 task=task-1)
  set_tests_properties(dtessl.semantic_descriptor_replay PROPERTIES
                       PASS_REGULAR_EXPRESSION "replay ok")
  add_test(NAME dtessl.composite_trace_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/composite_trace.dtessl)
  set_tests_properties(dtessl.composite_trace_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.composite_trace_run
           COMMAND $<TARGET_FILE:dtessl_cli>
                   trace
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/composite_trace.dtessl
                   Happy)
  set_tests_properties(dtessl.composite_trace_run PROPERTIES
                       PASS_REGULAR_EXPRESSION "ProcessRunning@process")
  add_test(NAME dtessl.composite_trace_replayable
           COMMAND $<TARGET_FILE:dtessl_cli>
                   trace
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/composite_trace.dtessl
                   Happy)
  set_tests_properties(dtessl.composite_trace_replayable PROPERTIES
                       PASS_REGULAR_EXPRESSION "replayable=yes occurrence-artifact-rounds=1 procedure-views=1")
  add_test(NAME dtessl.composite_procedures
           COMMAND $<TARGET_FILE:dtessl_cli>
                   procedures
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/composite_trace.dtessl)
  set_tests_properties(dtessl.composite_procedures PROPERTIES
                       PASS_REGULAR_EXPRESSION "DispatchRun")
  add_test(NAME dtessl.composite_trace_claims
           COMMAND $<TARGET_FILE:dtessl_cli>
                   claims
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/composite_trace.dtessl
                   Happy)
  set_tests_properties(dtessl.composite_trace_claims PROPERTIES
                       PASS_REGULAR_EXPRESSION "AtMostOneDispatch satisfied")
  add_test(NAME dtessl.optimized_transition_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/optimized_transition.dtessl)
  set_tests_properties(dtessl.optimized_transition_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.optimized_transition_replay
           COMMAND $<TARGET_FILE:dtessl_cli>
                   trace
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/optimized_transition.dtessl
                   Optimized)
  set_tests_properties(dtessl.optimized_transition_replay PROPERTIES
                       PASS_REGULAR_EXPRESSION "optimized_score 7 @ scheduler")
  add_test(NAME dtessl.procedure_replay_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/procedure_replay.dtessl)
  set_tests_properties(dtessl.procedure_replay_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.procedure_replay_trace
           COMMAND $<TARGET_FILE:dtessl_cli>
                   trace
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/procedure_replay.dtessl
                   Interleaved)
  set_tests_properties(dtessl.procedure_replay_trace PROPERTIES
                       PASS_REGULAR_EXPRESSION "replayable=yes occurrence-artifact-rounds=2 procedure-views=2")
  add_test(NAME dtessl.procedure_replay_claim
           COMMAND $<TARGET_FILE:dtessl_cli>
                   claims
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/procedure_replay.dtessl
                   Interleaved)
  set_tests_properties(dtessl.procedure_replay_claim PROPERTIES
                       PASS_REGULAR_EXPRESSION "Persisted satisfied")
  add_test(NAME dtessl.compact_automaton_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/compact_automaton.dtessl)
  set_tests_properties(dtessl.compact_automaton_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.compact_automaton_trace
           COMMAND $<TARGET_FILE:dtessl_cli>
                   trace
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/compact_automaton.dtessl
                   p1)
  set_tests_properties(dtessl.compact_automaton_trace PROPERTIES
                       PASS_REGULAR_EXPRESSION "transition ctodo.a_to_b")
  add_test(NAME dtessl.repl_procedure_runtime
           COMMAND ${CMAKE_COMMAND}
                   -DCLI=$<TARGET_FILE:dtessl_cli>
                   -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/examples/procedure_replay.dtessl
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/repl_procedure_smoke.cmake)
  dtessl_verification_test(verify_cli_strict strict)
  dtessl_verification_test(solver_safety_counterexample finite)
  add_test(NAME dtessl.solver_safety_verified
           COMMAND $<TARGET_FILE:dtessl_cli>
                   verify-claim
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/claims/safety_verified.dtessl
                   NoFailure)
  set_tests_properties(dtessl.solver_safety_verified PROPERTIES
                       PASS_REGULAR_EXPRESSION "^verified claim=NoFailure embeddings=2")
  dtessl_verification_test(solver_eventually_counterexample lasso)
  add_test(NAME dtessl.solver_eventually_verified
           COMMAND $<TARGET_FILE:dtessl_cli>
                   verify-claim
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/claims/eventually_verified.dtessl
                   Completes)
  set_tests_properties(dtessl.solver_eventually_verified PROPERTIES
                       PASS_REGULAR_EXPRESSION "^verified claim=Completes embeddings=2")
  add_test(NAME dtessl.temporal_trace_claims
           COMMAND $<TARGET_FILE:dtessl_cli>
                   claims
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/temporal_trace.dtessl
                   History)
  set_tests_properties(dtessl.temporal_trace_claims PROPERTIES
                       PASS_REGULAR_EXPRESSION "StartedSinceStart satisfied")
  add_test(NAME dtessl.temporal_procedure_product
           COMMAND $<TARGET_FILE:dtessl_cli>
                   verify-claim
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/temporal_procedure.dtessl
                   StartedSinceDone)
  set_tests_properties(dtessl.temporal_procedure_product PROPERTIES
                       PASS_REGULAR_EXPRESSION "^verified claim=StartedSinceDone.*product=")
  add_test(NAME dtessl.temporal_features
           COMMAND $<TARGET_FILE:dtessl_cli>
                   features
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/temporal_procedure.dtessl)
  set_tests_properties(dtessl.temporal_features PROPERTIES
                       PASS_REGULAR_EXPRESSION "transition-obligation")
  add_test(NAME dtessl.recursive_embedding_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/recursive_embedding.dtessl)
  set_tests_properties(dtessl.recursive_embedding_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.recursive_embedding_compact
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/recursive_embedding_compact.dtessl)
  set_tests_properties(dtessl.recursive_embedding_compact PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.recursive_embedding_claim
           COMMAND $<TARGET_FILE:dtessl_cli>
                   verify-claim
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/recursive_embedding.dtessl
                   Safe)
  set_tests_properties(dtessl.recursive_embedding_claim PROPERTIES
                       PASS_REGULAR_EXPRESSION "^verified claim=Safe embeddings=3")
  add_test(NAME dtessl.recursive_relation_features
           COMMAND $<TARGET_FILE:dtessl_cli>
                   features
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/recursive_embedding.dtessl)
  set_tests_properties(dtessl.recursive_relation_features PROPERTIES
                       PASS_REGULAR_EXPRESSION "recursive-state-schema.*relation-expression")
  add_test(NAME dtessl.state_case_finite_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/state_case_finite.dtessl)
  set_tests_properties(dtessl.state_case_finite_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.state_case_finite_solver
           COMMAND $<TARGET_FILE:dtessl_cli>
                   verify-claim
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/state_case_finite.dtessl
                   RetryBound)
  set_tests_properties(dtessl.state_case_finite_solver PROPERTIES
                       PASS_REGULAR_EXPRESSION "^verified claim=RetryBound embeddings=9")
  add_test(NAME dtessl.occurrence_capture_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/occurrence_capture.dtessl)
  set_tests_properties(dtessl.occurrence_capture_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.occurrence_capture_trace
           COMMAND $<TARGET_FILE:dtessl_cli>
                   trace
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/occurrence_capture.dtessl
                   StartUntilDone)
  set_tests_properties(dtessl.occurrence_capture_trace PROPERTIES
                       PASS_REGULAR_EXPRESSION "closed rounds=3 replayable=yes occurrence-artifact-rounds=3 procedure-views=1;interval anchor=Flow/r1:0 round=1 witnessed=Flow/r3:0 round=3")
  add_test(NAME dtessl.repl_occurrence_artifact
           COMMAND ${CMAKE_COMMAND}
                   -DCLI=$<TARGET_FILE:dtessl_cli>
                   -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/examples/occurrence_capture.dtessl
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/repl_occurrence_smoke.cmake)
  add_test(NAME dtessl.named_do_check
           COMMAND $<TARGET_FILE:dtessl_cli>
                   check
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/named_do.dtessl)
  set_tests_properties(dtessl.named_do_check PROPERTIES
                       PASS_REGULAR_EXPRESSION "ok")
  add_test(NAME dtessl.named_do_trace
           COMMAND $<TARGET_FILE:dtessl_cli>
                   trace
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/named_do.dtessl
                   Accepted)
  set_tests_properties(dtessl.named_do_trace PROPERTIES
                       PASS_REGULAR_EXPRESSION "do StartTask.*idempotent_by=.*result=consistent_by.*replay=suppress")
  add_test(NAME dtessl.concurrent_swap_singleton_verified
           COMMAND $<TARGET_FILE:dtessl_cli>
                   verify-claim
                   ${CMAKE_CURRENT_SOURCE_DIR}/examples/claims/concurrent_swap_hazard.dtessl
                   NoSwap
                   --profile=single-transition)
  set_tests_properties(dtessl.concurrent_swap_singleton_verified PROPERTIES
                       PASS_REGULAR_EXPRESSION "^verified claim=NoSwap embeddings=3.*profile=single-transition max-batch=1")
  dtessl_verification_test(concurrent_swap_atomic_bag_counterexample concurrent)
endif()

option(DTESSL_BUILD_LITMUS "Build the optional weak-memory reference client and checks" OFF)
if(DTESSL_BUILD_LITMUS)
  add_executable(dtessl_litmus_reference benchmarks/weak_memory/reference.cpp)
  target_link_libraries(dtessl_litmus_reference PRIVATE dtessl)
  if(DTESSL_BUILD_TESTS)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME dtessl.litmus_unit COMMAND "${Python3_EXECUTABLE}" -B
             "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/weak_memory/test_suite.py")
    add_test(NAME dtessl.litmus_matrix COMMAND "${Python3_EXECUTABLE}" -B
             "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/weak_memory/run.py"
             --cli $<TARGET_FILE:dtessl_cli> --reference $<TARGET_FILE:dtessl_litmus_reference>
             --work "${CMAKE_CURRENT_BINARY_DIR}/litmus" --offline)
  endif()
endif()
