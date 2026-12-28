# Solver semantic layer

`Solver` is DTESSL's high-performance semantic layer between the typed frontend
and execution, exploration or export backends:

```text
source -> frontend -> typed Program -> Solver -> backend
                                      |
                                      +-> EmbeddingExpand x ClaimMonitor
                                                   -> counterexample
```

The implementation follows the same stability boundary:

| File | Ownership | Expected change rate |
| --- | --- | --- |
| `type_ref.hpp` | immutable annotations, nominal declarations and runtime type checks | low |
| `type_model.hpp` | recursive type structure and finite domain representation | low |
| `expression_ast.hpp`, `expression_ast.cpp` | expression, action and temporal nodes and their builders | medium |
| `program_ast.hpp` | state, route, trace and procedure declarations | medium |
| `internal_ast.hpp` | complete private program layout and route indexes | low |
| `frontend.cpp` | shared public entry points and diagnostic classification | low |
| `lexer.cpp`, `lexer.hpp` | tokens, indentation, offsets and highlighting | medium |
| `parser.cpp`, `parser.hpp` | declaration order and common block grammar | medium |
| `type_parser.cpp`, `type_parser.hpp` | shared cursor, recursive type grammar, finite constraints and typed initial values | medium |
| `declaration_parser.cpp`, `expression_parser.cpp` | declarations, expressions, actions and temporal syntax | high |
| `state_parser.cpp`, `transition_parser.cpp`, `trace_parser.cpp` | schemas, transition branches, procedures, traces and Claims | high |
| `compact_parser.cpp` | compact declaration syntax | medium |
| `lowering.hpp`, `lowering.cpp` | schema expansion, relation composition and distributed captures | medium |
| `compact_lowering.cpp` | compact state axes, transition families, injections and traces | medium |
| `verifier.cpp` | pass order, invariant checks, traces and Claims | medium |
| `verification.hpp` | private pass interfaces | low |
| `type_system.cpp` | type identity, value checks and finite domains | low |
| `inference.hpp`, `expression_types.cpp` | type dispatch, names, operators, lexical scope and temporal typing | medium |
| `collection_types.cpp` | quantifiers, selection and comprehension bindings | medium |
| `constructor_types.cpp` | function calls, constructors, records and exhaustive matches | medium |
| `relation_types.cpp`, `relation_builtins.hpp` | algebra and property typing, shared classification of builtins | medium |
| `dependency_analysis.cpp` | reads, purity, relation and function graphs, cache eligibility | medium |
| `action_verifier.cpp` | action ports, named do contracts and route actions | medium |
| `program_index.cpp` | state IDs, aliases, raw keys, event and route indexes | low |
| `route_verifier.cpp` | state templates, branch expansion, binding and transition checks | medium |
| `environment.hpp`, `evaluation.hpp` | lexical environment, scoped bindings and collection visitors | low |
| `evaluator.cpp` | name resolution, expression dispatch and constructors | medium |
| `collection_evaluator.cpp` | quantifiers, selection, counts, comprehensions and set updates | medium |
| `action_plan.cpp` | named action expansion and canonical dependency ordering | low |
| `value.cpp` | Value construction, canonical ordering and text | low |
| `semantics.cpp` | instantaneous Property policy, relation matches, invariants and event validation | low |
| `relation_semantics.cpp` | lazy enumeration, predicate membership and private plan cache | low |
| `relation_algebra.cpp` | indexed joins, closure and relation properties | low |
| `round_preparation.cpp` | separate ID and string route lookup, guards, proposals and ranking | medium |
| `runtime.cpp` | Engine initialization, round admission, write merge, invariant checks and state commit | medium |
| `procedure_runtime.cpp` | procedure instances, injection and capture snapshots | medium |
| `trace_replay.cpp` | native and named replay, artifacts and independent slice verification | medium |
| `trace_claims.cpp` | claims over live and replayed traces | medium |
| `capture_semantics.cpp` | occurrence selection and procedure field projection | low |
| `trace_semantics.hpp`, `trace_semantics.cpp` | capture and monitor interfaces, finite trace-position and temporal interpretation | low |
| `monitor_semantics.cpp` | formula normalization and incremental ClaimMonitor | low |
| `solver.cpp`, `solver_product.hpp` | product search, witness prefixes and cycle detection | low |
| `solver_fairness.cpp` | fair component decomposition and closed walks | medium |
| `solver_dependencies.cpp` | conservative route footprints and conflicts | medium |
| `solver_dpor.cpp` | dynamic race probes and schedule backtracking | medium |
| `solver_reduction.cpp` | visibility, progress and symmetric group checks | medium |
| `solver_expansion.cpp` | input domains, round admission, terminal checks and cached base graph expansion | low |
| `solver_obligations.cpp` | time dependencies and transition monitors | low |
| `counterexample.cpp` | fresh replay and validation of submitted witnesses | low |
| `backend.cpp` | feature discovery and projection negotiation | low |

Value ordering and codecs compile without the AST. The private typed program
uses `embedding.hpp` for its raw key layout. The public `solver.hpp` continues
to include the embedding API. Only the solver consumes the search interface.
The AST owns immutable type annotations via `TypeRef`. Two independently
parsed annotations compare by structure, including finite domains and
direct relation row binding. The runtime and solver can check values or
enumerate finite domains without seeing the layout of `DataType`. Inference and
expression evaluation share expression nodes and the lexical environment.
Passes that read program indexes include `internal_ast.hpp`. The relation
cache stores its key comparison, bounds and lock in `relation_semantics.cpp`.
A missing memo disables caching.

### Parsing and type inference

`parse` and `analyze_source` run the same pipeline. The language service keeps
token highlights and classifies failures as lexical (`DTESSL1001`), syntax
or lowering (`DTESSL1002`), or verification (`DTESSL2001`). The parser
registers each type and state relation as it is declared, so later syntax
can reference it and the first error follows source order within each pass.
Lowering consumes declarations independently of the token cursor. Schemas
and named relation branches expand as they are parsed. Compact declarations
wait for the complete set of axes and families. Capture aggregation follows
compact lowering. Only the resulting program reaches verification.

Declarations and expression type arguments use the same recursive parser.
The caller selects the grammar site once. Fixed-width traits and finite
domain suffixes belong to declarations. Expression type arguments keep
their 64-level nesting limit. A unary `relation T` or `~T` binds a value of
type `T`, while `relation<T>` binds a one-column tuple.

Each inference call borrows the state, event, local and type environments.
Binders create a local copy for their own scope. Errors keep the innermost
available source location. Relation typing, evaluation and backend discovery
use the same operation and property names. Dense ID and reference string
route matching retain separate lookups.

### Preparing and committing a round

`RoundPreparation` reads the original engine and the verified program.
Dense lookup uses context and state IDs. Reference lookup reconstructs
the signature from context names and active state names. Both paths
construct every enabled proposal before deciding ambiguity or a score tie.
A prepared step borrows its route and request until the end of the call.
The engine merges writes and checks the resulting states before committing
the round. Capture projects the committed result.

### Evaluation and scope

Lazy comprehensions keep a private copy of the enclosing locals for the
duration of enumeration. State and event data stay shared. A quantifier
or `select` binds each yielded item in the consumer scope until the predicate
or score finishes. This restores shadowed names before the next projection,
including when a predicate exits early. For example, with event parameter
`x = 10` and `items = {1, 2}`, the domain of
`E x in {x + y: y in before.items}: x = 12` yields 11 and 12.
Conversely, a generator named `x` stays private when a consumer named `z`
reads the original event parameter.

Predicate evaluation has one typed route. Surface equality/order/membership
operators (`=`, `!=`, `<`, `<=`, `>`, `>=`, `in`, `~`) lower to the
`RelationMatch` AST family. Boolean nodes only compose those matches. Runtime
guards and invariants, finite trace checks, and ClaimMonitor atom evaluation all
call the same verifier and evaluator; EmbeddingExpand and ClaimMonitor do not
carry private comparison or membership implementations. Canonical ordering
used to index values and rank an explicit optimization score is an ordering
primitive, not a second predicate evaluator.

Every boolean or temporal use also enters one Property policy core. It separates
formula truth (`satisfied/violated/pending`) from operational disposition:
guards disable candidates, invariants reject successors, transition ensures
record violations, and Claims request counterexamples. `compile_property_monitor`
is shared directly by named Claims and transition ensures; an ensure is no
longer compiled by constructing a synthetic Claim declaration.

## Names and ownership

- A source `StateSchema` recursively composes product children, named or
  anonymous `case` choice axes, and typed value leaves. A `case` enumerates
  legal alternatives but creates no transition edge by itself.
- An `Embedding` is dynamic: the active location on each `@context` axis plus
  the current typed variable valuation.
- `EmbeddingExpand` is the reachable directed graph formed by expanding enabled
  transitions from Embeddings. Joins, back-edges and cycles are normal.
- A `ClaimMonitor` is the finite control state compiled from one typed temporal
  formula. `since` contributes recurrence bits, `within` contributes a bounded
  counter, and liveness operators contribute waiting/satisfied/rejected phases.
- The explored verification node is `(Embedding, ClaimMonitorState)`.
  EmbeddingExpand remains the base graph; history-sensitive monitor state is not
  smuggled into the source `state` declaration or Embedding digest.
- One `Solver` instance caches base `EmbeddingStore` graphs, executable
  `Engine` snapshots (one snapshot per unique base `Embedding`), and expanded
  outgoing round transitions keyed by target entry and exploration profile.
  Multiple `verify_claim` calls on the same `Solver` reuse the base graph
  without re-running transition admission or relation plans, while keeping
  history-sensitive `ClaimMonitorState` and `Product` nodes isolated per Claim.
  A product node records its first predecessor and the index of the
  corresponding outgoing edge. Only the edge stores the transition inputs,
  paths and delta. Cycle discovery reconstructs a loop from the active DFS
  stack, including its closing edge. Replay uses a fresh engine and the
  stateless admission routines, with no access to the search cache.
  Temporary multiset index buffers and cycle-detection color arrays allocate
  from `ScratchPool` and reset at phase boundaries.
- `RawKeyMap` maps recursive semantic control/value paths to offsets in the
  lowered raw embedding vector. It is representation metadata, not identity.
- `EmbeddingStore` canonically encodes and content-deduplicates nodes by exact
  raw bytes. Digest is evidence only and cannot merge nodes. Every witness edge
  stores a canonical `EmbeddingDelta`; insertion reapplies that patch to the
  parent and rejects it unless it reconstructs the exact child Embedding.
- A witness parent stored with an Embedding is only one discovery path used
  to print a counterexample. It does not turn EmbeddingExpand into a tree.

## Transition expansion

The verified Program owns stable context, state, transition and route IDs.
A `RouteId` indexes `Transition::routes` after expanding aliases, ancestors and
source wildcards. Each wildcard enumerates states in declaration order and
requires a known context. The first branch uses the same representation as
every later branch. Both indexes group routes by source contexts. Production
uses dense IDs and the reference matcher looks up strings independently.

A candidate borrows its transition and route from the immutable program.
Preparation borrows the input and owns the writes, proposed actions and
optional score. Selection compares one challenger at a time. It checks every
enabled route before reporting a tie or incompatible scopes, so construction
errors still abort the entire round. A higher score clears a previous tie.
Only the selected proposal supplies the occurrence and causal predecessors.

The Solver processes each Embedding in five steps.

1. finds candidate transition groups by TransitionId;
2. narrows routes by their source-context signature;
3. generates parameter values from enumerable static constraints, then
   evaluates dynamic `where` predicates and relation searches;
4. applies the unique route or explicit unique optimum to produce a successor;
5. inserts the successor Embedding into EmbeddingExpand by exact raw content.

The bounded explorer admits zero-parameter transitions and parameterized
transitions whose types have an enumerable static constraint: `bool`, a small
fixed-width `typetrait`, a payload-free enum trait, `T{...}`, or
`int[begin:stride:end]`. The enumeration profile is bounded by
`finite_domain_value_limit`. An unconstrained/infinite parameter, or a finite
domain above that operational limit, makes the result `inconclusive`, never a
proof. The generated values still pass through the same typed constraint,
`where`, relation, and invariant admission path as ordinary execution.
Likewise, a Claim, invariant or transition that observes `round` is
`inconclusive` until a finite logical-time component is explicitly included in
the product. The check follows named relation rules and derived expressions
transitively from executable expressions and the selected Claim. An unused
relation alone does not make a time-independent model inconclusive.

## Claim automata and results

The P0 temporal basis is `always`, `eventually`, `until`, `within` and `since`.
Ordinary predicate leaves use the same typed expression evaluator, quantifiers,
relations and pure functions as state invariants and transition `where` guards.
`never` and `weak_until` are frontend definitions lowered to that basis;
`before(p, q)` is compatibility sugar for `<p, q> ~ happens_before`. The
Solver has no duplicate search algorithm for these forms.

Trace relations form a distinct typed branch under the common relation model:
`<first, second> ~ happens_before` produces `TraceRelationMatch`, not an
instantaneous membership test. The monitor compiler canonically lowers it to
the temporal core. This keeps trace access out of the instantaneous evaluator
while preserving one syntax and one solver entrance. Unsupported nested future
fragments are explicitly `inconclusive`.

```text
never(p)          := always(not p)
before(p, q)      := until(not q, p and not q)  // strict; same-round is false
weak_until(p, q)  := until(p, q) or always(p)
```

They behave like a tiny typed temporal prelude. Ordinary `function` remains the
mechanism for naming pure state predicates; temporal formulas themselves are
not first-class runtime values.

- `always P` rejects the first reachable product state where `P` is false.
- `eventually P` rejects a waiting deadlock or a reachable waiting cycle.
- `P until Q` rejects `not P and not Q`, or a deadlock/cycle that postpones `Q`
  forever.
- `within(n, P)` uses a bounded monitor counter and rejects after `n`
  transition distances without `P`. Distance zero includes the current state.
  A maximal finite path ending earlier without a witness also fails, for both
  Claims and transition ensures. Weak until allows such a path while its left
  operand holds. A deadlock requires complete input enumeration and zero
  admitted rounds before storage limits are applied. Neither a depth cutoff
  nor discarded successors can establish a deadlock.
- `P since Q` uses `S' = Q or (P and S)` and therefore stores one bit per
  syntactic `since`, not the trace prefix.
- `count T <= n` is likewise a monitor counter in the Product key.

Trace claims use finite-trace semantics and include logical Round 0. Procedure
claims start from the procedure's declared initial Embedding and quantify
over admitted paths in the selected exploration profile. `Claim C @ state S` is a
local check and cannot discharge an unresolved future obligation. A
`Claim C @ relation R` checks the named RelationPlan at each explored
Embedding; changes to any typed state dependency therefore produce ordinary
Product edges and reproducible counterexamples.

Transition `ensure` clauses compile through the same ClaimMonitor builder. An
occurrence activates its obligation on the successor state. This is not a
runtime guard: execution never predicts a future state to decide whether a
transition is enabled. Repeated identical pending obligations coalesce to the
oldest (and therefore strongest) bounded deadline.

The Product graph is generated on demand. Immediate rejected states provide
finite counterexamples; waiting liveness states use cycle detection and return
a prefix plus a closing cycle edge. A result is `verified` only after complete
finite closure over the selected input alphabet described below. `bounded-verified` means no counterexample was found within the
configured Product-state/depth bounds.

The CLI reports `embeddings`, `product`, and `snapshots` separately. It is
normal for `product > embeddings` when the same logical state is reached with
different monitor histories; the storage invariant is
`snapshots == embeddings`.

The currently compiled deterministic monitor fragment admits a future operator
whose operands are state/past predicates, with arbitrary boolean and `since`
nesting inside those operands. Unsupported future-under-future nesting returns
`inconclusive`; it is never approximated as true.

The Solver proposes logical decisions only. Runtime procedure persistence,
capture/replay and ActionPlan production remain in the language runtime;
physical effects, authority and receipts remain with the host.

## Executable exploration profiles

`SolverLimits` and `dtessl verify-claim` declare an explicit
`SolverExplorationProfile` so every `verified`, `bounded-verified` or
`counterexample` result carries its exact input alphabet and concurrency scope:

- `single-transition` (default): expands one explicitly named
  `TransitionInput` per edge over supported finite parameter domains.
- `open-event`: dispatches one open `Event` per edge across all transition
  families sharing that event name (plus procedure-local anonymous edges when
  verifying a procedure). Unannotated multi-family competition or tied
  `optimized_score` values stop expansion as `inconclusive` rather than
  silently passing.
- `atomic-transition-bag`: explores simultaneous atomic round multisets of size
  `1..max_batch_size` (default `2`) over guard-enabled `TransitionInput`s
  against one immutable before-snapshot, rejecting conflicting writes or
  post-merge domain/invariant failures through the production round reducer
  and exposing concurrent read/write hazards or joint-invariant transitions.
- `atomic-event-bag`: explores simultaneous atomic round multisets of size
  `1..max_batch_size` over open `Event`s.

When candidate multiset combinations at an Embedding exceed
`max_round_candidates`, a counterexample-free search returns `bounded-verified`,
never `verified`. Every counterexample frame records the full round
`OccurrenceInput` batch and can be independently replayed and checked against
the production `Engine` via `replay_counterexample`.

## Transition fairness

DTESSL keeps scheduling unrestricted by default. Fairness is an explicit
assumption on infinite executions of one query. It leaves finite failures,
deadlocks, bounded deadlines, runtime dispatch and replay semantics intact.

| CLI flag | C++ list in `SolverLimits` | Requirement on a repeating loop |
| --- | --- | --- |
| `--weak-fair=Flush` | `weak_fair` | If enabled at every loop source, Flush must occur on a loop edge. |
| `--strong-fair=Flush` | `strong_fair` | If enabled at any loop source, Flush must occur on a loop edge. |

A name identifies an in-scope transition family. Multiple distinct names
conjoin their requirements. Unknown names, route labels, duplicate names and
state-only queries with assumptions are errors. Enabled means that at least
one round admitted under the chosen profile includes that family. This
includes edges that leave the pending part of the graph. A state-preserving
occurrence counts. Parameter values, individual routes and different members
of a batch do not receive separate scheduling guarantees.

For each pending eventuality or strong until, including transition obligations,
the Solver examines strongly connected components of waiting product states.
It uses complete round admission at each loop source. An internal occurrence
satisfies its assumption if the walk visits that edge. A missing weak action
needs a disabling vertex on the walk. For a missing strong action, remove all
enabling vertices and recompute components since a fair subcycle may remain.
Paths inside a component connect the required edges and disabling vertices.
The result may visit a vertex more than once before closing the loop.

Independent replay enumerates rounds afresh at each loop source. It checks
the mask for the edge into the next frame, including the closing edge.
An occurrence on the prefix cannot discharge a loop requirement. An unknown
input domain or candidate truncation cannot establish a fair loop from
incomplete admission. The usual coverage and budget rules still apply.

```sh
build/dtessl verify-claim examples/weak_memory/flush_intermittent.dtessl Drains --weak-fair=Flush
build/dtessl verify-claim examples/weak_memory/flush_intermittent.dtessl Drains --strong-fair=Flush
```

The first returns a validated lasso. The second verifies under the stronger
assumption. See the [litmus suite](../examples/weak_memory/README.md) for the
continuous case and the memory propagation rules.

## Checked safety reductions

Since v0.4.14 the same checked fragment also supports fair liveness.
Use a single-transition procedure query, a single flat state of unconstrained
Boolean fields and a history-free `always` or `eventually` predicate.
Transitions must have one global parameterless self-route, with total local
Boolean guards and assignments. Invariants, scoring, effects, relation
constraints, local transitions, transition obligations and temporal history
remain outside this reduction fragment. Unsupported requests are errors.
Reduced graphs are query-local and never populate the shared cache.

### Dependencies and dynamic scheduling

`dtessl dependencies file.dtessl` exports `dtessl.dependencies.v1` for
verified programs, including models outside the reduction fragment. The
C++ API is `transition_dependencies(program)`. Each route carries the
verifier's read and write keys, control slots denoted by `@context`, and
conservative barriers. Same-family dispatch, write/read and write/write
intersections imply conflicts. A barrier on either side implies a conflict
even when the listed keys differ. This scheduling information does not
authorize batching, remove guards or establish property visibility.

- `--por` keeps the static test. A selected invisible action must take a
  private flag from false to true permanently. Every other action must
  either require such a flag or be independent of the selected action.
  The test includes disabled transitions.
- `--dpor` selects conservative lookahead DPOR. At each branch, seed a
  backtrack set with an enabled invisible action making irreversible
  progress. Explore concrete prefixes avoiding the set, memoizing exact
  states. For potential conflicts run both orders and compare admission
  and exact successor states. A failed diamond adds the first choice of the
  racing prefix to the branch's backtrack set and restarts the check.
  If that choice lacks invisibility or progress, retain the full branch.
  No optimal trace-count guarantee is made.
- `--max-dpor-probes=N` bounds the total number of postponed prefix edges
  tested per query (default 16,384). On probe exhaustion or incomplete
  lookahead retain all admitted choices. Probe states are temporary and
  excluded from `explored.embeddings`. A probe may enumerate multiple
  candidates, so fewer stored states need not mean less CPU time. Regular
  depth, candidate and embedding limits still control the verdict.

When no race remains, every selected step stays enabled across a postponed
prefix and can move to its front without changing the observed predicate.
The selected steps strictly increase the count of private flags permanently
set. Thus a cycle cannot consist solely of reduced steps. For eventualities
an infinite path might postpone all selected actions. The static test then
also requires irreversible progress for potentially preceding actions.
Dynamic lookahead checks this on every postponed edge. A cyclic alternative
forces full expansion. Consequently reductions reorder only a finite prefix
on infinite executions.

### Symmetric instances and fairness

`--symmetry-group=a0,b0:a1,b1:a2,b2` declares three rows of a common
layout. Equivalent C++ input is `limits.symmetry_group = {{"a0","b0"},
{"a1","b1"},{"a2","b2"}}`. Legacy `--symmetry=x:y` pairs specify two rows
jointly. Use only one format. Fields must be distinct, local and disjoint.
Each adjacent row exchange must preserve initialization, the predicate and
the multiset of guard/update rules classified by fairness (none, weak or
strong). These exchanges generate the full symmetric group on the rows.
Associative Boolean conjunctions and disjunctions are normalized. A valid
but structurally different symmetry can be rejected.

Sorting fixed-width row values and retaining all ungrouped values gives an
exact orbit key without enumerating permutations. Each retained state and
its incoming edge are concrete. Under `eventually`, only a strictly
rank-increasing entry into an already represented orbit may be omitted.
Such an edge cannot lie on a cycle. Non-progressing edges retain their
concrete endpoints. The permutation preserves rank and the fair action
classes, so continuations still exist from the retained representative.
Enabledness for fair cycles is recomputed from all admitted rounds before
pruning. Independent replay checks the concrete prefix and cycle again.

```sh
build/dtessl dependencies examples/weak_memory/flush_three.dtessl
build/dtessl verify-claim examples/weak_memory/flush_three.dtessl Drains \
  --dpor --symmetry-group=queued0,visible0:queued1,visible1:queued2,visible2 \
  --strong-fair=Flush0 --strong-fair=Flush1 --strong-fair=Flush2 --require-verified --json
```

JSON `scope` records the fairness assumptions, `por`, `dpor`,
`max_dpor_probes`, `symmetry` and `symmetry_group`. The result and JSON
`explored` report `por_pruned_edges`, `dpor_pruned_edges`,
`symmetry_pruned_edges`, `dpor_probes`, `dpor_backtracks` and
`dpor_fallbacks`. Counts of skipped edges exclude their unexplored
descendants. Search order and which violations fit a fixed budget may
change. Recompile C++ consumers against the extended public structures.

## Counterexample validation and coverage (v0.4.12)

`ClaimSolveResult` records the exact input source SHA-256, DTESSL version,
requested `SolverLimits`, effective profile and batch size, coverage, violated
property, witness kind and optional zero-based loop entry. A comment or line
ending change produces a different source digest. This identifies the exact
input, without claiming semantic equivalence across edits.

For results supplied by another component, call the overload with a trusted
query, for example:

```cpp
dtessl::SolverLimits limits;
limits.profile = dtessl::SolverExplorationProfile::AtomicTransitionBag;
const auto result = dtessl::Solver(program).verify_claim("NoSwap", limits);
if (result.status == dtessl::ClaimSolveStatus::Counterexample) {
  const auto trace = dtessl::validate_counterexample(
      program, "NoSwap", limits, result, dtessl::SolverEncoding::ReferenceStrings);
}
```

The overload taking only a Program and result, and the existing
`replay_counterexample`, use the result's own Claim and limits. All three
return a `TraceResult` or throw `dtessl::Error`. The validator starts from
the declared entry, uses a fresh Engine and fresh monitors, checks the input
alphabet, occurrence batches, routes, embeddings, digests and deltas, and
checks the specific Claim or transition `.ensure` identified by the witness.
It never consumes the Solver graph or calls `verify_claim`. It shares the
production round reducer, monitor compiler and input generation rules with
the explorer. Independent small-graph path tests check the shared semantics.

| Kind | Required evidence |
| --- | --- |
| `finite` | The first violation is at the final frame. A zero-step witness requires a violation at the initial state. |
| `deadlock` | The obligation is pending and fresh enumeration of the terminal state completes with no legal round. Truncation cannot certify deadlock. |
| `lasso` | A nonempty cycle closes on the same exact Embedding, monitor and active obligation history. The reported liveness property remains pending at every loop position. |

Validation checks the witness for the supplied query. It does not certify
search statistics, shortest paths or positive verdicts. Search depth bounds
the expansion of discovered nodes. A lasso may traverse several already
discovered nodes after the prefix.

### CLI contract

```sh
dtessl verify-claim examples/claims/concurrent_swap_hazard.dtessl NoSwap \
  --profile=atomic-transition-bag --max-batch=2 --max-round-candidates=4096 \
  --require-verified --json
```

The CLI validates every counterexample before printing it. Normal text
remains the default. `--json` emits a single `dtessl.verify.v1` document,
also readable as YAML 1.2. Its `scope` contains effective bounds, `explored`
contains graph statistics and `coverage` reports the following:

- `input_domain_complete` records whether attempted expansions had enumerable
  input domains. `candidate_enumeration_complete` additionally requires
  complete candidate enumeration without dispatch errors. Both start false
  until an expansion is attempted. They describe the expansions performed,
  including on early exit after a violation.
- `depth_limited`, `embedding_limited` (base or product storage) and
  `candidate_limited` identify cutoffs. `truncated` is their disjunction.
  Only the verdict `verified` establishes the property within its scope.
- `witness` is null unless a counterexample was validated. Its frames include
  canonical input value text per field, occurrence identity and route names.
  Use the C++ result for full typed values and deltas. The JSON report is
  intended for automation and diagnosis.

| Verdict | Default exit | With `--require-verified` |
| --- | ---: | ---: |
| verified | 0 | 0 |
| counterexample | 3 | 3 |
| bounded-verified | 0 | 4 |
| inconclusive | 0 | 5 |

Invalid options, invalid models and witness validation errors use the CLI
error path (exit 1, diagnostic on stderr). A failing process alone does not
establish a counterexample.
