# DTESSL Project QC Control

Updated: 2026-12-28, Asia/Shanghai

## Control metadata

- Owner: Ziang-Chen
- Target repository: `Ziang-Chen/DTESSL`
- Integration repository: `external host integration`,
  `external/DTESSL` submodule (explicitly outside this integration slice)
- Current target: post-`v0.4.14` standalone litmus benchmark
- Stop orders: none

## v0.4.14 and litmus benchmark

Requested 2026-12-28. Preserve independent string matching and require
regression and exhaustive parity before integration.

- [x] Verified footprints, budgeted lookahead DPOR, multi-instance symmetric
  groups and fairness checks. The installed CLI ran 24 combinations on
  `flush_three.dtessl`. The fair eventuality reached 34 states in full search,
  18 with DPOR, 13 with symmetry and 10 with both. Weak fairness still had
  a validated cycle. Strong fairness verified. The combined DPOR run probed
  23 prefix edges. The counts exclude temporary lookahead work.
- [x] Grouped Release, separate Release and separate Debug with ASan/UBSan
  all passed 95/95 with warnings as errors. In each encoding the 4,096
  original graph models and 4,096 fair models had no discrepancies. The
  256 symmetric models matched under six modes. All 64 two-vertex graphs
  with exit masks and a three-instance prefix matched under three fairness
  settings and six modes (1,152 queries per encoding, including 540 lassos
  and 216 deadlocks validated with the other encoding). The extra CLI
  diamond check passed in all three builds. Static POR retains both writes
  and DPOR checks that they commute, reducing four states to three.
- [x] Published `v0.4.14` on `73bbaea` after all three configurations
  passed again on main. Remote branch and peeled tag matched. Solver
  results were reported before adding the benchmark.
- [x] [Litmus benchmark](../benchmarks/weak_memory/README.md) on top of
  the tag. The 14 tests give 70 test/model pairs. Of 440 register
  observations, 383 are allowed and 57 forbidden. Dense and reference
  dispatch matched the live herd7 7.59 sets for SC, TSO, restricted PSO,
  AArch64 and RVWMO. All 383 named traces replayed and produced the
  expected register values. The optional Release build passed 97/97
  including snapshot parity. A repeated live run matched all four reports.
- [x] The [generated matrix](../benchmarks/weak_memory/results/matrix.md)
  compares like-for-like cohorts. Full versus DPOR over 70 targets
  stored 2,672 vs 2,640 states and 3,958 vs 3,702 edges with 1,493 probes.
  Static POR made no change on that cohort. For the 35 symmetric targets
  full versus DPOR plus group stored 1,770 vs 1,020 states and 2,783 vs
  1,312 edges. Weak and strong fairness preserved finite target outcomes.
  Infinite polling showed different weak and strong results. The suite
  uses finite single-writer projections. No hardware or timing claims.

## v0.4.13

Requested 2026-12-28. Add weak memory examples, fairness assumptions,
partial-order reduction and symmetry reduction in a minor release.
Keep the existing default search and independent reference encoding.

- [x] Ten [executable examples](../examples/weak_memory/README.md) compare
  store buffering, fences, message passing, forwarding, reader visibility
  and flush scheduling. The installed v0.4.13 CLI checked all ten sources
  and 42 strict JSON queries, including replayed failures.
- [x] Weak fairness excludes the continuous starvation loop. Intermittent
  admission still admits a weakly fair loop, while strong fairness excludes
  it. Tested all four profiles, simultaneous assumptions, a closed walk
  requiring two different self-loops, a transition ensure, finite failure,
  cutoffs and rejection of relabelled unfair witnesses.
- [x] A separate reference enumerates recurrent subsets on 512 directed
  graphs with eight enabling masks for an exit action. In each encoding,
  all 4,096 cases agreed on both weak and strong queries. Each run replayed
  5,422 witnesses through the other encoding.
- [x] Another independent graph oracle checks 256 symmetric Boolean models
  with 96 unsafe cases. In each encoding, complete, partial-order, symmetry
  and combined searches matched on all 1,024 queries. Replayed every failure.
  Checked invalid swaps, asymmetric initial states, transitions and Claims,
  disabled dependencies, cache isolation and incomplete candidate budgets.
- [x] Paired observations for the default single-transition profile follow.
  Cells count reached embeddings, stopping at the first counterexample
  for unsafe models. These are search counts, with no timing claim.

| Model | Full | POR | Symmetry | Both | Outcome in all modes |
| --- | ---: | ---: | ---: | ---: | --- |
| Store buffer | 19 | 12 | 13 | 10 | finite counterexample |
| Store buffer with fences | 20 | 15 | 12 | 10 | verified |
| Independent readers, shared visibility | 97 | 97 | 53 | 53 | verified |
| Independent readers, separate visibility | 364 | 245 | 196 | 136 | finite counterexample |

- [x] Code at `6b620da` passed 93/93 CTest cases in grouped Release,
  separate-file Release and separate-file Debug with ASan and UBSan,
  all under `-Werror`. Both original 4,096-model checks reported zero
  discrepancies in each configuration. The original oracle is unchanged.
- [x] A separate C++ client built through `add_subdirectory` and exercised
  both fairness modes, combined reduction and cross-encoding replay.
  Public query and result structures grew. Recompile C++ consumers.
  The external VM checkout remains outside this release.

Scope stays explicit. The memory examples describe finite operational
models. Fairness is an opt-in liveness assumption. The checked reductions
are limited to single-transition Boolean safety models and reject fairness
and history-dependent queries. See [Solver scope](SOLVER.md#checked-safety-reductions).

## Fifth architecture cleanup after v0.4.12

Requested 2026-12-28. Reduce `DataType` dependencies first, then split
`runtime.cpp` and `solver.cpp`. Prioritize clean library builds and edits
to the concrete type model. Preserve independent reference matching.
Require regression and exhaustive checks before integration and push.
The comparison uses fourth-round main `fec991a` and candidate `74df87a`.

- [x] `dcce1b2` keeps immutable type annotations in the AST and moves the
  recursive representation out of execution and solver units. The new
  `dtessl.parity_type_identity` accepts separately parsed equivalent schemas
  and rejects changes in nested fields or finite bounds. The baseline
  passed the same test.
- [x] `76c9c79` isolates route lookup and preparation from the engine's
  merge and commit, procedure snapshots, replay and trace checks. The ID
  lookup reads the dense signature. The string lookup still independently
  reconstructs state names. Engine commit remains the only writer for
  a prepared step.
- [x] `579b406` separates base graph expansion, transition obligations,
  product traversal and witness validation. A node identifies its parent
  edge by index. A new branching lasso test checks the prefix, second
  outgoing edges, loop entry and cross-encoding replay after a bounded
  search. It rejects a substituted step. The baseline passed this test too.
- [x] `74df87a` groups related library files for standalone builds.
  A duplicate source position helper was consolidated. The public headers
  and the independent graph oracle remain unchanged.
- [x] The runtime entry unit shrank from 1,684 to 387 lines and the search
  unit from 1,280 to 488. Counting the new modules and interfaces,
  `src/` and `include/` grew from 18,502 to 18,735 lines.

### Build acceptance

The existing tool measured the default standalone builds side by side on
macOS arm64, Apple Clang 21, CMake Unix Makefiles, Release, `-Werror`, six
jobs. Run `python3 tools/measure_build.py fec991a 74df87a -j 6 --runs 3`.
Each commit received a warm-up and three alternating samples. The times
include the static archive step, excluding configuration, timestamp waits,
CLI and tests. Cells show median seconds, observed ranges and rebuilt
object counts. All rebuild counts matched compiler dependency files.

| Measure | Fourth round | Fifth round | Change |
| --- | ---: | ---: | ---: |
| Static archive (bytes) | 3,777,672 | 3,652,760 | -3.3% |
| CLI (bytes) | 2,217,992 | 2,237,144 | +0.9% |
| Clean (s) | 12.939 (9.084–13.266), 41 obj. | 9.113 (6.351–9.543), 20 obj. | -29.6% |
| `evaluator.cpp` (s) | 0.984 (0.907–1.267), 1 obj. | 0.876 (0.786–0.887), 1 obj. | -11.0% |
| `Program::Impl` (s) | 4.668 (3.884–6.610), 14 obj. | 4.502 (4.391–5.032), 10 obj. | -3.6% |
| `DataType` (s) | 7.776 (6.765–8.409), 34 obj. | 2.555 (2.358–3.066), 7 obj. | -67.1% |

Both priority measurements improved in each paired run. The clean ranges
overlap slightly and the `Program::Impl` times overlap substantially.
The largest consistent change was for `src/type_model.hpp`, which still
defines `DataType`. The new shared handle interface in `src/type_ref.hpp`
has a wider reach. Grouping trades a larger individual rebuild within a
group for fewer repeated header and template compilations.

With grouping disabled, the concrete type model reaches 19 of 48 sources,
down from 34 of 41. None of the split engine or solver units imports it.
The handle interface reaches 41 of 48 sources (17 of 20 grouped objects).
Editing that interface costs more than editing the recursive representation.
The separate-file Release archive is 4,146,368 bytes (+9.8% vs baseline).
A parent build keeps its Unity setting. The default standalone CLI grew
by 19,152 bytes. These measurements describe compilation and binary sizes,
without a claim about execution speed.

### Behavioral acceptance

- [x] Clean grouped Release, separate-file Release and separate-file Debug
  with ASan and UBSan passed 86/86 each with warnings treated as errors.
  Both encodings independently checked 4,096 three-state models each.
  All five oracle comparisons and cold versus warm agreement returned zero
  differences in all three builds.
- [x] An additional client built from the baseline exhaustive fixture
  compared 20,480 query records per encoding across baseline and both new
  Release builds. Outcomes, coverage flags, exploration counts and witness
  frames matched byte-for-byte in the comparison output. Replay through
  the opposite encoding validated 4,456 finite, 1,222 deadlock and 3,346
  lasso results in each run. Counts include repeated queries per model.
- [x] Compiled all 10 public and 20 internal library headers separately.
  Relinked four baseline test objects against the grouped library. Their
  19 invocations passed. The installed CLI matched all 58 prior direct
  cases, 32 example checks and six additional probes on status and both
  output streams. Seven CMake checks passed.
- [x] A separate CMake host configured with Unity unset, OFF and ON.
  It linked and executed typed event updates in both encodings with its
  default and ON settings. No external integration checkout was changed.

## Fourth architecture cleanup after v0.4.12

Requested 2026-12-28. Unify type syntax, then split evaluation and narrow
the private AST header. Keep the independent reference encoding. Measure
archive size and compilation time alongside regression and exhaustive
checks before merging and pushing. Baseline `3ee0c59`, candidate `371a0dd`.

- [x] `4f9984d` shares recursive type syntax. The new type parity test also
  passed against the baseline. It covers nested types, finite traits,
  direct and tuple relation rows, diagnostics and the argument depth limit.
- [x] `0bb4e25` and `1a19bfa` isolate both sides of lazy enumeration.
  With event parameter 10 and items 1 and 2, the old CLI missed the second
  witness and selected 13. The new CLI finds the witness and selects 12.
  In the reverse shadowing case, the old filter returned no row and the
  new filter selects 2. `dtessl.parity_evaluation` exercises both encodings.
- [x] `4b1b1ef` separates type, expression, declaration and complete program
  dependencies. The recursive type operations and node builders now compile
  once. `evaluator.cpp` went from 854 to 279 lines and `internal_ast.hpp` from
  910 to 61. Including every new module, `src/` and `include/` went from
  18,557 to 18,502 lines. No public header changed.
- [x] Release and Debug with ASan and UBSan passed 84/84 each with warnings
  as errors. Dense IDs and reference strings retain separate route lookups.
  Each covered the same 512 directed graphs times eight labelings. The
  independent oracle found zero differences for always, eventually, within,
  cold and warm, and zero cache disagreements. The oracle is unchanged.
- [x] Compiled 10 public and 16 private headers separately. Four baseline
  test object files linked to the new library passed all 17 invocations.
  The installed CLI matched baseline status, stdout and stderr in 58 cases
  and 32 additional example checks. Seven CMake checks passed.
- [x] One C++ client compared both libraries on 324 distinct inputs including
  examples, malformed and truncated sources, test fixtures and type syntax
  combinations. Both accepted 113 and rejected 211. Highlights, diagnostics
  and locations, parser outcomes, features and ordered search plans matched.
  The two intentional runtime changes above were checked through replay.

### Build acceptance

Run `python3 tools/measure_build.py 3ee0c59 HEAD -j 6 --runs 3` from the
repository with two trusted commits. The optional tool uses disposable Git
archives and Unix Makefiles. It needs Python 3 only for measurement.
Use the same compiler, options and job count for both commits. Record byte
counts, clean build time and the number and time of objects rebuilt after
each edit. Investigate regressions and report the range with the median.
A local wall time has no portable pass/fail threshold.

Apple Clang 21 on macOS arm64, CMake Release with `-Werror`, static
`dtessl` target, six jobs. Each revision had one warm-up followed by three
alternating measured pairs. Elapsed seconds include the archive step.
Configuration, timestamp waits, CLI and tests are outside the timed builds.
The tool checks the compiler dependency files against actual rebuild counts.
Earlier trials that skipped recent objects on Make 3.81 were discarded.

| Measure | Baseline | Candidate | Change |
| --- | ---: | ---: | ---: |
| Static archive (bytes) | 3,849,040 | 3,777,672 | -1.9% |
| Installed CLI (bytes) | 2,250,456 | 2,217,992 | -1.4% |
| Clean (s) | 11.213 (11.193–11.946), 36 obj. | 11.638 (11.155–12.977), 41 obj. | +3.8% |
| `evaluator.cpp` (s) | 1.635 (1.425–1.676), 1 obj. | 1.723 (1.059–2.852), 1 obj. | +5.4% |
| `Program::Impl` (s) | 10.035 (9.046–10.642), 29 obj. | 5.602 (5.348–6.766), 14 obj. | -44.2% |
| `DataType` (s) | 8.444 (7.821–17.319), 29 obj. | 9.321 (7.846–10.829), 34 obj. | +10.4% |

The `Program::Impl` edit touches `internal_ast.hpp` in both versions.
A `DataType` edit touches the old shared header or the new `type_model.hpp`.
These are separate probes. The full build has five more translation units,
and a change to the shared type definition still reaches 34 of 41 units.
Only the program layout probe has non-overlapping time ranges. The other
three medians rose and the samples overlap. Treat these as build costs
to monitor, especially the wider dependency on the type model. The
measurements do not establish a general clean-build speedup.

## Third architecture cleanup after v0.4.12

Requested 2026-12-28. Split frontend syntax and lowering before decomposing
expression inference. Keep reference string matching independent. Require
the full suite and exhaustive oracle before merging and pushing to main.
The comparison baseline was `eed03fa`.

- [x] `cd2c78a` separated the grammar from schema, relation, compact and
  capture lowering. `dtessl.parity_lowering` follows both branches of a
  union over two rounds in both encodings. It also checks lexical and compact
  lowering diagnostics. The same probe passed against the original library.
- [x] `dtessl.parity_missing_relation` reproduced a map lookup exception in
  the baseline language service. The original CLI printed a library error.
  The new CLI and parser name the missing factor at line 6, column 10.
  Analysis reports `DTESSL1002` at the same location.
- [x] `35a2b7d` split expression inference and consolidated the 15 relation
  operations and 16 properties. `dtessl.parity_inference_scopes` checks
  shadowing of a boolean event parameter by integer bindings, plus the
  location of a nested arithmetic error. It passed against both libraries.
- [x] Clean macOS arm64 Apple Clang 21 builds with warnings as errors passed
  82/82 in Release and 82/82 in Debug with ASan and UBSan. Dense IDs and
  reference strings each covered the same 4,096 models. All five oracle
  comparisons and the cold/warm agreement check recorded zero differences.
  The runtime, solver and independent oracle sources remained unchanged.
- [x] Compared both libraries through one C++ client on 278 inputs (275
  distinct). The corpus included the 32 examples, line-ending variants,
  truncations, invalid declarations and test fixtures. Both accepted 115
  and rejected 163. Highlight classes and ranges, diagnostic codes, messages
  and positions, features and ordered search plans matched byte-for-byte.
  The intentional missing-factor correction was checked separately.
- [x] Ten public headers compiled independently. Re-linking four baseline
  test executables against the new library passed all 14 invocations. The
  installed CLI matched baseline status, stdout and stderr in 58 cases.
  Seven CMake checks passed and all 32 examples produced identical checks.
- [x] `frontend.cpp` went from 4,648 to 95 lines and `expression_types.cpp`
  from 846 to 319. Including all new modules, `src/` and `include/` went
  from 18,617 to 18,557 lines. With identical Release flags, installed CLI
  size fell from 2,270,504 to 2,250,456 bytes. Static archive size increased
  from 3,526,672 to 3,849,040 bytes.

## Second architecture cleanup after v0.4.12

Requested 2026-12-28. Consolidate route storage and candidate preparation
before splitting the verifier. Compare against main at `716f3d4`. Keep
external integration and the public API unchanged. Gate integration on the
full regression suite and the exhaustive oracle.

- [x] `b192af9` replaced first-branch and alternative storage with one route
  table. `dtessl.parity_routes` exercises an early tie followed by a higher
  score, failed construction and rollback, wildcard routing, input identity
  and causal predecessors under both encodings.
- [x] `dtessl.parity_wildcard` reproduces an invalid second branch that the
  baseline silently dropped. The installed CLI now exits 1 and identifies
  the unknown context at line 7, column 17. Parsing and analysis agree.
- [x] `c33e94a` split verification into private translation units.
  `dtessl.parity_verification_order` checks the first diagnostic as five
  separate errors are repaired. The solver boundary test checks a two-hop
  derived relation across consecutive rounds with unchanged input state.
  Both probes also passed against the baseline library.
- [x] Clean macOS arm64 Apple Clang 21 builds with warnings as errors passed
  79/79 in Release and 79/79 in Debug with ASan and UBSan. Each encoding ran
  the same 4,096 three-state models (512 graphs × 8 labelings). No mismatches
  for always, eventually, within(2), cold or warm bounded results. Cold and
  warm outcomes always agreed. Every reported counterexample was validated.
- [x] All ten public headers compiled independently. Re-linked the four
  original C++ test executables from baseline objects against the new static
  library and passed all 11 invocations. All 58 baseline CLI cases matched
  exit status, stdout and stderr byte-for-byte. All seven CMake CLI checks
  passed with the installed executable. Both installations also accepted
  all 32 tracked examples with identical output.
- [x] With the same compiler and Release flags, the installed CLI decreased
  from 2,284,552 to 2,270,504 bytes. The static archive increased from
  3,411,280 to 3,526,672 bytes. The verifier entry file shrank from 2,711 to
  199 lines. Counting the new modules, `src/` and `include/` together went
  from 18,855 to 18,617 lines. These figures exclude tests and documentation.

## Architecture cleanup after v0.4.12

Requested 2026-12-28. Remove redundant execution and parser structures while
preserving public entry points, the independent reference encoding and the
standalone Engine API. External VM integration remains separate.

- [x] Verified `v0.4.12` at `f78ca05` with its original 73 tests. Linked the
  two new parity probes against that library. Source analysis accepted an
  invalid second initial state. A live projected snapshot kept an unselected
  context. Both regressions now pass in `tests/entrypoint_parity.cpp`.
- [x] The three parity tests cover source diagnostics, static/closed/projected
  replay, hidden expectations, failed multi-instance admission, idle frames,
  prefix vs reduced artifacts and selected final states. The existing compact
  pattern tests cover nested unordered input after removing the unused tree.
- [x] Clean macOS arm64 Apple Clang 21 Release and Debug ASan + UBSan builds
  with warnings as errors each passed 76/76. Both encodings again matched the
  oracle on 4,096 graphs with no cold/warm disagreements. All ten public
  headers compiled separately, including the generated version header.
- [x] Re-linked the three original C++ test executables from v0.4.12 object
  files against the new static library. All eight original invocations passed.
  Compared old and new installed executables using the original CTest commands.
  All 58 direct CLI cases matched exit status, stdout and stderr byte-for-byte.
  All seven CMake scripts passed with the new installation.
- [x] `src/` plus `include/` decreased from 19,382 to 18,855 lines. The
  installed Release CLI went from 2,436,904 to 2,284,552 bytes under the
  same compiler and flags. These counts exclude tests and documentation.
- [x] Local timing probe for managed captures only. One procedure, one integer
  counter, one increment per round, one closed capture by procedure. The same
  optimized driver object was linked to each library. Alternated order with
  one warm-up and seven measured runs each. Median injection time for 64
  rounds fell from 1.572 to 0.391 ms, and for 256 rounds from 16.748 to 1.390 ms.
  After timing, checked the counter, frame and injection counts, replayability
  and independent slice. This excludes parsing, snapshots and solver search.

## v0.4.12 validation

- macOS arm64, Apple Clang 21. Clean Release with warnings as errors and
  Debug with ASan + UBSan (no recovery) each passed 73/73 CTest cases.
  Both encodings checked all 4,096 three-state models with zero disagreements
  for always, eventually, within(2), cold and warm limits. Every counterexample
  in those runs was also validated against a fresh Engine and monitor product.
- `dtessl.solver_witnesses` checks source, query, solver version, profile,
  bounds, per-frame input, route, state, delta, finite violation and loop
  boundaries. Removing Break from the bundled safety witness returned a
  zero-round success on v0.4.11. Both public entry points now reject it.
- `dtessl.solver_boundaries` and `dtessl.solver_budget` cover indirect and
  derived round reads, real vs truncated deadlocks, finite and terminal
  ensures, duplicate events, ordinary bool enumeration, and 89/90 input
  bag boundaries. The closure test checks that 91 chain nodes fit (4,095
  rows) and 92 fail the row budget without committing a round.
- `tests/verify_cli.cmake` passed from both the build and a temporary install
  for strict exits, finite, lasso, relation and concurrent witnesses. Tests
  compare exact exit codes, parse structured results and recompute the source
  SHA-256. Legacy verdict exit codes remain available.
- The validator independently replays the supplied path and re-enumerates
  deadlocks, sharing the production reducer and monitor semantics. It does
  not certify positive results. No external solver, GCC or VM integration
  run is claimed for these releases.

## v0.4.11 validation

- macOS arm64, Apple Clang 21, Release with warnings as errors and Debug with
  ASan + UBSan, 70/70 CTest cases passed in each build.
- `dtessl.exhaustive_dense` and `dtessl.exhaustive_reference` generate 512
  directed edge masks × 8 Boolean labels with vertex 0 initial, per encoding.
  Compare always, eventually and within(2) with a direct path oracle, plus
  max_embeddings=1 with cold and warm caches. The v0.4.10 library failed
  305 deadlines and 768 cold/warm comparisons per encoding. All deltas are
  zero in this release. Scope is single-transition, three finite vertices.
- `dtessl.solver_boundaries` covers all four profiles and both encodings,
  including indirect time reads vs unused rules, a concrete round-2 violation,
  strong vs weak until, terminal ensure, and depth/storage cutoffs.

## v0.4.10 validation

- macOS Apple Clang 21, CMake, C++20: all 14 library translation units compile
  independently against `src/internal_ast.hpp` with `-Wall -Wextra -Wpedantic
  -Wconversion -Wsign-conversion -Werror`, plus full AddressSanitizer and
  UndefinedBehaviorSanitizer validation.
- Solver concurrent and open-event coverage: verifies `CopyX`/`CopyY`
  cross-read/disjoint-write hazards (`Verified` under `single-transition`,
  replayable 2-occurrence counterexample under `atomic-transition-bag`),
  joint-invariant batch admission, duplicate-occurrence `CountAtMost` violations,
  open-event dispatch ambiguity detection (`Inconclusive`) and optimizer
  disambiguation, and cross-Claim base `EmbeddingExpand` cache hits.
- Capture reduced-slice verification: verifies both positive independent slice
  replay (`reduced_trace_artifact` omitting unrelated rounds/procedures) and
  negative counterfactual interference detection (omitted disabler write
  changing optimizer route selection).
- Relation algebra and plan cache: verifies 40/64/90-node chain transitive
  closures within budget, 200-node DAG linear DFS `acyclic` checks without
  4096-row closure materialization, mixed `int`/`rational` indexed equijoins,
  and state-dependency-keyed `RelationPlan` memoization parity across both
  `ReferenceStrings` and `DenseIds`.

## v0.4.9 validation

- NV isolated Docker: Debian 12, GCC 12.2.0, CMake 3.31.6, Release build;
  all 65 CTest cases passed, including new select/merge regressions that each
  exercise ReferenceStrings and DenseIds.
- Restoring the pre-fix `frontend.cpp` and `runtime.cpp` while retaining the new
  regression harness makes the select test fail with premature ambiguity
  (exit 134) and the merge test fail its atomic rejection assertion (exit 1).
  This is a targeted pre-fix comparison, not a rerun of frozen paper experiments.
- Full GCC validation also exposed operand read/move ordering in `weak_until`
  lowering and `happens_before` monitor normalization. Both now preserve shared
  operands; existing temporal tests pass without weakening their assertions.
- macOS Apple Clang 21: an early build produced a CLI with the two admission
  fixes. CLI smoke checks select `c` from scores `2,2,1` and reject the
  out-of-domain union. The initial test build exposed ambiguous integer test
  constructors, which were corrected. The user then requested remote builds
  due to local heat; the final v0.4.9 suite was **not** rebuilt on macOS.
- Runtime union still includes the shared-before value for multiple writers;
  a single write still replaces. Positive/negative, integer/string-set,
  multi-context, final tie, empty result and later evaluation-error cases are
  covered. Rejected rounds retain the previous embedding and round, without
  publishing causal writers.
- `verify_claim` still generates explicitly named single-transition inputs.
  It does not add open-event family competition or arbitrary batch exploration.
  Capture closure follows chosen-route predecessors, not counterfactual route
  dependencies; it does not prove independently replayable input deletion.
- Paper drafts and frozen experiment data are excluded from this patch and
  its release artifacts. Docker build instructions are in `tools/docker/`.

## Historical validation


**Baseline complete.** The `v0.3.2` implementation permits multiple enabled candidates
only under an explicit exact-numeric after-state optimizer, selects the unique
greatest score, rejects ties atomically, and retains the exactly-one rule for
unannotated transitions. Standard, `-Werror` and ASan/UBSan suites pass 25/25;
implementation commit `83eb39e` is pushed on
`codex/optimized-transition-v0-3-2`; this closeout records that exact identity.

The local merge also brings in direct REPL access to `RuntimeContext`: procedure
startup, typed injection, runtime inspection, closed capture and artifact
replay. Its gates will be rerun against the merged TransitionInput semantics.

The `v0.3.3` compact AST candidate is now implemented on that merged baseline.
Standard, `-Werror`, and ASan/UBSan builds each pass 31/31 tests,
including compact check/trace integration, production highlighting and
same-line rejection.

The `v0.3.4` candidate separates static state declarations from canonical
dynamic Embeddings, gives the reachable transition graph the stable name
`EmbeddingExpand`, adds dense-ID/reference parity benchmarks and searches bounded
safety/eventuality counterexamples through the independent Solver layer.
Standard, `-Werror`, and ASan/UBSan builds each pass 35/35 tests.

The `v0.3.5` candidate adds one temporal AST and ClaimMonitor compiler shared by
finite Trace evaluation, procedure EmbeddingExpand Product search and transition
obligations. It also adds explicit Claim targets, cross-context scopes and
procedure-local anonymous automaton edges. Standard, `-Werror`, and
ASan/UBSan builds each pass 38/38 tests.

The `v0.4.0` candidate preserves recursive StateSchema nodes through parsing
and validation, lowers stable semantic paths into Embedding control/value slots,
maps those paths to raw vector offsets with `RawKeyMap`, and recursively lowers
`subject ~ R1, (R2 | R3)`. General and compact examples, ancestor rejection,
false relation constraints and exact-raw node identity are covered. Standard,
`-Werror`, and ASan/UBSan builds each pass 42/42 tests.

The occurrence-owned correction removes procedure as a closure boundary,
adds active-state-axis causality, `eventually` capture intervals and generic
typed `TraceArtifact` replay for free and procedure-labelled occurrences.
The REPL now exposes exact free `:step`, occurrence/causal/temporal trace detail
and generic `:replay-artifact` through those same public runtime APIs. Standard,
`-Werror`, and ASan/UBSan builds each pass 45/45 tests; real PTY history and the
declared/live occurrence demo pass.

The state-space refinement adds named/anonymous recursive `case` axes without
inferring transition edges, enumerable `typetrait`/enumeration/range static
constraints, finite parameter generation in Solver, and authenticated
`EmbeddingDelta` witness edges. General/compact syntax, nested axis rewrites,
domain rejection and finite Claim closure are covered. Standard, `-Werror`, and
ASan/UBSan builds each pass 47/47 tests.

The `v0.4.2` slice adds typed rule relations, lazy independent-branch set
union, explicit Cartesian tuple projection, canonical `<...>` products,
unordered `{...}` anonymous relation patterns and compact structural
Transition updates. The frontend now has separate private AST and relation
semantic layers. Standard, `-Werror`, and ASan/UBSan builds each pass 51/51
tests, including branch-permutation and parenthesized-filter checks.

The `v0.4.3` slice adds acyclic named derived RelationPlans, relation
transform/property operators, relation-targeted ClaimMonitor products and
canonical nested RelationValues. The positive model checks every operator and
the negative model reconstructs the exact AddCycle counterexample. Standard,
`-Werror`, and ASan/UBSan builds each pass 56/56 tests.

The `v0.4.4` slice adds canonical `<before-set,after-set>` TransitionRelation
branches, `|` union and compact label/where/do extensions. A differential unit
test proves relation and legacy case surfaces produce identical StepResults;
the executable example proves composite context updates and typed ActionPlan
lowering. Canonical relation types and trace relation subjects now use ordered
`<>` Products while parenthesized forms remain migration input. Standard,
`-Werror`, and ASan/UBSan builds each pass 61/61 tests.

The `v0.4.5` slice makes name-first and tuple-first compact relation rules
equal permanent surfaces, adds lexical `@context`, and lets pure named
before/after relations compose inside transitions with `|` plus explicit
`+ do(...)` ActionPlan attachment. The pure relation itself never owns an
effect or physical authority. Standard, `-Werror`, and ASan/UBSan builds each
pass 61/61 tests; the named example also passes direct run and replay.

The `v0.4.6` slice makes relation context inherited rather than repeated and
defines `,` as atomic relational composition with a hidden intermediate
Embedding. Stage guards/updates observe the preceding stage, stage actions
form serial DAG edges, and the final decision retains one RoundId and one
trace/replay occurrence. Standard, `-Werror`, and ASan/UBSan builds each pass
61/61 tests; the composition example also passes direct run and replay.

The `v0.4.7` breaking correction removes that executable named-relation path.
A named state relation now contains only a current-Embedding pattern and pure
predicate. Comma conjoins templates against the same before Embedding; pipe
selects alternatives. Only Transition owns after/set/do/ensure, and the old
named `<before,after>` spelling is rejected with a migration diagnostic.
Standard, `-Werror`, and ASan/UBSan builds each pass 61/61 tests.

## Current goal contract

- North star: see `GOAL_CONTRACT.md`.
- Allowed surface: this DTESSL repository's parser, verifier, simulator,
  language service, CLI/REPL, examples, tests and documentation.
- Non-goals: tags, external VM/host runtime, other repositories or task threads,
  LSP transport, ambient authority and runtime nondeterminism.
- Current exit gate: pass parser/verifier/runtime and CLI trace/claim tests plus
  standard/`-Werror`/ASan+UBSan, then commit, push and leave the worktree clean.

## Evidence matrix

| Requirement | Verification evidence | Validation evidence | Status |
| --- | --- | --- | --- |
| Independent C++ build | Standalone CMake build passes | Built from standalone clone layout | pass |
| Typed state/transition loop | Unit test covers parse, verify and two serial steps | Scheduler example produces inspectable state | pass |
| Parallel transition semantics | Same-snapshot disjoint merge and conflict rejection tests | No multi-component user model yet | candidate |
| Canonical event bags | Permutation-equivalence unit test and batch CLI integration | Scheduler batch exercised | pass |
| Typed merge relation | Same-round set-union and default-conflict tests | Grow-only set scenario exercised | pass |
| Causal predecessor trace | Prior-writer and merged-multiwriter assertions | Output is inspectable; full trace file absent | candidate |
| Backend feature discovery | Program-derived feature set and CLI inspection tests | Example program inspected | pass |
| Backend rejection | Missing feature and unsupported projection tests | Real VM adapter absent | candidate |
| Canonical value codec | Roundtrip/re-encode, golden bytes and malformed-input tests | Backend consumption not yet implemented | candidate |
| Generic finite collections | Nested source values, generic set execution/merge and codec roundtrips | One scheduler fixture; no large search benchmark | candidate |
| Algebraic/nominal values | Record/variant/enum/newtype/option/result execution and codec roundtrips | Algebraic CLI replay fixture passes | pass |
| Exhaustive matching | Positive option/variant payload matches plus non-exhaustive rejection | Both branches exercised over consecutive events | pass |
| Exact numeric profile | Big-int identities, signed small-domain differential test, normalized rational arithmetic and golden bytes | Exact numeric CLI replay passes | pass |
| Deterministic action DAG | Dependency assertions and replay equality | CLI output shows serial fan-out | pass |
| Relation predicate baseline | `exists`, membership and set updates tested | Unknown worker disables transition | pass |
| Canonical n-ary relation | Tuple/relation roundtrip, golden bytes, sort/dedup and malformed-order rejection | Graph fixture renders canonical rows | pass |
| Relation algebra | Project/join/compose/inverse/closure/union/intersection/difference assertions | Graph CLI replay exercises join and closure | pass |
| Deterministic search | E/A empty/non-empty semantics, typed select, ambiguity/no-candidate tests | Graph chooses `b` only with explicit unique lex score | pass |
| Search budgets/plans | Static plan metadata and million-work rollback test | Budget failure leaves round zero | pass |
| No ambient effects | Engine only returns `ActionPlan` | Host is not invoked by CLI | pass |
| Runtime memory safety | ASan/UBSan baseline plus bounded scratch-pool unit test | `ScratchPool` used in Solver multiset and cycle-search hot paths | pass |
| Version identity | CMake/generated header target `0.4.12` | Built CLI reports `v0.4.12` | pass |
| Solver semantic seam | Public Solver owns Embedding expansion and Claim search; runtime keeps procedure/replay execution | CLI emits verified/counterexample/inconclusive status without performing ActionPlans | pass |
| EmbeddingExpand graph | Canonical Embedding codec/store plus explicit directed adjacency; witness parent is not graph topology | Safety path and eventuality lasso fixtures emit reproducible Embedding digests | pass |
| Compact automaton AST | Single-line parsing, direct typed-AST lowering, deterministic trace and multiline rejection tests | `examples/compact_automaton.dtessl` selects `ctodo.a_to_b` | pass |
| Logical names | Distinct public Value kind, nominal type check, canonical codec roundtrip and invalid-atom rejection | Scheduler renders `WorkerId(a)` without string quotes | pass |
| Recursive relation expression | Tuple/name/value subjects plus explicit `and`/`or` parser/type/evaluator tests; false conjunction rejects initial embedding | `<a,b> ~ R1 and (<a,b> ~ R2 or <a,b> ~ R3)` runs in the recursive scheduler fixture | pass |
| Typed relation rules | General and compact declarations share typed parameters, direct membership and bounded lazy enumeration | `typed_relations.dtessl` composes declared relations through closure/union | pass |
| Anonymous relation containers | `<...>` preserves product order; `{...}` canonicalizes unordered union branches; nested compact Transition patterns retain structural AST | Independent set union, explicit Cartesian product, grouped filters and nested Scatter transition run | pass |
| Derived RelationPlan DAG | Explicit result types, state-dependent algebra plans and named-plan dependencies are verified; cycles reject | Reachable/Carrier/ReachWithSelf recompute from the current Graph Embedding | pass |
| Relation property algebra | Domain/range/product/identity/image/preimage/reflexive closure plus sixteen standard properties share typed budgets | Operator fixture sets `valid=true` and renders canonical derived rows | pass |
| Relation-targeted Claim | `Claim @ relation` validates its target and reuses the ordinary Property/ClaimMonitor Product | Transitivity verifies; AddCycle reconstructs an acyclicity counterexample | pass |
| Higher-order RelationValue | Relation row types recurse; codec, equality, digest and algebra preserve nested canonical relation values; RelationPlan capture is forbidden in pure functions | Tagged relation fixture extracts and quantifies one nested relation | pass |
| TransitionRelation branch surface | `<before-set,after-set>` and `|` lower to existing typed routes; differential unit test compares the complete StepResult with equivalent case syntax | `transition_relations.dtessl` executes Dispatch.accept with two context deltas and one typed action | pass |
| Transition branch extensions | Stable `label`, inline `where` and inline `do` reuse ordinary verifier/evaluator/ActionPlan nodes; block extras remain available | Feature and plan CLI expose `transition-relations` and deterministic two-row union | pass |
| Pure contextual state-relation template | Template owns only current-Embedding patterns and typed predicates; parser rejects after/set/do/ensure | `NamedDispatch.Admit` runs and replays while every update/action remains in Transition | pass |
| Relation matcher conjunction | `,` checks templates against one immutable before Embedding; `|` expands alternatives; no hidden intermediate state exists | Unit model reaches `C` with one Transition-owned update and exposes `transition-relation-match` plan; failed predicate leaves round zero | pass |
| Canonical ordered Product spelling | Relation types and trace relation subjects accept canonical `<>`; parenthesized v0 inputs remain readable | Derived/higher-order and temporal examples use the canonical form | pass |
| Unified RelationMatch path | Equality/order/membership and recursive `~` lower to one typed AST/evaluator; runtime and ClaimMonitor atoms call it without private predicate evaluation | Existing comparison corpus plus nested tuple relation and canonical-render tests pass | pass |
| Trace relation syntax | `(a,b) ~ happens_before` has a distinct trace-domain AST case; compatibility `before(a,b)` shares it; finite nesting executes and unsupported Solver nesting is inconclusive | Procedure Product verifies strict ordering; closed trace satisfies nested `eventually(RelationMatch)` | pass |
| Recursive StateSchema | General/compact recursive declaration, duplicate/path/depth checks, local typed fields/invariants and structural transition matching | Nested scheduler and switch examples execute and Claim search reaches three Embeddings | pass |
| State case axes | Named/anonymous cases lower to recursive Choice nodes; declaration order creates no edge and transitions rewrite only explicit axes | `state_case_finite.dtessl` changes Phase then one nested Step slot | pass |
| Finite static constraints | `typetrait<T>`, `T{...}`, and inclusive integer ranges share declaration/runtime admission and bounded Solver generation | Invalid stride member rejects; finite Retry Claim closes over 9 Embeddings and 32 edges | pass |
| Authenticated Embedding delta | Runtime decisions and Solver witnesses carry ordered control/value patches plus parent/child digests; insertion reapplies and checks each patch | Nested axis delta contains exactly one control path and reconstructs the target Embedding | pass |
| RawKeyMap lowering | Stable control/value semantic paths map to raw embedding-vector offsets; exact raw content owns graph identity | Solver API exposes Phase/Stage/value offsets and digest remains evidence-only | pass |
| Bracket options | `[T]`, `[]`, `[value]`, empty-context rejection and exhaustive option-pattern test | Choose/reset two-step model exercises present/absent states | pass |
| Explicit list literals | `list[...]` parse and canonical rendering | Scheduler fixture contains typed logical-name list | pass |
| Full relation/search design | Profile plus implementation and adversarial tests | Standard, `-Werror` and ASan/UBSan suites pass 17/17; installed graph replay/plans pass | pass |
| Explicit model projection | Canonical descriptor parse/print, origin digest, provenance and classified-gap checks | Scheduler projection generates checked DTESSL | pass |
| Generated source evidence | Stable descriptor/source SHA-256 and complete nonblank-line source map | CLI check/source-map/manifest exercised | pass |
| Typed action ports | Declared port lookup plus exact argument-type verification | Three-port serial/parallel ActionPlan fixture passes; mismatch rejects | pass |
| Named typed do contracts | Reusable typed parameters, closed effect traits, fixed context checks and canonical key evaluation lower into ordinary ActionPlan calls | `named_do.dtessl` trace shows serial dependencies and materialized idempotency/consistency/ordering keys; nondeterministic suppress-replay rejects | pass |
| Lifecycle mappings | Unique field/phase/literal checks and generated literal typecheck | string lifecycle fixture passes; int literal rejects | pass |
| Native EventTrace replay | Bounded typed batches, empty-batch rejection and fresh-engine equality | Two-round logical state/action replay passes | pass |
| Runtime-log exclusion | No log, receipt, snapshot or journal types/adapters in public API | Descriptor contains explicit external-runtime gap | pass |
| Shared language pipeline | `analyze_source` runs the production lexer/parser/verifier; valid core fixture asserts `name`, `~`, option and `list` spans | CLI highlight and REPL check agree with `dtessl check` fixtures | pass |
| Editor document model | Monotonic versions, validated UTF-8 byte ranges and non-overlapping snapshot edits | Replace and stale-version tests pass | pass |
| Located diagnostics | Lex/parse/semantic categories retain source ranges and stable codes | Parser and wrong-type assignment locations asserted | pass |
| REPL workbench | Multi-line insert/replace/delete, undo/redo, load/save and both Engine/RuntimeContext invalidation implemented; exact `:step` and `:replay-artifact` call production APIs | Real PTY passes history recall, free occurrence decisions, pending/witnessed intervals, excluded post-witness occurrence and generic replay | pass |
| Multi-state transition model | Conjunctive source/target sets, alternative case paths, atomic invariant gate and ambiguity tests | Composite scheduler example and CLI trace pass | pass |
| Native static/dynamic trace | Source EventTrace plus closed/projected Engine capture scoped by `@context` | Static run and projected capture tests pass | pass |
| Temporal Claim AST | always/eventually/until/within/since plus derived never/before/weak_until share typed predicate leaves | Finite trace and procedure examples exercise all primitives | pass |
| Unified Property disposition | `where`, invariant, ensure and Claim share typed evaluation/monitor compilation; false maps explicitly to disable/reject/violation/counterexample | Existing guard selection, invariant rollback, ensure violation and Claim counterexample suites pass | pass |
| ClaimMonitor Product | Embedding and monitor state have separate keys; deadlock/lasso/finite counterexamples are reconstructed | Positive and negative procedure claims plus transition obligation cycle tests pass | pass |
| Product snapshot ownership | Product nodes reference one Engine snapshot per unique base Embedding; monitor histories do not copy Engine | `StartedSinceDone` reaches more Product nodes than Embeddings while `snapshots == embeddings` | pass |
| Finite-prefix claims | logical Round 0, temporal evaluation, count plus three statuses | Closed temporal trace CLI and projection-gap tests pass | pass |
| Pure helper functions | Typed parameter/result checking, state/round isolation and recursion rejection | Composite guard calls a verified helper | pass |
| Procedure entry boundary | Parser accepts initial context/state plus anonymous local automaton edges; ordered steps/admission scripts remain forbidden | Solver expands local edges only for the owning procedure | pass |
| Procedure RuntimeContext | Two procedure instances retain isolated typed state across an interleaved replay; same-layer decisions share RoundId and same-procedure dependencies retain qualified predecessor IDs | Idle frames plus REPL multi-injection/runtime inspection remain visible | pass |
| Round input evidence | Every decision directly owns value-copied Event/Transition admission identity, typed fields, procedure/context and before/after state; procedure frames repeat their per-round inputs | Open Event, exact TransitionId, interleaved closed capture, replay equality and exact RoundId lookup tests pass | pass |
| Capture filter | Typed state/transition/procedure selector sets validate references and procedure capture emits immutable per-RoundId frames | Composite example captures one procedure and dual-procedure test retains both histories | pass |
| Distributed capture relation | Postfix `[]` extensions aggregate typed State/Transition/Procedure seeds by Trace/Session; state entry+exit and family cases use OR matching, and only explicit closed templates emit replayable closure | Parser, Engine projected capture and RuntimeContext closed-closure regression tests pass | pass |
| Golden procedure replay | Replay consumes declared initial embedding plus typed transition-occurrence history; cases are recomputed | Public API and REPL replay report matching rounds, decisions and procedure histories | pass |
| Search replay | A named transition path may be asserted only as derived evidence, never forced | `Transition.case(...) @ Procedure` and explicit `SearchExpectation` both re-enter ordinary search | pass |
| Transition occurrence injection | Exact TransitionId plus typed fields are appended to a started procedure; no direct state mutation or case selection | Same Event family is ambiguous through legacy dispatch but exact TransitionId injection selects only its own family | pass |
| Indexed transition search | Exact TransitionId/event index followed by active-state-signature path index; only indexed candidates evaluate `where` | Index-plan evidence and shared-Event ambiguity/bypass test pass | pass |
| Explicit optimized choice | Typed exact after-state score, greatest unique winner, tie rollback and unchanged unannotated ambiguity rule | Runnable `optimized_transition.dtessl`, feature/plan/output evidence and positive/tie/type-error tests; all three suites pass 25/25 | pass |
| Semantic source boundaries | Private AST lives in `src/internal_ast.hpp`; frontend, instantaneous/relation/capture/trace/monitor semantics, runtime, Solver and backend compile as independent translation units | One public parser and one semantic route remain; standard, `-Werror` and ASan/UBSan suites pass | pass |
| Occurrence/temporal capture closure | State/transition/procedure seeds select actual occurrences; closed capture emits prefix `TraceArtifact` and verifies standalone `reduced_trace_artifact` slice replayability | CLI, REPL and unit tests cover independent reduced replay and counterfactual route-interference detection | pass |
| Physical receipt isolation | Public API contains no receipt/journal ingestion | Physical completion remains outside DTESSL | pass |
| Four AST projections | Execution, monitoring and bounded exploration implemented | Stable external projections and formal export pending | partial |

## Gaps and blockers

- P0 gap: source AST is currently internal and has no canonical serialized form (`CanonicalModule`).
- P0 gap: backend/provider output contracts wait on `CanonicalModule` serialization.
- P1 gap: external formal exporters (TLA+, timed automata, separation/security logics) and standalone monitor export remain Milestone 2 projections.

## Risks

- Scope: implementing all domain dialects inside the core would bloat the
  language. The P0/P1/P2 split is mandatory.
- Verification: internal translation units now share `src/internal_ast.hpp`
  without exposing `Program::Impl`; a versioned `CanonicalModule` remains the
  prerequisite before freezing any external backend ABI.
- Validation: syntax remains candidate until exercised on larger external
  models beyond bundled fixtures.
- Release: DTESSL tags and external VM submodule updates must remain ordered.

## Next corrective focus

1. Advance `v0.5.0` typed action `requires` queries and deterministic scheduler model, followed by `v0.6.0` packages and `shared input`.
2. Define minimal `CanonicalModule` serialization and golden corpus before opening external backend lowering.
3. Preserve the permanent native `Program`/`EventTrace`-only validation boundary and keep external projection producers separate from DTESSL verification.
4. Reject any claim that the full language is complete until all roadmap gates
   have evidence.

## Decision log

- 2026-08-28: DTESSL split into an independent repository; external VM consumes it as
  a pinned external submodule.
- 2026-08-28: version interpretation fixed as
  `vMilestone.MajorFeature.MinorFeature`; first baseline is `v0.0.1`.
- 2026-08-28: complete design partitioned into core, standard dialect and
  external integration layers.
- 2026-08-28: `v0.0.1` released; per-transition tick replaced by same-snapshot
  parallel rounds before stabilizing the next slice.
- 2026-08-28: `v0.0.2` released with canonical event bags, typed merge and
  causal predecessor evidence.
- 2026-08-28: `v0.0.3` released with typed feature/projection negotiation and no
  private AST exposure.
- 2026-08-28: `v0.1.0` released Canonical Value Format v1 for all foundation
  values with hostile-input limits.
- 2026-08-28: `v0.1.1` released recursive generic collections.
- 2026-08-28: `v0.1.2` released algebraic/nominal values, exhaustive matching
  and additive Canonical Value Format v1 tags; standard and ASan/UBSan suites
  pass with four tests each.
- 2026-08-28: `v0.1.3` released arbitrary exact integers, normalized rationals,
  frozen numeric/canonical profiles and deterministic budget failures; standard,
  `-Werror` and ASan/UBSan suites pass with five tests each.
- 2026-08-28: `v0.2.0` released first-class finite relations, algebra, compact
  quantifiers, explicit lex selection and bounded plan metadata; standard,
  `-Werror` and ASan/UBSan suites pass with seven tests and installed CLI replay
  and plan inspection pass.
- 2026-08-28: fixed the permanent boundary that DTESSL consumes only native
  Program/typed EventTrace and emits deterministic logical result/ActionPlan;
  existing systems must actively provide an explicit projection artifact.
- 2026-08-28: `v0.2.1` released SemanticDescriptor verification, canonical
  generation/evidence, typed ports and native multi-round replay, with no
  runtime-log, receipt, snapshot or journal adapter; standard, `-Werror` and
  ASan/UBSan suites pass 10/10 and installed CLI evidence passes.
- 2026-08-28: `v0.2.3` integrates the reusable language-service/document and
  REPL/editor/highlighting surface with logical names, compact relations,
  bracket options and explicit lists. LSP transport, symbol indexing and
  incremental parsing remain later tooling gates, not parallel parsers.
- 2026-08-28: merged standard, `-Werror` and ASan/UBSan suites pass 17/17;
  installed check/replay, non-interactive check/highlight/run/replay, legacy
  compatibility and real PTY history/cursor/source-edit/fancy-run gates pass.
- 2026-08-28: `v0.3.0` candidate replaces the redundant `when` wrapper with
  repeated path-local `case (source-set)->(target-set):`, adds exact/set/wildcard
  topology matching, atomic orthogonal state commit, native trace scopes and
  three-valued finite-prefix claims.
- 2026-08-28: fixed procedure as an entry embedding only: initial context
  plus initial state combination. It is neither a trace nor a transition
  container; only explicit Engine startup applies it.
- 2026-08-28: replay occurrences now explicitly bind
  `Transition.case(...) @ Procedure`; the language runtime preserves isolated
  procedure state across rounds and qualifies causal decision IDs by procedure.
- 2026-08-28: RoundId is the shared dynamic-DAG layer, not a per-procedure
  counter. Procedure revision is separate, and captured procedures retain an
  immutable frame at every global RoundId, including idle frames.
- 2026-08-28: owner golden correction: procedure is the automaton instance;
  replay replays complete procedures and context injections, never transition
  commands. Capture filters must close automatically into complete replayable
  procedures. Quiescent procedures resume only through typed `when`/`where`
  context injection.
- 2026-08-28: implemented the then-current procedure-owned interpretation
  without removing search replay. This capture detail was superseded by the
  2026-08-31 occurrence-owned correction below.
  `Event(...) @ Procedure` is typed replay input; `Transition.case(...) @
  Procedure` is a derived-path assertion. RuntimeContext owns persistent
  instances and complete initial-state artifacts; projected traces remain
  non-replayable.
- 2026-08-31: corrected capture ownership. State/transition/procedure are seed
  relations over occurrences; closed closure follows explicit causal edges and
  optional temporal intervals. Procedure is only a grouping label. Generic
  `TraceArtifact` replay now covers both free Engine and procedure runtimes.
- 2026-09-01: refreshed the REPL around occurrence ownership. Exact free
  transition admission uses `Engine::step_transition`; declared/live trace
  views expose occurrence causality, temporal status and typed prefix rounds;
  `:replay-artifact` invokes the generic core replay API. All three suites pass
  45/45 and a real PTY smoke passes.
- 2026-08-28: `v0.3.1` corrects injection to an extra typed transition
  occurrence addressed by TransitionId. A procedure contains only initial
  context/state, starts DTESSL's own search loop and is quiescent when no
  occurrence is pending; there is no external search-library call or
  procedure-local admission rule.
- 2026-08-28: backend search now resolves TransitionId/event family and the
  current active-state signature through indexes before evaluating dynamic
  `where`. Replay's optional case name is an assertion, never a forced path.
- 2026-08-28: `v0.3.2` relaxes exactly-one selection only under explicit
  `transition @ scope [optimized_score=...]`. Scores observe candidate
  after-state, the unique greatest exact score wins, and ties reject without
  committing state or RoundId.
- 2026-08-28: exposed Golden procedure semantics in the REPL with atomic
  multi-procedure `:inject`, `:runtime`, `:capture` and
  `:replay-procedures`. Declared `:trace`/`:claims` are separated from explicit
  `:trace-live`/`:claims-live`; merged conformance is revalidated on v0.3.2.
