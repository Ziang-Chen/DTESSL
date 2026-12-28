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
  require(evaluate_named_trace(program, "History").at(0).status == ClaimStatus::Violated,
          "closed trace missed deadline");
  for (const auto profile : profiles) {
    Solver solver(program, encoding);
    SolverLimits limits;
    limits.profile = profile;
    for (const auto* name : {"Deadline", "Strong", "Immediate"}) {
      const auto failed = solver.verify_claim(name, limits);
      require(failed.status == Status::Counterexample &&
                  failed.counterexample.back().depth ==
                      (std::string_view(name) == "Immediate" ? 0U : 1U),
              "strong obligation survived terminal path");
    }
    require(solver.verify_claim("Weak", limits).status == Status::Verified,
            "weak until was treated as a strong obligation");
    require(Solver(obligations, encoding).verify_claim("Safe", limits).status ==
                Status::Counterexample, "terminal ensure was ignored");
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
  const auto completes = parse(fixture(dir, "eventually_verified.dtessl"));
  for (const auto profile : profiles) {
    SolverLimits limits;
    limits.profile = profile;
    require(Solver(clock, encoding).verify_claim("Safe", limits).status ==
                Status::Inconclusive, "indirect time dependency missed");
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
  if (argc != 2) return 2;
  for (const auto encoding : {dtessl::SolverEncoding::DenseIds,
                              dtessl::SolverEncoding::ReferenceStrings}) {
    check_boundaries(argv[1], encoding);
    check_deadlines(encoding);
  }
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
