# Changelog

DTESSL uses `vMilestone.MajorFeature.MinorFeature`, not compatibility-oriented
Semantic Versioning. See `docs/VERSIONING.md`.

## Unreleased

- Add an optional weak-memory benchmark covering SC, TSO, restricted PSO,
  AArch64 and RVWMO. Generate both litmus assembly and native DTESSL
  models, check observed outcomes with herd7 and two Solver encodings,
  replay named traces, and compare search and scheduling policies.

## v0.4.14

- Expose verified route footprints and conservative conflict reports.
- Add budgeted lookahead DPOR with concrete commutation checks, backtracking
  and full expansion on probe exhaustion.
- Validate adjacent permutations for multi-instance groups. Support fair
  eventualities by reducing irreversible prefixes and retaining concrete
  cycles. Existing pair declarations remain valid.
- Add a three-writer example and exhaustive tests combining fairness,
  static and dynamic scheduling and symmetry. Rebuild C++ consumers
  for new fields in `SolverLimits` and `ClaimSolveResult`.

## v0.4.13

- Add ten [weak memory examples](examples/weak_memory/README.md) covering
  store buffers, fences, message passing, forwarding, independent readers
  and flush starvation.
- Add weak and strong fairness for transition families, including fair lasso
  construction and replay under the original query. Default search is unchanged.
- Add optional partial-order and symmetry reductions for [checked Boolean
  safety models](docs/SOLVER.md#checked-safety-reductions), with separate
  pruning counts. CLI JSON records the query options. Rebuild C++ callers
  for the extended `SolverLimits` and `ClaimSolveResult` layouts.
- Add independent checks over 4,096 fairness models and 256 symmetric models,
  alongside the existing 4,096-graph regression corpus.

### Internal architecture and build changes

- Store immutable type annotations in the AST. Keep the recursive type
  representation out of engine execution, trace replay and solver search.
- Separate route preparation from round commit, procedure injection and
  trace operations. Retain independent dense ID and string lookups.
- Split solver expansion, transition obligations and witness validation.
  Use parent edge indices for witness reconstruction and the active
  search stack for loop closure.
- Group related library sources in standalone CMake builds. Pass
  `-DCMAKE_UNITY_BUILD=OFF` for a separate compilation of each source file.

- Share the type grammar between declarations and expression arguments.
  Preserve finite declaration constraints and the two unary relation forms.
- Fix shadowing in lazy comprehensions. A quantifier or `select` can no
  longer change subsequent projections, and generator bindings stay out of
  consumer predicates and scores.
- Separate expression evaluation, collection visitors, relation algebra and
  action planning. Restrict the program header to the complete program and
  its indexes. Add an optional comparison of Release archive bytes, clean
  builds and incremental rebuilds in `tools/measure_build.py`.

- Share the lexer, declaration parser, lowering and verification pipeline
  between `parse` and `analyze_source`. Diagnose an unknown relation inside
  a conjunction or union at the offending identifier.
- Split collection, constructor, match and relation inference into private
  modules. Reuse enclosing type environments for sibling expressions and
  isolate bindings introduced by quantifiers, selections and match arms.
- Classify relation operations and properties once for verification,
  evaluation, backend feature discovery and search plan reporting.

- Store all transition branches in one ordered route table. Share verified
  bindings with candidate selection and keep only the current best proposal
  while still checking every enabled branch for errors.
- Reject a wildcard source with an unknown context at its source location,
  including when other branches of the same transition are valid.
- Split static verification into private passes. Preserve diagnostic order
  across parsing and source analysis. Propagate time dependencies during the
  same traversal that rejects recursive relation rules.

- Separate parsing, verification, typed evaluation and values. Keep the
  embedding API available through `solver.hpp`. Language analysis now checks
  every initial invariant, matching `parse`.
- Route named replay and live injection through one procedure runtime. Apply
  the same projected field selection to their snapshots. Preserve independent
  replay checks and the full input prefix for closed captures.
- Remove redundant compact pattern trees, registry copies and per-engine
  capture histories inside managed procedure instances.

## v0.4.12

- Add `validate_counterexample` with trusted Claim and limits. Rebuild the
  monitor product over a fresh replay, verify terminal input exhaustion or
  full product loop closure, and reject truncated or mismatched witnesses.
  Existing `replay_counterexample` callers receive the stricter checks.
- Record source SHA-256, solver version, exploration scope, cutoff reasons,
  violation target and loop entry. The CLI validates every counterexample.
  Add `--max-round-candidates=N`, `--json` and opt-in `--require-verified`
  exits 4 (bounded) and 5 (inconclusive). Default verdict exits are unchanged.
- Enumerate plain Boolean parameters as documented, preserving explicit
  subsets and both input kinds. Check 89/90-input candidate limits and
  91/92-node closure row limits. Validate every generated counterexample
  in the exhaustive graph suite.

## v0.4.11

- Follow indirect round reads through named rules and derived relations when
  checking whether a finite Embedding is sufficient for exploration.
- Preserve legal successor existence independently of the storage budget.
  Low-budget searches now agree with and without a pre-populated base graph.
- Treat pending `within` claims and transition obligations as failures at real
  deadlocks, including paths shorter than the deadline. Truncated searches
  retain their bounded status.
- Check all 4,096 three-state Boolean graphs against independent path oracles
  in each encoding. Add a native two-round time-dependency regression.

## v0.4.10

- Add explicit `SolverExplorationProfile` coverage (`single-transition`,
  `open-event`, `atomic-transition-bag`, `atomic-event-bag`) with bounded
  simultaneous round multiset exploration, CLI `--profile` / `--max-batch`
  controls, full round `OccurrenceInput` counterexample frames and production
  `replay_counterexample` verification.
- Share expanded base `EmbeddingExpand` snapshots and outgoing round edges
  across multiple `verify_claim` calls on one `Solver` instance while keeping
  `ClaimMonitor` and obligation histories isolated; allocate temporary search
  buffers from `ScratchPool`.
- Add constructive independent-slice verification to closed capture: populate
  `reduced_trace_artifact` and `independent_slice_replayable` only when a fresh
  replay of the selected causal closure reproduces every chosen route,
  read/write valuation, optimizer score and ActionPlan, and report
  counterfactual route interference explicitly when omitted inputs matter.
- Replace quadratic transitive closure, closure-based `acyclic`, nested-loop
  `join`/`compose` and quadratic relation-property scans with frontier BFS
  closure, linear 3-color DFS `acyclic` and indexed lookups; add thread-safe
  state-dependency memoization for enumerable/derived `RelationPlan`s.
- Extract private AST declarations into `src/internal_ast.hpp` so all 14 C++20
  implementation files compile as independent translation units without textual
  `#include "*.cpp"` unity inclusion or public ABI exposure.

## v0.4.9

- Fix relation-value `select` to reject only distinct rows tied at the final
  minimum lexicographic score. Temporary ties no longer hide a later unique
  minimum; enumeration, exact comparison and evaluation errors remain active.
- Recheck static type constraints on final owned field values after parallel
  writes merge, before committing the round. An out-of-domain union rejects
  atomically, including trace and causal-writer publication.
- Fix `weak_until` and `happens_before` lowering to avoid moving an operand in one function argument
  while reading it in another; preserve both operands on GCC as well as Clang.
- Add language-level regressions for both reference and dense runtime encodings.
- Clarify that checker exploration uses explicit single Transition inputs, and
  that chosen-route capture closure is not a proof of independent replay after
  deleting other inputs. Neither coverage nor capture guarantees are expanded.

## v0.4.8

- Add reusable, typed `do Name(parameters) @ context [contract]:` definitions.
  A named `do` expands only to the existing typed ActionPlan DAG and never
  invokes a host port inside DTESSL.
- Add closed effect-contract properties for fixed/inherited logical context,
  idempotency keys, consistent or nondeterministic result semantics, delivery,
  ordering, retry and replay. Contract keys are typed expressions evaluated
  canonically from the named-do parameters.
- Add TransitionRelation attachment syntax
  `<before,after> + DoName(arguments)`; grouped comma/pipe action algebra keeps
  its existing serial/parallel meaning. Inline `do:` remains anonymous sugar.
- Materialize the named-do identity and typed contract on every ActionPlan call
  so replay equality and backend negotiation cover effect semantics.
- Require `retry=safe` and `delivery=at_least_once` to have an idempotency key.
  Require nondeterministic results to use `replay=reinject`, which means inject
  a previously recorded typed outcome, never re-execute the physical effect.

## v0.4.7

- Make named state relations pure current-Embedding matcher templates. They
  may own state patterns and typed `where` predicates only.
- Move every after-Embedding, field update, temporal obligation and ActionPlan
  attachment back to Transition. The executable surface is now
  `RelationA, RelationB | RelationC -> target-state-set` plus transition-local
  `set/do/ensure`.
- Define comma between matcher templates as conjunction over the same immutable
  before Embedding, with pipe as alternative. Remove hidden intermediate
  Embeddings, stage updates, stage actions and relation-owned writes.
- Reject the v0.4.5/v0.4.6 named `<before,after>` relation spelling with an
  explicit migration diagnostic rather than preserving incorrect semantics.
- Expose `state-relation-template` and `transition-relation-match` Solver plans,
  a distinct `state-relation-templates` backend feature, and retain relation
  identity in the selected Transition path and replay.

## v0.4.6

- Make a relation header `@context` the default lexical and state-binding
  context for the whole block. Local states, fields, `before` and unqualified
  `set:` assignments inherit it; only cross-axis bindings need an explicit
  override.
- Define comma between named relations as relational composition and pipe as
  union, with comma binding more tightly: `R1, R2 | R3` is `(R1 ; R2) ∪ R3`.
- Evaluate every composition stage against the preceding stage's immutable
  intermediate Embedding, including guards, finite-domain assignments and
  invariants, then atomically commit only the final Embedding.
- Keep intermediate Embeddings as existential witnesses: they create no extra
  RoundId or trace occurrence. Stage-local ActionPlans are joined in serial
  order after a complete witness is selected.
- Add grouped relation expressions, bounded composition search-plan metadata,
  Solver execution through the ordinary Engine path and endpoint-only replay
  evidence.

## v0.4.5

- Add optional lexical `@context` to typed relation rules and derived plans.
  Unqualified state reads resolve within that context without creating
  authority or ambient mutable capture.
- Keep both compact rule projections as equal permanent syntax:
  `relation Name<x: T>: ...;` and `relation <x: T> ~ Name: ...;`.
- Add pure named Embedding before/after relations using the existing
  `<before-set,after-set>` route AST. Pure relations may contain `where` and
  logical successor `set`, but cannot own `do` or `ensure`.
- Add transition composition from named relations: `R1 | R2` is relation
  union, and `(R2 + do(...))` attaches typed ActionPlan lowering at the
  executable transition boundary.
- Preserve named relation identity in selected transition paths, search-plan
  metadata, trace/replay, contextual read sets and backend feature discovery.

## v0.4.4

- Add canonical TransitionRelation branches as
  `<before-state-set, after-state-set>` and `|` union. Singleton state sets may
  omit `{}`; composite sets are unordered conjunctive Embedding configurations.
- Add branch-local `[label=...]`, `[where=(...)]` and `[do=(...)]` extensions,
  while retaining block `where/set/do/ensure`. Both surfaces lower to the same
  verified route, Solver expansion, trace identity, replay and ActionPlan path.
- Make parameterless `transition Name:` legal. The transition name remains its
  default typed event and TransitionId.
- Expose `transition-relations` backend negotiation and a bounded,
  deterministic `transition-relation-union` search plan.
- Make `relation <A,B>` and `<a,b> ~ happens_before` the canonical ordered
  Product spellings. Parenthesized relation types and temporal pairs remain v0
  migration input.

## v0.4.3

- Add explicitly typed named derived `RelationPlan` declarations. Plans may
  depend on state fields and other plans through an acyclic dependency graph;
  they materialize only at a membership/algebra/collection boundary.
- Add `domain`, `range`, `product`, `identity`, `image`, `preimage` and
  `reflexive_closure` transformations.
- Add typed finite relation properties `subset`, `disjoint`, `functional`,
  `injective`, `reflexive`, `irreflexive`, `symmetric`, `antisymmetric`,
  `transitive`, `acyclic`, `equivalence`, `partial_order`, `left_total`,
  `surjective`, `bijective` and `total_order`; carrier-relative properties
  reject relation rows outside their explicit finite carrier.
- Add `Claim Name @ relation RelationName` as a first-class Property target;
  finite counterexamples reuse the existing EmbeddingExpand × ClaimMonitor
  product rather than a separate relation verifier.
- Freeze the higher-order boundary: canonical finite `RelationValue` rows may
  contain other `RelationValue`s, while environment-capturing `RelationPlan`s
  are not first-class values. Add nested codec/runtime examples and tests.

## v0.4.2

- Add general and single-line compact typed relation declarations. Membership
  executes their rule directly; finite generators are enumerated lazily only
  for `E/A`, `select`, collection consumers or relation algebra.
- Allow declared relations and lazy relation comprehensions to feed
  `project/join/compose/inverse/closure/union/intersection/difference` without
  first converting them to relation literals.
- Add lazy set/relation comprehensions with `:` separating projection from
  generators and parenthesized boolean filters. Multiple `name:` branches in
  one `{...}` form an unordered canonical union, not a Cartesian product.
- Make `<...>` the canonical tuple/pattern/update container and add composite
  runtime filtering such as `<a,b> ~ (a ~ Pa, b ~ Pb) ~ Pab`.
- Add compact pattern/update transitions and typed-class application sugar
  such as `ID<int>` / `ID<int>(worker)`. The canonical type application retains
  the generated type-argument tuple for future class declarations.
- Split private frontend AST and lazy relation semantics out of the parser
  implementation; both continue to feed the single verifier/evaluator/Solver
  path.

## v0.4.1

- Add named and anonymous recursive state `case` axes while keeping all
  behavior edges explicit in transition declarations.
- Add finite static constraints through `typetrait<T>`, `T{...}`, and inclusive
  integer range syntax, including bounded Solver parameter generation.
- Add canonical control/value `EmbeddingDelta` records with parent/child digest
  verification to runtime decisions and Solver witnesses.

## v0.4.0

- **Breaking correction:** capture closure is occurrence-owned, not
  procedure-owned. State, transition and procedure filters are seed relations;
  closed capture expands explicit causal predecessors by `OccurrenceId`, while
  procedure remains an optional label/grouping projection.
- Added temporal capture intervals with `eventually state(...)` and
  `eventually transition(...)`. Open intervals are pending, closed intervals
  without a witness are unresolved, and witnessed intervals retain the exact
  RoundId span from anchor through first witness.
- Added backend-neutral `TraceArtifact` replay for both free Engine traces and
  isolated RuntimeContext procedures. The artifact carries the complete typed
  input prefix needed to reproduce a selected occurrence interval;
  `ProcedureArtifact` is now only a compatibility projection.
- Added explicit active-state-axis producer edges to the occurrence DAG.
  Transition topology now preserves Embedding continuity even when a later
  edge reads no value field; field writer edges remain an additional source of
  causality.
- Refreshed the REPL on the same production parser and runtime APIs: `:step`
  admits exact free transition occurrences, trace views show occurrence IDs,
  causal predecessors, temporal intervals and typed artifact rounds, and
  `:replay-artifact` invokes the generic `TraceArtifact` replay authority for
  declared or live Engine traces.
- Expanded `occurrence_capture.dtessl` into a copyable REPL demo proving that a
  free Engine needs no procedure owner and that a later same-procedure
  occurrence remains outside the witnessed temporal interval.

- Attached a complete immutable `OccurrenceInput` to every accepted decision
  at its causal RoundId: admission kind, requested symbol, normalized Event,
  typed fields and target procedure/context.
- Trace decisions now retain before/after typed state snapshots; procedure
  RoundId frames retain their admitted inputs, and `captured_round_at` provides
  exact global-round lookup alongside procedure-frame lookup.
- Clarified and enforced the boundary that `$port` is an outbound ActionPlan
  call whose evaluated arguments/context are traced, never an ambient host
  variable or live-memory read.
- Added unified declaration extensions on `state`, `transition` and
  `procedure`, including `[capture=Trace/Session | Other/default]` and the
  existing transition optimizer in the same bracket grammar.
- Distributed capture annotations now aggregate into trace instances. A state
  seed observes entry and exit, a Transition family seed includes named cases,
  and state/path/procedure seeds use OR semantics through one typed capture
  relation matcher.
- Closed capture now expands matched runtime occurrences to their actual
  occurrence/causal closure; distributed-only traces remain projected and
  non-replayable unless an explicit closed trace template supplies that mode.
- Unified transition guards, state invariants, transition ensures and named
  Claims under one typed Property truth/disposition core. Their formulas and
  monitor compiler are shared while false remains explicitly mapped to
  disable, reject, violation or counterexample behavior.
- Split volatile frontend parsing from stable instantaneous semantics, finite
  trace semantics, incremental monitor semantics, Solver exploration and
  backend negotiation without creating duplicate semantic pipelines.
- Changed the on-demand Product representation to retain one executable Engine
  snapshot per unique Embedding. Product nodes now reference that base snapshot
  and carry only monitor/obligation/path state; CLI metrics expose the invariant.
- Added one recursive `StateSchema` AST shared by general block and compact
  single-line state syntax. `,` is product, `|` is choice, and `A(B)` is nested
  state containment; typed values and local invariants may occur recursively.
- Added recursive structural transition patterns such as
  `Scheduler(Phase.Running.Stage.Reserving, Health.Healthy)`, with verified
  ancestor expansion and stable canonical paths.
- Renamed the dynamic semantic object to `Embedding` and the reachable graph to
  `EmbeddingExpand`. Added `RawKeyMap` as semantic-path-to-raw-vector-offset
  lowering metadata; exact raw content, not a digest, owns node identity.
- Unified relation satisfaction as `subject ~ relation-expression`, including
  tuple subjects and recursively nested `,` AND / `|` OR. Prefix `~` relation
  types and literals remain compatibility-only.
- Unified equality, ordering and membership under the typed `RelationMatch`
  AST/evaluator used by guards, invariants, trace predicates and ClaimMonitor
  atoms; arithmetic/boolean Binary nodes no longer hide comparison semantics.
- Added trace-domain relation syntax `(a, b) ~ happens_before` and a distinct
  `TraceRelationMatch` AST case. `before(a,b)` enters the same node; finite
  traces evaluate nested formulas directly and Solver lowering rejects an
  unsupported future nesting as `inconclusive`.
- Added recursive parser, type/invariant validation, runtime, Solver, feature,
  compact/general example and hostile-shape tests.

## v0.3.5

- Replaced the two ad-hoc Claim cases with one typed temporal AST and
  deterministic `ClaimMonitor` compiler for `always`, `eventually`, `until`,
  `within` and `since`.
- Added standard derived predicates `never`, `before` and `weak_until`; they
  lower to the five core operators before Solver execution.
- Added explicit `Claim name @ trace|state|procedure Target` bindings and
  optional multi-context scope declarations while retaining legacy `@ Trace`
  input compatibility.
- Added finite-trace evaluation including logical Round 0 and on-demand
  `EmbeddingExpand × ClaimMonitor` exploration with immediate, deadlock and lasso
  counterexamples. `since` uses recurrence bits and `within`/count use bounded
  monitor counters instead of retaining trace prefixes.
- Added procedure-local anonymous `(source-set)->(target-set)` automaton edges.
  They lower into the same verified Transition AST and are explored only for
  their owning procedure.
- Added transition `ensure` temporal obligations. They activate after a
  selected edge and participate in the Product automaton; they never predict
  the future to enable runtime execution.
- Added Product/monitor metrics, temporal feature negotiation, runnable finite
  trace and procedure examples, positive and counterexample tests, and fixed
  `<` comparison parsing so it is not confused with constructor type arguments.

## v0.3.4

- Added `Solver` as the high-performance semantic layer between the verified
  frontend Program and execution/exploration backends.
- Separated static source `state` declarations from dynamic `Embedding`
  nodes, whose canonical binary encoding contains active locations and typed
  variable valuations.
- Added exact content-addressed Embedding deduplication and named the
  reachable directed transition graph `EmbeddingExpand`; witness parents remain
  paths through that graph rather than pretending it is a tree.
- Added dense context/state/transition/route IDs with the prior string/map
  matcher retained as a benchmark and semantic-parity baseline.
- Added bounded Claim counterexample search: `always` finds reachable violating
  Embeddings and `eventually` finds nonmatching deadlocks or lassos.
  Parameterized domains and count-monitor products report `inconclusive`.
- Added staged encoding benchmarks, four runnable Claim models, public Solver
  result/status APIs and CLI `bench` / `verify-claim` commands.

## v0.3.3

- Added semicolon-terminated, single-physical-line compact declarations for
  quick automata: `state`, `trans`, `procedure` and `trace`.
- Kept compact declarations as explicit source AST nodes, then lowered them
  directly into the existing typed state/transition/procedure/trace AST. There
  is no second parser, verifier, search loop or replay engine.
- Derived orthogonal state axes from transition-graph connectivity. In a
  compact procedure, the first listed state on each axis is initial and later
  names on that same axis are non-active model hints.
- Added inferred bool/int/rational/string state fields, comma-as-conjunction in
  compact `when`, explicitly declared `trans Name:` families, checked
  TransitionId injection, generated path identities and one-round procedure
  replay/capture.
- Added a runnable compact example plus execution, highlighting and invalid
  multiline-form tests.

## v0.3.2

- Added explicit transition optimization syntax
  `transition Name @ scope [optimized_score = expression](...)`.
- Relaxed the exactly-one-enabled-candidate rule only for transitions carrying
  an optimizer. Unannotated ambiguous transitions still reject the round.
- Scores are evaluated over each candidate's proposed after-state and must be
  exact `int` or `rational`; the greatest unique score wins.
- Equal greatest scores reject without state or RoundId commit, preserving
  deterministic replay.
- Added replay-visible optimization scope/score evidence, feature discovery,
  search-plan metadata, a runnable example and positive/tie/type-error tests.

## v0.3.1

- Split the implementation into `src/frontend.cpp` for lexing, parsing,
  typing and verification, and `src/runtime.cpp` for execution, procedure
  persistence, round semantics, replay, capture and search.
- Reduced `procedure` to exactly its initial context and initial orthogonal
  state combination. Starting a procedure enters DTESSL's runtime loop; an
  empty pending set is quiescence.
- Made `inject Transition(fields...) @ Procedure` a typed occurrence addressed
  by TransitionId. It adds work to the target procedure and never invokes an
  external search library, mutates state directly or selects a case.
- Made `transition Name(fields...)` the primary declaration form and retained
  `transition Name @ EventName(fields...)` only for the legacy open Event API.
- Added exact TransitionId/event-family dispatch indexes and an
  active-state-signature path index. Dynamic `where` evaluation now runs only
  for statically eligible indexed paths.
- Added optional replay assertion `-> Transition.case`; the backend still
  derives the selected case and rejects mismatches.
- Preserved one shared causal-DAG RoundId for all simultaneous injections,
  isolated per-procedure revisions and atomic all-procedure round commit.

## v0.3.0

- Added orthogonal typed state axes: every `@context` has exactly one initial
  state and the Engine exposes the complete active-state map.
- Added primary transition syntax `case (source-set) -> (target-set):` with
  conjunctive state sets, repeated alternative paths, atomic multi-axis commit
  and path-local `where`, `set @ context` and `do`.
- Added optional case names with stable `Transition.caseName` identities for
  path-selective dynamic capture and exact transition-count claims.
- Added finite source patterns `{A, B} @ context` and `_ @ context`; patterns
  expand to bounded executable alternatives, exact targets remain mandatory,
  and overlapping enabled paths fail as deterministic ambiguity.
- Retained legacy single-state `from/to/where/do` as v0 compatibility input.
- Added source-declared static typed EventTrace and dynamic `closed` or
  `projected` native Engine capture scoped by explicit `@context`.
- Static trace input is spelled `replay:`; one trace may declare replay followed
  by capture, while the reverse order is rejected.
- Source replay accepts `Event(...) @ Procedure` typed context injections and
  independently supports `Transition.case(...) @ Procedure` search assertions.
  Both re-enter ordinary matching; an assertion can verify but never command a
  transition path.
- Added typed procedure-local `inject` admission with static `when` topology and
  dynamic `where` predicates.
- Added public persistent `RuntimeContext`, complete initial-state
  `ProcedureArtifact`, deterministic artifact replay and derived-path search
  expectations.
- Closed capture originally treated state/path/procedure filters as seeds and
  retained a conservative whole-procedure closure. That v0.3 behavior is
  explicitly superseded by the occurrence-owned v0.4 correction above.
- Added procedure-aware capture filters and immutable per-RoundId procedure
  frames, including idle rounds, with exact public lookup by procedure and
  RoundId.
- Separated causal RoundId, procedure revision and occurrence identity. All
  transitions in one dynamic-DAG layer share one RoundId regardless of runtime
  traversal order.
- Added compact multi-context updates with one `set:` block and
  `field = expression @ context` assignments; `set @ context:` remains accepted
  as v0 compatibility syntax.
- Added pure, total, non-recursive typed expression `function` declarations.
- Added `procedure` as a named automaton instance containing an initial context,
  initial orthogonal state set and context-admission rules. Global transitions
  still perform every state change.
- Added `Claim` with `always`, `eventually`, transition count bounds, logical
  implication and `satisfied/violated/pending` finite-prefix semantics.
- Added `traces`, `trace` and `claims` CLI commands plus REPL trace inspection
  and claim evaluation.
- Refreshed the REPL around Golden procedure semantics: persistent `:start` and
  typed `:inject`, same-RoundId multi-procedure injection, live runtime
  inspection, closed capture and complete artifact replay with re-derived
  decisions.
- Split declared `:trace`/`:claims` execution from legacy dynamic
  `:trace-live`/`:claims-live`, preventing an unrun Engine capture from
  masquerading as an empty procedure replay.
- Added `procedure_replay.dtessl`, demonstrating isolated persistent instances,
  atomic interleaved injection, complete capture, artifact replay and claims.
- Added composite scheduler/trace example, atomic state-set tests, pattern
  ambiguity rejection, projection-gap checks and CLI conformance tests.

## v0.2.3

- Added a public language-service API with UTF-8 byte ranges, syntax classes,
  stable diagnostic codes and versioned document snapshots.
- Syntax highlighting and diagnostics now run through the production lexer,
  parser and semantic verifier instead of an editor-only grammar.
- Added ordered, non-overlapping text edits plus an in-memory document store
  suitable for a future LSP transport adapter.
- Added `dtessl highlight` and an interactive `dtessl repl` workbench with
  multi-line insertion/replacement/deletion, undo/redo, load/save, history,
  verification, highlighting and persistent logical event execution.
- REPL event execution renders a colored decision card with state deltas,
  access sets, causal predecessors and the ActionPlan dependency graph.
- Added a dependency-free terminal line editor with arrow-key history and
  cursor navigation plus standard Ctrl-A/E/U/K/W/L/C/D editing controls.
- Added language-service and CLI highlighting acceptance tests.
- Added first-class `name T` declarations and canonical `T(atom)` values,
  distinct from human strings, newtypes and authority-bearing references.
- Added additive Canonical Value Format v1 tag `0f` for nominal logical names.
- Added compact relation types `~T`/`~(A,B)`, `~{...}` literals and `~`
  membership/binding in predicates, quantifiers and deterministic selection.
- Direct unary relations bind their element, enabling `~Worker` searches over
  named record fields without tuple `.0/.1`; legacy unary `relation<T>` keeps
  its tuple binding semantics during v0 migration.
- Added `[T]`, `[]` and `[value]` option syntax plus `[]`/`[binding]` exhaustive
  match patterns. Untyped empty options are rejected.
- Made list literals explicit as `list[...]` in canonical rendering while
  retaining the previous spelling as v0 input compatibility syntax.
- Made newline/indentation layout inert inside balanced delimiters, enabling
  readable multiline relation and record literals.
- Fixed self-referential tuple/type field projection assignments exposed by
  container-overflow sanitization.
- Added positive, negative, canonical-codec and CLI replay evidence in the
  `core_logic.dtessl` scheduler model.

## v0.2.1

- Added canonical, serializable `SemanticDescriptor v1` for model projections
  actively supplied by existing systems; no implementation or log inference.
- Added descriptor-to-DTESSL generation, line source maps, descriptor/source
  SHA-256 digests and structural coverage with classified gaps.
- Added generated-operational-mirror versus independent-assurance-model
  provenance without treating either self-assertion as proof.
- Added typed action-port declarations and static call argument verification.
- Added bounded native `DTESSL EventTrace` logical replay. It never consumes
  host runtime journals, snapshots or receipts and never re-executes physical effects.
- Added descriptor check/generate/source-map/manifest/run/replay CLI paths and
  conformance fixtures.

## v0.2.0

- First-class typed `tuple<T...>` and finite `relation<T...>` values with
  canonical row ordering, duplicate elimination, arity/row limits and additive
  canonical codec tags.
- Deterministic project, equijoin, binary composition, inverse, transitive
  closure, union, intersection and difference.
- Compact `E/A` quantifiers over sets and relations with standard empty-domain
  semantics.
- `select row in relation where predicate by lex(score...)` returning a typed
  option; equal complete scores for distinct rows are rejected as ambiguous.
- Typed static search-plan summaries expose operation, determinism, ambiguity
  policy, row bound and work bound without exposing the private AST.
- `dtessl plans` renders those summaries for backend/scheduler diagnostics.
- One-million-work and 4096-row deterministic runtime budgets; failure rejects
  the candidate round without logical state commit.
- Graph-model CLI replay, full algebra assertions, no-candidate/ambiguity/budget
  adversarial tests and canonical malformed-order corpus.

## v0.1.3

- Deterministic signed arbitrary-precision `int` with bounded source/runtime
  magnitude profiles and no host floating-point dependency.
- Normalized exact `rational` values with positive denominator, gcd reduction
  and canonical zero.
- Exact `+`, `-`, `*`, `/`, negation, comparison and mixed int/rational
  promotion; division by zero rejects the round before state commit.
- Additive canonical big-integer and rational tags while retaining every
  existing int64 golden byte.
- Public exact-numeric C++ API, backend feature negotiation and CLI support for
  integers beyond int64.
- Small-domain differential arithmetic, large-number identities, byte-golden,
  malformed/non-normalized codec and end-to-end replay tests.

## v0.1.2

- Nominal `newtype`, typed `record`, payload/no-payload `variant` and `enum`
  declarations with declaration-before-use verification.
- Structural `option<T>` and `result<T,E>` values with canonical full type
  identities.
- Record, variant, enum, newtype, option and result constructors in initial
  values and transition expressions.
- Record field projection and exhaustive variant pattern matching with static
  constructor, payload-binding and arm-result checks.
- Canonical value tags for records, variants and newtypes, including sorted
  record fields and bounded recursive decoding.
- Runtime, negative-verifier, canonical-roundtrip and sanitizer coverage.

## v0.1.1

- Recursive `list<T>`, `set<T>`, `map<K,V>` and `bag<T>` type syntax and initial
  values.
- Canonical generic collection values with deterministic set/map/bag ordering.
- Generic membership, existential search, count, set update and union merge.
- Recursive canonical codec tags with depth/cardinality/byte limits.
- Nested collection, execution, merge, roundtrip and malformed-order tests.

## v0.1.0

- Canonical value format v1 for bool, int64, string and `set<string>`.
- Minimal unsigned length encoding, sorted-set enforcement and full-input
  consumption.
- Explicit decoder limits for total bytes, string bytes and set cardinality.
- Roundtrip, byte-golden and hostile-input tests.

## v0.0.3

- Typed execution/monitor/exploration/formal-export projection identifiers.
- Typed language feature discovery from verified programs.
- Backend descriptors and deterministic compatibility negotiation.
- Explicit rejection of unsupported projections and missing features without
  exposing the private parser AST.
- CLI feature inspection for VM and provider integration diagnostics.

## v0.0.2

- Canonical event-bag ordering for parallel rounds.
- Static transition read/write sets.
- Stable decision IDs and causal predecessor sets derived from prior field
  writers, without same-round artificial ordering.

## v0.0.1

- First independent C++20 implementation.
- Indentation-sensitive parser and static type verifier.
- Typed states, invariants, event transitions and discrete logical time.
- Same-snapshot parallel transition batches with conflict rejection; simulation
  rounds do not impose a per-transition causal order.
- Deterministic finite-set predicates and existential search.
- Pure set updates with `insert` and `erase`.
- External call plans with labelled serial/parallel DAG composition.
- Deterministic state/action rendering and single-event replay check.
- Standalone CMake build, CLI, example and tests.
- Bounded reusable C++ scratch pool for future parser/search hot paths.
