#include "dtessl/solver.hpp"
#include <fstream>
#include <iostream>
#include <sstream>

namespace {
using namespace dtessl;
using Profile = SolverExplorationProfile;
using Status = ClaimSolveStatus;
constexpr Profile profiles[]{Profile::SingleTransition, Profile::OpenEvent,
                             Profile::AtomicTransitionBag, Profile::AtomicEventBag};

void require(bool ok, std::string_view message) {
  if (!ok) throw Error(std::string(message));
}

std::string fixture(const std::string& dir, const std::string& file) {
  std::ifstream input(dir + "/" + file);
  require(input.good(), "fixture not found");
  std::ostringstream out;
  out << input.rdbuf();
  return out.str();
}

template<class Test>
void reject(Test attempt, std::string_view message) {
  try {
    attempt();
  } catch (const Error&) {
    return;
  }
  throw Error(std::string(message));
}

// Each state has an earlier edge to Done. The prefix, both cycle edges
// and the loop entry must survive branching and a previous bounded search.
void check_branching_lasso(SolverEncoding encoding) {
  const auto program = parse(R"(state Root @ sys initial:
  done: bool = false
state Waiting @ sys:
  done: bool = false
state Pending @ sys:
  done: bool = false
state Done @ sys:
  done: bool = true
transition Finish():
  case root (Root @ sys) -> (Done @ sys):
    where:
      true
  case wait (Waiting @ sys) -> (Done @ sys):
    where:
      true
  case pending (Pending @ sys) -> (Done @ sys):
    where:
      true
transition Go():
  case enter (Root @ sys) -> (Waiting @ sys):
    where:
      true
  case forward (Waiting @ sys) -> (Pending @ sys):
    where:
      true
  case back (Pending @ sys) -> (Waiting @ sys):
    where:
      true
procedure P @ sys:
  initial (Root @ sys)
Claim Completes @ procedure P:
  eventually(done)
)");
  const auto other = encoding == SolverEncoding::DenseIds
      ? SolverEncoding::ReferenceStrings : SolverEncoding::DenseIds;
  Solver solver(program, encoding);
  SolverLimits small;
  small.max_embeddings = 2;
  require(solver.verify_claim("Completes", small).status == Status::BoundedVerified,
          "a truncated branch fabricated a cycle");
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto result = solver.verify_claim("Completes");
    const auto& path = result.counterexample;
    require(result.witness_kind == CounterexampleKind::Lasso && result.loop_start == 1U &&
                path.size() == 4 && path[1].transition == "Go.enter" &&
                path[2].transition == "Go.forward" && path[3].transition == "Go.back",
            "branching lasso selected the wrong predecessor or closing edge");
    require(validate_counterexample(program, "Completes", {}, result, other).rounds.size() == 3,
            "branching lasso did not replay across encodings");
    result.counterexample[2].transition = "Finish.wait";
    reject([&] { (void)validate_counterexample(program, "Completes", {}, result, other); },
           "accepted an edge from the wrong branch");
  }
}

void check_witnesses(const std::string& dir, SolverEncoding encoding) {
  using Kind = CounterexampleKind;
  const auto source = fixture(dir, "safety_counterexample.dtessl");
  const auto program = parse(source);
  const auto valid = Solver(program, encoding).verify_claim("NoFailure");
  const auto other = encoding == SolverEncoding::DenseIds
      ? SolverEncoding::ReferenceStrings : SolverEncoding::DenseIds;
  require(valid.witness_kind == Kind::Finite &&
              validate_counterexample(parse(source), "NoFailure", {}, valid, other)
                      .rounds.size() == 1, "finite witness failed across encodings");
  const auto corrupt = [&](auto mutate) {
    auto bad = valid;
    mutate(bad);
    reject([&] { (void)validate_counterexample(program, "NoFailure", {}, bad, encoding); },
           "accepted incorrect finite witness");
  };
  corrupt([](auto& r) { r.counterexample.pop_back(); });
  corrupt([](auto& r) { r.counterexample.front().depth = 1; });
  corrupt([](auto& r) { r.counterexample.back().depth = 9; });
  corrupt([](auto& r) { r.counterexample.back().inputs.clear(); });
  corrupt([](auto& r) { r.counterexample.back().embedding_digest.clear(); });
  corrupt([](auto& r) { r.counterexample.back().delta = {}; });
  corrupt([](auto& r) { r.counterexample.back().transitions.clear(); });
  corrupt([](auto& r) { r.counterexample.back().inputs.front().kind = OccurrenceInputKind::Event; });
  corrupt([](auto& r) { r.profile = Profile::OpenEvent; });
  corrupt([](auto& r) { r.effective_max_batch_size = 2; });
  corrupt([](auto& r) { r.limits.max_embeddings = 1; });
  corrupt([](auto& r) { r.claim = "other"; });
  corrupt([](auto& r) { r.violated_property = "other"; });
  corrupt([](auto& r) { r.solver_version = "0.0.0"; });
  corrupt([](auto& r) { r.source_digest.clear(); });
  corrupt([](auto& r) { r.witness_kind = Kind::Deadlock; });
  auto prefix = valid;
  prefix.counterexample.pop_back();
  reject([&] { (void)replay_counterexample(program, prefix, encoding); },
         "replay accepted a deleted Break transition");
  const auto changed = parse(source + "\n// different source revision\n");
  reject([&] { (void)validate_counterexample(changed, valid, encoding); },
         "accepted a witness for a different source");
  const auto cyclic = parse(fixture(dir, "eventually_counterexample.dtessl"));
  const auto loop = Solver(cyclic, encoding).verify_claim("Completes");
  require(loop.witness_kind == Kind::Lasso && loop.loop_start == 0U &&
              validate_counterexample(cyclic, loop, other).rounds.size() == 2,
          "lasso did not close at the original product");
  auto bad_loop = loop;
  bad_loop.loop_start = 1;
  reject([&] { (void)validate_counterexample(cyclic, bad_loop, encoding); },
         "accepted an incorrect loop boundary");
  bad_loop = loop;
  bad_loop.counterexample.pop_back();
  reject([&] { (void)validate_counterexample(cyclic, bad_loop, encoding); },
         "accepted a lasso without its closing edge");
  bad_loop = loop;
  bad_loop.loop_start.reset();
  bad_loop.witness_kind = Kind::Deadlock;
  reject([&] { (void)validate_counterexample(cyclic, bad_loop, encoding); },
         "accepted a live state as deadlock");

  // A true self-loop in the Embedding can change the product via an ensure.
  // Moving the loop to the initial state must then invalidate the witness.
  const auto ensuring = parse(R"(state S initial:
  done: bool = false
transition Tick():
  case wait (S) -> (S):
    ensure:
      eventually(done)
procedure P @ local:
  initial (S)
Claim Safe @ procedure P:
  always(not done)
)");
  auto pending = Solver(ensuring, encoding).verify_claim("Safe");
  require(pending.loop_start == 1U && pending.violated_property == "Tick.wait.ensure" &&
              validate_counterexample(ensuring, pending, encoding).rounds.size() == 2,
          "wrong ensure loop");
  pending.loop_start = 0U;
  reject([&] { (void)validate_counterexample(ensuring, pending, encoding); },
         "accepted loop with changed obligation history");
}

void check_candidate_budget(SolverEncoding encoding) {
  // The first probe rejects. A truncated suffix cannot prove deadlock,
  // even if exhaustive exploration would also find no admitted input.
  const auto blocked = parse(R"(state S initial:
  done: bool = false
transition Block(flag: bool):
  case off (S) -> (S):
    where:
      false
procedure P @ local:
  initial (S)
Claim Finish @ procedure P:
  eventually(done)
)");
  for (const auto profile : profiles) {
    SolverLimits cap;
    cap.profile = profile;
    Solver solver(blocked, encoding);
    auto genuine = solver.verify_claim("Finish", cap);
    require(genuine.witness_kind == CounterexampleKind::Deadlock &&
                validate_counterexample(blocked, genuine, encoding).rounds.empty(),
            "real initial deadlock was not confirmed");
    cap.max_round_candidates = 1;
    const auto partial = solver.verify_claim("Finish", cap);
    require(partial.status == Status::BoundedVerified && partial.coverage.candidate_limited &&
                partial.counterexample.empty(), "candidate limit fabricated a deadlock");
    genuine.limits = cap;
    reject([&] { (void)validate_counterexample(blocked, "Finish", cap, genuine, encoding); },
           "incomplete terminal enumeration was accepted");
  }
  // A positive guard must still observe the second Boolean value.
  const auto boolean = parse(R"(state S @ local initial:
  ok: bool = true
transition Check(flag: bool):
  case setflag (S @ local) -> (S @ local):
    where:
      flag
    set @ local:
      ok = not flag
procedure P @ local:
  initial (S)
Claim Safe @ procedure P:
  always(ok)
)");
  for (const auto profile : profiles) {
    SolverLimits scope;
    scope.profile = profile;
    const auto result = Solver(boolean, encoding).verify_claim("Safe", scope);
    require(result.status == Status::Counterexample &&
                result.coverage.input_domain_complete &&
                validate_counterexample(boolean, result, encoding).rounds.at(0)
                    .transitions.at(0).input.fields.at("flag").as_bool(),
            "ordinary bool did not enumerate both inputs");
  }
  const auto model = [](unsigned last) {
    return parse("state S @ sys initial:\n  ok: bool = true\n"
                 "transition Ping(i: int32[0:1:" + std::to_string(last) + "]):\n"
                 "  case go (S @ sys) -> (S @ sys):\n    where:\n      true\n"
                 "procedure P @ sys:\n  initial (S @ sys)\n"
                 "Claim Safe @ procedure P:\n  always(ok)\n"
                 "Claim Once @ procedure P:\n  count Ping <= 1\n");
  };
  SolverLimits limits;
  limits.profile = Profile::AtomicTransitionBag;
  const auto below = Solver(model(88), encoding).verify_claim("Safe", limits);
  require(below.status == Status::Verified && !below.coverage.truncated() &&
              below.explored_edges == 4094, "89-input bag should close");
  const auto above = Solver(model(89), encoding).verify_claim("Safe", limits);
  require(above.status == Status::BoundedVerified && above.coverage.candidate_limited &&
              !above.coverage.candidate_enumeration_complete &&
              above.explored_edges == 4096, "90-input bag should truncate");
  const auto ping = model(1);
  for (auto profile : {Profile::AtomicTransitionBag, Profile::AtomicEventBag}) {
    limits.profile = profile;
    Solver solver(ping, encoding);
    const auto twice = solver.verify_claim("Once", limits);
    require(twice.witness_kind == CounterexampleKind::Finite &&
                twice.counterexample.size() == 2 &&
                twice.counterexample.back().inputs.size() == 2 &&
                validate_counterexample(ping, "Once", limits, twice, encoding)
                        .rounds.size() == 1, "duplicate occurrences did not violate count");
    auto single = twice;
    auto& last = single.counterexample.back();
    last.inputs.pop_back();
    last.transitions.pop_back();
    last.transition = last.transitions.front();
    reject([&] { (void)validate_counterexample(ping, single, encoding); },
           "accepted one occurrence for a two-occurrence violation");
    auto wrong = limits;
    wrong.profile = Profile::OpenEvent;
    reject([&] { (void)validate_counterexample(ping, "Once", wrong, twice, encoding); },
           "accepted wrong exploration profile");
  }
}

void check_deadlines(SolverEncoding encoding) {
  const std::string model = R"(state Cold @ sys initial:
  done: bool = false
state End @ sys:
  done: bool = false
transition Start():
  case go (Cold @ sys) -> (End @ sys):
    where:
      true
procedure P @ sys:
  initial (Cold @ sys)
trace History:
  replay:
    inject Start() @ P -> Start.go
  capture closed:
    procedure (P)
Claim TraceDeadline @ trace History:
  within(2, done)
Claim Deadline @ procedure P:
  within(2, done)
Claim Immediate @ procedure P:
  within(0, done)
Claim Strong @ procedure P:
  until(true, done)
Claim Weak @ procedure P:
  weak_until(true, done)
Claim Safe @ procedure P:
  always(not done)
)";
  auto with_ensure = model;
  with_ensure.insert(with_ensure.find("procedure P"), "    ensure:\n      within(2, done)\n");
  const auto program = parse(model);
  const auto obligations = parse(with_ensure);
  with_ensure.replace(with_ensure.find("within(2"), 8, "within(0");
  const auto immediate = parse(with_ensure);
  const auto failed_ensure = Solver(immediate, encoding).verify_claim("Safe");
  require(failed_ensure.witness_kind == CounterexampleKind::Finite &&
              failed_ensure.violated_property == "Start.go.ensure" &&
              validate_counterexample(immediate, failed_ensure, encoding).rounds.size() == 1,
          "finite ensure was not confirmed");
  require(evaluate_named_trace(program, "History").at(0).status == ClaimStatus::Violated,
          "closed trace missed deadline");
  for (const auto profile : profiles) {
    Solver solver(program, encoding);
    SolverLimits limits;
    limits.profile = profile;
    for (const auto* name : {"Deadline", "Strong", "Immediate"}) {
      const auto failed = solver.verify_claim(name, limits);
      (void)validate_counterexample(program, name, limits, failed, encoding);
      require(failed.status == Status::Counterexample &&
                  failed.counterexample.back().depth ==
                      (std::string_view(name) == "Immediate" ? 0U : 1U),
              "strong obligation survived terminal path");
    }
    require(solver.verify_claim("Weak", limits).status == Status::Verified,
            "weak until was treated as a strong obligation");
    const auto ensure = Solver(obligations, encoding).verify_claim("Safe", limits);
    require(ensure.witness_kind == CounterexampleKind::Deadlock &&
                ensure.violated_property == "Start.go.ensure" &&
                validate_counterexample(obligations, ensure, encoding).rounds.size() == 1,
            "terminal ensure was ignored");
    auto fake = solver.verify_claim("Deadline", limits);
    fake.counterexample.pop_back();
    reject([&] { (void)validate_counterexample(program, fake, encoding); },
           "accepted a truncated path as a deadlock");
    limits.max_depth = 1;
    require(solver.verify_claim("Deadline", limits).status == Status::BoundedVerified,
            "depth cutoff became a terminal path");
    limits.max_depth = 8;
    limits.max_embeddings = 1;
    require(solver.verify_claim("Deadline", limits).status == Status::BoundedVerified,
            "storage cutoff became a terminal path");
  }
}

void check_boundaries(const std::string& dir, SolverEncoding encoding) {
  auto source = fixture(dir, "round_relation.dtessl");
  const auto clock = parse(source);
  const auto trace = evaluate_named_trace(clock, "History");
  require(trace.size() == 1 && trace[0].status == ClaimStatus::Violated &&
              trace[0].witness_round == 2, "second Tick must violate the trace");
  auto engine = Engine::from_procedure(clock, "P", encoding);
  for (int tick = 1; tick <= 2; ++tick) {
    require(engine.step_transition({"Tick", {}}).state.at("bad").as_bool() ==
                (tick == 2), "unexpected Tick state");
  }
  const auto pos = source.find("0 ~ Indirect");
  source.replace(pos, std::string("0 ~ Indirect").size(), "false");
  const auto unused = parse(source + "\nClaim LateGuard @ procedure P:\n  always(0 ~ Late)\n");
  const auto derived = parse(R"(state S @ sys initial:
  bad: bool = false
  domain_set: set<int> = {0}

relation Late(x: int):
  x in domain_set,
  round > 0

relation Later: relation int = Late
relation Alias: relation int = Later

transition Tick():
  case go (S @ sys) -> (S @ sys):
    set @ sys:
      bad = 0 ~ Alias

procedure P @ sys:
  initial (S @ sys)
Claim Safe @ procedure P:
  always(not bad)
)");
  // Alias sorts before both dependencies. Revisiting the same state must
  // still re-evaluate the enumerable relation at a different logical round.
  auto indirect = Engine::from_procedure(derived, "P", encoding);
  for (int tick = 1; tick <= 2; ++tick) {
    require(indirect.step_transition({"Tick", {}}).state.at("bad").as_bool() ==
                (tick == 2), "derived relation cached a time-dependent result");
  }
  const auto completes = parse(fixture(dir, "eventually_verified.dtessl"));
  for (const auto profile : profiles) {
    SolverLimits limits;
    limits.profile = profile;
    require(Solver(clock, encoding).verify_claim("Safe", limits).status ==
                Status::Inconclusive, "indirect time dependency missed");
    require(Solver(derived, encoding).verify_claim("Safe", limits).status ==
                Status::Inconclusive, "derived time dependency missed");
    Solver scoped(unused, encoding);
    require(scoped.verify_claim("Safe", limits).status == Status::Verified &&
                scoped.verify_claim("LateGuard", limits).status == Status::Inconclusive,
            "named time dependency must be scoped to references");
    Solver cache(completes, encoding);
    for (const auto cap : {1U, 2U, 1U}) {
      limits.max_embeddings = cap;
      const auto result = cache.verify_claim("Completes", limits);
      require(result.status == (cap == 1 ? Status::BoundedVerified : Status::Verified)
                  && result.counterexample.empty(), "storage truncation became deadlock");
    }
  }
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc != 3) return 2;
  for (const auto encoding : {dtessl::SolverEncoding::DenseIds,
                              dtessl::SolverEncoding::ReferenceStrings}) {
    const std::string_view suite = argv[2];
    if (suite == "boundaries") {
      check_boundaries(argv[1], encoding);
      check_deadlines(encoding);
    } else if (suite == "witnesses") {
      check_witnesses(argv[1], encoding);
    } else if (suite == "branching_lasso") {
      check_branching_lasso(encoding);
    } else if (suite == "budget") {
      check_candidate_budget(encoding);
    } else {
      return 2;
    }
  }
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
