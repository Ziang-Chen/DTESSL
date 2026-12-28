#include "dtessl/dtessl.hpp"
#include "dtessl/language_service.hpp"

#include <iostream>

namespace {
using namespace dtessl;

void require(bool ok, const char* message) {
  if (!ok) throw Error(message);
}

void check_verification() {
  constexpr auto invalid = R"(state First @ left initial:
  total: int = 1
state Second @ right initial:
  total: int = 0
  invariant:
    total > 0
transition Tick():
  case stay (First @ left) -> (First @ left):
    where:
      true
)";
  const auto analysis = analyze_source(invalid, "test://second-invariant", 1);
  try {
    (void)parse(invalid);
  } catch (const Error& error) {
    require(std::string_view(error.what()).find("invariant failed in state 'Second'") !=
                std::string_view::npos,
            "fixture failed before the second initial invariant");
    require(!analysis.valid() && analysis.diagnostics.front().message == error.what(),
            "language service skipped the second initial invariant");
    return;
  }
  throw Error("parse skipped the second initial invariant");
}

void check_capture() {
  const auto program = parse(R"(state A @ left initial:
  x: int = 0
state B @ right initial:
  y: int = 3
transition Tick():
  case stay (A @ left) -> (A @ left):
    set:
      x = before.left.x + 1 @ left
procedure P @ system:
  initial (A @ left, B @ right)
trace View @ system:
  replay:
    inject Tick() @ P -> Tick.stay
  capture projected:
    state (A @ left)
trace All:
  replay:
    Tick.stay() @ P
  capture closed:
    procedure (P)
trace Static @ system:
  replay:
    inject Tick() @ P
)");
  RuntimeContext runtime(program);
  runtime.start("P");
  const auto round = runtime.inject({{"P", {"Tick", {}}}});
  const auto full = run_named_trace(program, "Static");
  require(full.mode == TraceCaptureMode::Static && full.root_context == "system" &&
              full.rounds.size() == 1 && full.rounds.front() == round &&
              full.replayable && full.independent_slice_replayable &&
              full.trace_artifact == full.reduced_trace_artifact,
          "plain replay lost its static mode, full round or replay artifacts");
  require(runtime.snapshot("All") == run_named_trace(program, "All"),
          "closed snapshots differ between live and named execution");
  const auto view = runtime.snapshot("View");
  const auto replay = run_named_trace(program, "View");
  for (const auto* trace : {&replay, &view}) {
    const auto& captured = trace->rounds.at(0);
    const auto& step = captured.transitions.at(0);
    require(captured.state.size() == 2 && captured.state.contains("left.x") &&
                captured.state.contains("P.left.x") && trace->final_state == captured.state &&
                trace->procedure_states.at("P") == step.state && step.state.size() == 1 &&
                step.before_state.size() == 1 && step.state.at("left.x").as_int() == 1,
            "projected capture retained an unselected context");
    require(!trace->replayable && !trace->trace_artifact &&
                !trace->reduced_trace_artifact && trace->procedure_history.empty() &&
                trace->procedure_artifacts.empty() && !trace->causal_gaps.empty(),
            "projected view retained replay authority");
  }
  require(view == replay, "projected snapshots differ between live and named execution");
}

void check_instances() {
  const auto program = parse(R"(state Counter @ counter initial:
  value: int = 0
transition Add(delta: int):
  case up (Counter @ counter) -> (Counter @ counter):
    where:
      delta > 0
    set:
      value = before.value + delta @ counter
  case reset (Counter @ counter) -> (Counter @ counter):
    where:
      delta = 0
    set:
      value = 0 @ counter
procedure P @ alpha:
  initial (Counter @ counter)
procedure Q @ beta:
  initial (Counter @ counter)
trace OnlyP:
  replay:
    inject Add(0) @ Q -> Add.reset | inject Add(2) @ P -> Add.up
    inject Add(3) @ Q
  capture closed:
    procedure (P)
trace Wrong:
  replay:
    inject Add(0) @ Q -> Add.up | inject Add(2) @ P -> Add.up
  capture projected:
    procedure (P)
)");
  RuntimeContext runtime(program);
  runtime.start("P");
  runtime.start("Q");
  require(runtime.snapshot().procedure_history.empty(), "started procedures acquired a fake frame");
  const auto add = [](std::int64_t delta) {
    return TransitionInput{"Add", {{"delta", Value(delta)}}};
  };
  (void)runtime.inject({{"Q", add(0)}, {"P", add(2)}});
  const auto before = runtime.snapshot();
  bool failed = false;
  try {
    (void)runtime.inject({{"P", add(7)}, {"Q", add(-1)}});
  } catch (const Error&) {
    failed = true;
  }
  require(failed && runtime.current_round() == 1 && runtime.snapshot() == before,
          "failure of Q partially committed P or its history");
  (void)runtime.inject({{"Q", add(3)}});
  const auto complete = runtime.snapshot();
  const auto& idle = captured_procedure_at(complete, "P", 2);
  require(idle.inputs.empty() && idle.procedure_revision == 1 &&
              idle.state.at("value").as_int() == 2 &&
              runtime.artifact("P").injections.size() == 1,
          "idle process changed revision, state or injections");
  const auto slice = run_named_trace(program, "OnlyP");
  require(slice == runtime.snapshot("OnlyP") && slice.rounds.size() == 1 &&
              slice.procedure_states.size() == 1 && !slice.final_state.contains("Q.value") &&
              slice.trace_artifact && slice.trace_artifact->rounds.size() == 1 &&
              slice.trace_artifact->rounds.front().inputs.size() == 2 &&
              slice.reduced_trace_artifact &&
              slice.reduced_trace_artifact->rounds.front().inputs.size() == 1 &&
              replay_trace_artifact(program, *slice.reduced_trace_artifact)
                      .procedure_states == slice.procedure_states,
          "full prefix or independently replayed slice drifted");
  try {
    (void)run_named_trace(program, "Wrong");
  } catch (const Error& error) {
    require(std::string_view(error.what()).find("different transition path for procedure 'Q'") !=
                std::string_view::npos,
            "wrong exception for hidden path mismatch");
    return;
  }
  throw Error("P's decision satisfied a hidden expectation for Q");
}

void check_routes() {
  const auto program = parse(R"(state A @ sys initial:
  score: int32[0:1:9] = 0
state B @ sys:
  score: int32[0:1:9] = 0
transition Pick @ Tick(high: bool, bad: bool) @ sys [optimized_score = sys.score]:
  case low (_ @ sys) -> (A @ sys):
    set:
      score = 2 @ sys
  case equal (A @ sys) -> (A @ sys):
    set:
      score = 2 @ sys
  case win (A @ sys) -> (B @ sys):
    where:
      high
    set:
      score = 8 @ sys
  case invalid (A @ sys) -> (A @ sys):
    where:
      bad
    set:
      score = 12 @ sys
)");
  const auto exercise = [&](SolverEncoding encoding) {
    Engine engine(program, encoding);
    const auto before = engine.values();
    const auto reject = [&](bool high, bool bad, std::string_view reason) {
      try {
        (void)engine.step(Event{"Tick", {{"high", high}, {"bad", bad}}});
      } catch (const Error& error) {
        require(std::string_view(error.what()).find(reason) != std::string_view::npos,
                "candidate construction or tie reported the wrong error");
        require(engine.current_round() == 0 && engine.values() == before &&
                    engine.current_states().at("sys") == "A",
                "failed selection changed live state");
        return;
      }
      throw Error("invalid candidate set committed");
    };
    reject(false, false, "ties multiple transitions");
    reject(true, true, "finite domain");
    reject(false, true, "finite domain");
    auto first = engine.step(Event{"Tick", {{"high", true}, {"bad", false}}});
    require(first.transition == "Pick.win" && first.optimized_score &&
                first.optimized_score->as_int() == 8 &&
                first.input.kind == OccurrenceInputKind::Event && first.input.symbol == "Tick" &&
                first.causal_predecessors.empty() && engine.current_states().at("sys") == "B",
            "a later maximum did not replace a tie cleanly");
    auto second = engine.step_transition({"Pick", {{"high", true}, {"bad", false}}});
    require(second.transition == "Pick.low" && second.optimized_score &&
                second.optimized_score->as_int() == 2 &&
                second.input.kind == OccurrenceInputKind::Transition &&
                second.input.symbol == "Pick" && second.input.event == "Tick" &&
                second.causal_predecessors.contains(first.id) && engine.current_states().at("sys") == "A",
            "wildcard route lost its target, input identity or causal predecessor");
    return std::pair{first, second};
  };
  require(exercise(SolverEncoding::DenseIds) == exercise(SolverEncoding::ReferenceStrings),
          "dense and reference route decisions differ");
}

void check_diagnostic(std::string_view source, std::size_t line, std::size_t column,
                      std::string_view expected, std::string_view code = "DTESSL2001") {
  const auto analysis = analyze_source(source, "test://verification", 1);
  try {
    (void)parse(source);
  } catch (const Error& error) {
    require(error.line() == line && error.column() == column &&
                std::string_view(error.what()).find(expected) != std::string_view::npos,
            "unexpected first diagnostic or location");
    require(!analysis.valid() && analysis.diagnostics.size() == 1,
            "language analysis must report the first error");
    const auto& diagnostic = analysis.diagnostics.front();
    require(diagnostic.code == code && diagnostic.message == error.what() &&
                diagnostic.range.start.line == line && diagnostic.range.start.column == column,
            "language analysis and parse disagree on the first error");
    return;
  }
  throw Error("parse accepted an invalid program");
}

void check_lowering() {
  constexpr auto source = R"(state A @ lane initial:
  value: int = 0
state B @ lane:
  value: int = 1
relation Ready @ lane:
  A
relation Zero @ lane:
  A [where=(value = 0)]
relation Busy @ lane:
  B
transition Move:
  (Ready, Zero | Busy) -> B @ lane:
    set @ lane:
      value = before.value + 1
)";
  const auto analysis = analyze_source(source, "test://lowering", 3);
  require(analysis.valid() && !analysis.highlights.empty(), "valid relation union rejected");
  const auto program = parse(source);
  const auto run = [&](SolverEncoding encoding) {
    Engine engine(program, encoding);
    const auto first = engine.step({"Move", {}});
    const auto second = engine.step({"Move", {}});
    require(first.transition == "Move.Ready_and_Zero" && second.transition == "Move.Busy" &&
                first.state.at("value").as_int() == 1 && second.state.at("value").as_int() == 2,
            "relation union lost branch order, state bindings or shared assignments");
    return std::pair{first, second};
  };
  require(run(SolverEncoding::DenseIds) == run(SolverEncoding::ReferenceStrings),
          "lowered relation decisions differ across encodings");
  check_diagnostic(R"(state A @ lane initial:
  value: string = "abc
)", 2, 19, "unterminated string", "DTESSL1001");
  check_diagnostic("state A;\ntrans A -> Z;\n", 2, 1,
                   "compact model references unknown state 'Z'", "DTESSL1002");
}

void check_inference_scopes() {
  std::string source = R"(state S initial:
  domain_set: set<int> = {1, 2}
  chosen: option<int> = some(2)
  matched: bool = false
transition Probe @ Probe(item: bool):
  from S
  to S:
    matched = (E item in before.domain_set: item = 2) and item and (match before.chosen { some(item) -> item = 2, none -> item })
)";
  require(analyze_source(source, "test://bindings", 1).valid(),
          "local bindings escaped their quantifier or match arm");
  const auto program = parse(source);
  for (const auto encoding : {SolverEncoding::DenseIds, SolverEncoding::ReferenceStrings}) {
    Engine engine(program, encoding);
    for (bool input : {true, false}) {
      const auto step = engine.step({"Probe", {{"item", input}}});
      require(step.state.at("matched").as_bool() == input,
              "an inner int binding replaced the outer bool parameter");
    }
  }

  // The inner arithmetic error must keep its own location through match,
  // boolean composition and assignment verification.
  source.replace(source.find("item = 2, none"), 4, "item + true");
  check_diagnostic(source, 8, 105, "arithmetic operators need exact numeric operands");
}

void check_type_syntax() {
  const std::string source = R"(state Types initial:
  nested: option<map<string,result<list<int>,bag<bool>>>> = none
  unary: option<relation int> = none
  legacy: option<relation<int>> = none
  product: [<int, [string]>] = []
  small: typetrait<int8>[0:1:3] = 1
transition Reset():
  from Types
  to Types:
    nested = none<map<string,result<list<int>,bag<bool>>>>()
    unary = none<~int>()
    legacy = none<relation<int>>()
    product = none<tuple<int, option<string>>>()
)";
  require(analyze_source(source, "test://types", 1).valid(),
          "declaration and constructor type syntax diverged");
  const auto program = parse(source);
  for (const auto encoding : {SolverEncoding::DenseIds, SolverEncoding::ReferenceStrings}) {
    Engine engine(program, encoding);
    const auto before = engine.values();
    require(engine.step({"Reset", {}}).state == before, "type identity changed on reset");
  }
  const auto replace_argument = [&](std::string_view type) {
    auto invalid = source;
    invalid.replace(invalid.find("~int"), 4, type);
    return invalid;
  };
  // A one-column tuple row differs from a unary direct row. Fixed-width
  // constraints remain declaration syntax, including inside a nested type.
  check_diagnostic(replace_argument("relation<int>"), 11, 5, "wrong type");
  check_diagnostic(replace_argument("int8"), 11, 18, "unknown nominal type 'int8'", "DTESSL1002");
  check_diagnostic(replace_argument(std::string(64, '[') + "int" + std::string(64, ']')),
                   11, 82, "type exceeds recursion depth limit", "DTESSL1002");
}

void check_type_identity() {
  // Same event, independently parsed signatures, different spellings.
  const std::string source = R"(state A initial:
  x: int = 0
state B:
  x: int = 0
transition Enter @ Tick(n: int[0:1:2], payload: option<tuple<int, bool>>):
  from A
  to B:
    x = n
transition Return @ Tick(n: int[0:1:2], payload: [<int, bool>]):
  from B
  to A:
    x = n
)";
  require(analyze_source(source).valid(), "equivalent nested signatures disagree");
  (void)parse(source);
  const auto reject = [&](std::string_view before, std::string_view after) {
    auto invalid = source;
    invalid.replace(invalid.rfind(before), before.size(), after);
    check_diagnostic(invalid, 9, 1, "event 'Tick' has inconsistent schemas");
  };
  reject("0:1:2", "0:1:3");
  reject("[<int, bool>]", "[<int, int>]");
}

void check_evaluation() {
  // The generator must see the event parameter on every resume. Neither the
  // first witness nor a previously scored row may shadow the next projection.
  const auto program = parse(R"(state S initial:
  items: set<int> = {1, 2}
  seen: bool = false
  first: bool = false
  outer: bool = false
  filtered: option<int> = none
  largest: option<int> = none
transition Probe @ Probe(x: int):
  from S
  to S:
    seen = (E x in {x + y: y in before.items}: x = 12) and x = 10
    first = (E x in {x + y: y in before.items}: x = 11) and x = 10
    outer = E z in {x: x in before.items}: z = 2 and x = 10
    filtered = select z in relation{x: x in before.items} where x = 10 by lex(0 - z)
    largest = select x in relation{x + y: y in before.items} where true by lex(0 - x)
)");
  for (const auto encoding : {SolverEncoding::DenseIds, SolverEncoding::ReferenceStrings}) {
    Engine engine(program, encoding);
    const auto step = engine.step({"Probe", {{"x", std::int64_t{10}}}});
    require(step.state.at("seen").as_bool(), "quantifier changed a later projection");
    require(step.state.at("first").as_bool(), "early exit leaked the first witness");
    require(step.state.at("outer").as_bool(), "generator variable leaked into the predicate");
    const auto& filtered = step.state.at("filtered").as_variant();
    require(filtered.constructor == "some" && filtered.payload.at(0).as_int() == 2,
            "generator variable leaked into the select filter");
    const auto& largest = step.state.at("largest").as_variant();
    require(largest.constructor == "some" && largest.payload.at(0).as_int() == 12,
            "select reused a previous row in its generator");
  }
}

void check_missing_relation() {
  check_diagnostic(R"(state A @ lane initial:
  value: int = 0
relation Ready @ lane:
  A
transition Move:
  Ready, Missing -> A @ lane
)", 6, 10, "unknown state relation 'Missing'", "DTESSL1002");
}

void check_unknown_wildcard() {
  constexpr auto source = R"(state A @ sys initial:
  value: int = 0
transition Move():
  case ok (A @ sys) -> (A @ sys):
    where:
      true
  case missing (_ @ unknown) -> (A @ sys):
    where:
      true
)";
  check_diagnostic(source, 7, 17, "unknown context @unknown");
}

void check_verification_order() {
  // Fix one error at a time. A later guard is checked before an earlier
  // assignment, and trace paths are resolved before running initial invariants.
  std::string source = R"(state A @ sys:
  value: int = 0
  invariant:
    1
transition Move():
  case write (A @ sys) -> (A @ sys):
    set:
      value = true @ sys
  case guard (A @ sys) -> (A @ sys):
    where:
      42
trace View:
  capture closed:
    transition (Move.missing)
)";
  const auto replace = [&](std::string_view from, std::string_view to) {
    source.replace(source.find(from), from.size(), to);
  };
  check_diagnostic(source, 1, 1, "exactly one initial state");
  replace("sys:", "sys initial:");
  check_diagnostic(source, 11, 7, "where clause in transition 'Move' must be bool");
  replace("42", "true");
  check_diagnostic(source, 8, 7, "assignment to 'value' has the wrong type");
  replace("value = true", "value = 1");
  check_diagnostic(source, 4, 5, "invariant in state 'A' must be bool");
  replace("    1", "    false");
  check_diagnostic(source, 12, 1, "unknown transition path 'Move.missing'");
  replace("Move.missing", "Move.guard");
  replace("    false", "    true");
  (void)parse(source);
  require(analyze_source(source, "test://repaired", 1).valid(),
          "repaired transition path failed verification");
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc != 2) return 2;
    const std::string_view suite(argv[1]);
    if (suite == "verification") check_verification();
    else if (suite == "capture") check_capture();
    else if (suite == "instances") check_instances();
    else if (suite == "routes") check_routes();
    else if (suite == "lowering") check_lowering();
    else if (suite == "inference_scopes") check_inference_scopes();
    else if (suite == "type_identity") check_type_identity();
    else if (suite == "evaluation") check_evaluation();
    else if (suite == "type_syntax") check_type_syntax();
    else if (suite == "missing_relation") check_missing_relation();
    else if (suite == "wildcard") check_unknown_wildcard();
    else if (suite == "verification_order") check_verification_order();
    else return 2;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
