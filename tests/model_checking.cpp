#include "dtessl/solver.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>

namespace {
using namespace dtessl;
using Status = ClaimSolveStatus;
using Profile = SolverExplorationProfile;

void check(bool condition, std::string_view text) {
  if (!condition) throw Error(std::string(text));
}

void rejected(auto attempt, std::string_view message) {
  try {
    attempt();
  } catch (const Error& error) {
    if (std::string_view(error.what()).find(message) != std::string_view::npos) return;
    throw;
  }
  throw Error("expected rejection containing " + std::string(message));
}

std::string load(const std::string& dir, const std::string& model) {
  std::ifstream file(dir + "/" + model + ".dtessl");
  check(file.good(), "missing example");
  std::ostringstream out;
  out << file.rdbuf();
  return out.str();
}

struct Runner {
  std::string dir;
  SolverEncoding encoding;
  SolverEncoding opposite;

  ClaimSolveResult expect(const Program& p, const Solver& solver, const std::string& claim,
                          Status status, const SolverLimits& scope = {}) const {
    auto r = solver.verify_claim(claim, scope);
    check(r.status == status && r.limits == scope, "wrong result for " + claim);
    if (status == Status::Counterexample) {
      (void)validate_counterexample(p, claim, scope, r, opposite);
    }
    return r;
  }

  void fairness() const {
    SolverLimits weak, strong;
    weak.weak_fair = {"Flush"};
    strong.strong_fair = {"Flush"};
    for (bool intermittent : {false, true}) {
      const auto p = parse(load(dir, intermittent ? "flush_intermittent" : "flush_continuous"));
      Solver solver(p, encoding);
      for (auto profile : {Profile::SingleTransition, Profile::OpenEvent,
                           Profile::AtomicTransitionBag, Profile::AtomicEventBag}) {
        weak.profile = strong.profile = profile;
        auto plain = strong;
        plain.strong_fair.clear();
        auto raw = expect(p, solver, "Drains", Status::Counterexample, plain);
        check(raw.witness_kind == CounterexampleKind::Lasso && raw.loop_start == 1U,
              "missing starvation loop after store");
        expect(p, solver, "Drains", intermittent ? Status::Counterexample : Status::Verified,
               weak);
        expect(p, solver, "Drains", Status::Verified, strong);
        expect(p, solver, "NoEarlyFlush", Status::Verified, strong);
        rejected([&] { (void)validate_counterexample(p, "Drains", strong, raw); }, "query");
        raw.limits = strong;
        rejected([&] { (void)validate_counterexample(p, "Drains", strong, raw); }, "fairness");
        expect(p, solver, "Drains", Status::Counterexample, plain);
      }
    }
    auto ensured = load(dir, "flush_continuous");
    ensured.insert(ensured.find("\ntransition Poll"),
                   "    ensure:\n      eventually(visible)\n");
    const auto obligation = parse(ensured);
    Solver ensuring(obligation, encoding);
    auto waiting = expect(obligation, ensuring, "NoEarlyFlush", Status::Counterexample);
    check(waiting.violated_property == "Store.step.ensure", "lost transition obligation");
    weak.profile = Profile::SingleTransition;
    expect(obligation, ensuring, "NoEarlyFlush", Status::Verified, weak);
    // Neither single self-loop satisfies both assumptions. A valid lasso
    // must use both edges, including the one closing the product loop.
    const auto loops = parse(R"(state S @ sys initial:
  done: bool = false
transition A():
  case go (S @ sys) -> (S @ sys):
    where:
      true
transition B():
  case go (S @ sys) -> (S @ sys):
    where:
      true
transition Finish():
  case go (S @ sys) -> (S @ sys):
    set @ sys:
      done = true
procedure P @ sys:
  initial (S @ sys)
Claim F @ procedure P:
  eventually(done)
Claim Safe @ procedure P:
  always(not done)
)");
    Solver solver(loops, encoding);
    SolverLimits mixed;
    mixed.weak_fair = {"A"};
    mixed.strong_fair = {"B"};
    auto both = expect(loops, solver, "F", Status::Counterexample, mixed);
    check(both.counterexample.size() == 3 && both.counterexample[1].transition == "A.go" &&
              both.counterexample[2].transition == "B.go",
          "missed compound fair walk");
    mixed.weak_fair.push_back("Finish");
    expect(loops, solver, "F", Status::Verified, mixed);
    expect(loops, solver, "Safe", Status::Counterexample, mixed);
    mixed.max_embeddings = 1;
    expect(loops, solver, "F", Status::BoundedVerified, mixed);
    expect(loops, Solver(loops, encoding), "F", Status::BoundedVerified, mixed);
    mixed.max_round_candidates = 2;
    expect(loops, solver, "F", Status::BoundedVerified, mixed);
    mixed.strong_fair.push_back("A");
    rejected([&] { (void)solver.verify_claim("F", mixed); }, "duplicate");
    mixed.strong_fair = {"Unknown"};
    rejected([&] { (void)solver.verify_claim("F", mixed); }, "in-scope");
    mixed.strong_fair = {"B.go"};
    rejected([&] { (void)solver.verify_claim("F", mixed); }, "in-scope");
  }

  void litmus() const {
    using Pairs = std::vector<std::pair<std::string, std::string>>;
    const auto trial = [&](std::string name, std::string claim, bool safe, Pairs pairs = {},
                           bool reducible = false) {
      const auto p = parse(load(dir, name));
      Solver solver(p, encoding);
      const auto status = safe ? Status::Verified : Status::Counterexample;
      const auto full = expect(p, solver, claim, status);
      const auto cached = solver.cached_base_embeddings();
      for (unsigned option = 1; option <= (pairs.empty() ? 1U : 3U); ++option) {
        SolverLimits limits;
        limits.partial_order_reduction = (option & 1U) != 0;
        if (option & 2U) limits.symmetry = pairs;
        const auto r = expect(p, solver, claim, status, limits);
        check(solver.cached_base_embeddings() == cached, "polluted full cache");
        check(r.explored_embeddings <= full.explored_embeddings, name + " grew");
        if (reducible && (option & 1U)) check(r.por_pruned_edges != 0, "POR inactive");
        if (option & 2U) check(r.symmetry_pruned_edges != 0, "symmetry inactive");
        if (reducible && option == 3U) {
          check(r.explored_embeddings < full.explored_embeddings,
                "combined reduction inactive");
          std::cout << name << " states=" << full.explored_embeddings << "->"
                    << r.explored_embeddings << " edges=" << full.explored_edges << "->"
                    << r.explored_edges << '\n';
        }
        if (!safe) {
          rejected([&] { (void)validate_counterexample(p, claim, {}, r, opposite); }, "query");
        }
      }
      const auto warm = expect(p, solver, claim, status);
      check(warm.explored_edges == full.explored_edges, "lost full graph");
      if (claim == "NoBothZero") expect(p, solver, "BothVisible", Status::Verified);
    };
    Pairs sb{{"x", "y"}, {"read0", "read1"}, {"r0", "r1"}};
    trial("sb_sc", "NoBothZero", true, sb);
    sb.emplace_back("issued0", "issued1");
    trial("sb_buffered", "NoBothZero", false, sb, true);
    trial("sb_fenced", "NoBothZero", true, sb, true);
    Pairs iriw{{"x", "y"},
               {"first0", "first1"},
               {"second0", "second1"},
               {"saw0", "saw1"},
               {"missed0", "missed1"}};
    trial("iriw_shared", "CoherentOrder", true, iriw);
    iriw.emplace_back("x0", "y1");
    iriw.emplace_back("x1", "y0");
    trial("iriw_split", "CoherentOrder", false, iriw, true);
    trial("mp_fifo", "Published", true);
    trial("mp_relaxed", "Published", false);
    trial("forwarding", "ReadYourWrite", true);
    trial("forwarding", "SameView", false);
  }

  // A four-vertex reference graph. Launches change only private gates.
  // Both gates can always be opened first, so projection onto x and y is
  // exact. Two four-bit guard tables specify 256 different programs.
  void reductions() const {
    const auto predicate = [](unsigned mask, std::string a, std::string b) {
      std::string guard = "(false";
      for (unsigned row = 0; row < 4; ++row) {
        if (!(mask & (1U << row))) continue;
        guard +=
            " or (" + (row & 1U ? a : "not " + a) + " and " + (row & 2U ? b : "not " + b) + ")";
      }
      return guard + ")";
    };
    unsigned failures = 0;
    for (unsigned bits = 0; bits < 256; ++bits) {
      std::ostringstream code;
      code << "state S @ sys initial:\n  x: bool = false\n  y: bool = false\n"
              "  left: bool = false\n  right: bool = false\n";
      for (bool first : {true, false}) {
        const std::string a = first ? "x" : "y", b = first ? "y" : "x";
        const std::string gate = first ? "left" : "right";
        const auto emit = [&](std::string name, std::string guard, std::string updates) {
          code << "transition " << name << a << "():\n  case go (S @ sys) -> (S @ sys):\n"
               << "    where:\n      " << guard << "\n    set @ sys:\n      " << updates
               << '\n';
        };
        emit("Launch", "not " + gate, gate + " = true");
        emit("Flip", gate + " and " + predicate(bits, a, b), a + " = not before." + a);
        emit("Copy", gate + " and " + predicate(bits >> 4U, a, b), a + " = before." + b);
      }
      code << "procedure P @ sys:\n  initial (S @ sys)\n"
              "Claim Safe @ procedure P:\n  always(not (x and y))\n";
      const auto p = parse(code.str());
      Solver solver(p, encoding);
      unsigned reachable = 1;
      for (unsigned pass = 0; pass < 3; ++pass) {
        for (unsigned v = 0; v < 4; ++v) {
          if (!(reachable & (1U << v))) continue;
          for (unsigned i : {0U, 1U}) {
            const unsigned own = (v >> i) & 1U;
            const unsigned peer = (v >> (1U - i)) & 1U;
            const unsigned row = own + 2U * peer;
            if ((bits & (1U << row)) || (own != peer && (bits & (16U << row)))) {
              reachable |= 1U << (v ^ (1U << i));
            }
          }
        }
      }
      const bool bad = (reachable & 8U) != 0;
      failures += bad ? 1U : 0U;
      for (unsigned mode = 0; mode < 6; ++mode) {
        SolverLimits limits;
        limits.partial_order_reduction = mode == 1 || mode == 3;
        limits.dynamic_partial_order_reduction = mode >= 4;
        if (mode == 2 || mode == 3 || mode == 5)
          limits.symmetry = {{"left", "right"}, {"x", "y"}};
        const auto r =
            expect(p, solver, "Safe", bad ? Status::Counterexample : Status::Verified, limits);
        if (limits.partial_order_reduction)
          check(r.por_pruned_edges > 0, "missed independent launch");
        if (mode == 2U) check(r.symmetry_pruned_edges > 0, "missed mirrored launch");
      }
    }
    check(failures > 0 && failures < 256, "degenerate oracle");
    std::cout << "reduction models=256 modes=6 mismatches=0 unsafe=" << failures << '\n';
  }

  void combined() const {
    // Three independent launches lead to a two-vertex graph. Enumerate
    // all graphs and exit masks. A bad infinite run recurs in {0}, {1}
    // or {0,1}. Check these three sets without calling the Solver.
    std::size_t queries = 0, lassos = 0, deadlocks = 0;
    for (unsigned edges = 0; edges < 16; ++edges) {
      for (unsigned exits = 0; exits < 4; ++exits) {
        std::ostringstream out;
        out << "state S @ sys initial:\n  a: bool = false\n  b: bool = false\n"
               "  c: bool = false\n  v: bool = false\n  done: bool = false\n";
        const auto emit = [&](std::string id, std::string guard, std::string update) {
          out << "transition " << id << "():\n  case go (S @ sys) -> (S @ sys):\n"
              << "    where:\n      " << guard << "\n    set @ sys:\n      " << update << '\n';
        };
        for (const std::string flag : {"a", "b", "c"}) {
          emit("Launch" + flag, "not " + flag, flag + " = true");
        }
        const std::string gate = "a and b and c and ";
        for (unsigned i = 0; i < 4; ++i) {
          if (edges & (1U << i)) {
            emit("Jump" + std::to_string(i), gate + (i < 2 ? "not v" : "v"),
                 i & 1U ? "v = true" : "v = false");
          }
        }
        const char* guards[]{"false", "not v", "v", "true"};
        emit("Grant", gate + guards[exits], "done = true");
        out << "procedure P @ sys:\n  initial (S @ sys)\nClaim F @ procedure P:\n  "
               "eventually(done)\n";
        const auto p = parse(out.str());
        Solver solver(p, encoding);
        for (unsigned fair = 0; fair < 3; ++fair) {
          const bool reach1 = edges & 2U;
          const bool dead =
              (!(edges & 3U) && !(exits & 1U)) || (reach1 && !(edges & 12U) && !(exits & 2U));
          const bool loop0 = (edges & 1U) && (!fair || !(exits & 1U));
          const bool loop1 = reach1 && (edges & 8U) && (!fair || !(exits & 2U));
          const bool both =
              reach1 && (edges & 4U) && (!fair || (fair == 1 ? exits != 3 : exits == 0));
          const bool failed = dead || loop0 || loop1 || both;
          for (unsigned mode = 0; mode < 6; ++mode) {
            SolverLimits opts;
            if (fair == 1) opts.weak_fair = {"Grant"};
            if (fair == 2) opts.strong_fair = {"Grant"};
            if (mode % 3 == 1) opts.partial_order_reduction = true;
            if (mode % 3 == 2) opts.dynamic_partial_order_reduction = true;
            if (mode >= 3) opts.symmetry_group = {{"a"}, {"b"}, {"c"}};
            auto r = expect(p, solver, "F", failed ? Status::Counterexample : Status::Verified,
                            opts);
            if (dead) {
              check(r.witness_kind == CounterexampleKind::Deadlock, "lost deadlock");
              ++deadlocks;
            } else if (failed) {
              check(r.witness_kind == CounterexampleKind::Lasso, "lost fair cycle");
              ++lassos;
            }
            if (mode % 3 == 2) check(r.dpor_pruned_edges > 0, "DPOR inactive");
            if (mode == 3) check(r.symmetry_pruned_edges > 0, "S3 inactive");
            ++queries;
          }
        }
      }
    }
    std::cout << "combined models=64 queries=" << queries << " lassos=" << lassos
              << " deadlocks=" << deadlocks << " mismatches=0\n";
    check(queries == 1152 && deadlocks && lassos, "incomplete combination coverage");
  }

  void group() const {
    const auto p = parse(load(dir, "flush_three"));
    Solver solver(p, encoding);
    SolverLimits opts;
    opts.symmetry_group = {
        {"queued0", "visible0"}, {"queued1", "visible1"}, {"queued2", "visible2"}};
    opts.dynamic_partial_order_reduction = true;
    auto weak = opts;
    weak.weak_fair = {"Flush0", "Flush1", "Flush2"};
    auto strong = opts;
    strong.strong_fair = weak.weak_fair;
    auto r = expect(p, solver, "Drains", Status::Counterexample, weak);
    check(r.symmetry_pruned_edges && r.dpor_pruned_edges && r.explored_embeddings == 10,
          "combined symmetry and DPOR inactive");
    expect(p, solver, "Drains", Status::Verified, strong);
    r.limits = strong;
    rejected([&] { (void)validate_counterexample(p, "Drains", strong, r, opposite); },
             "fairness");
    strong.strong_fair.pop_back();
    rejected([&] { (void)solver.verify_claim("Drains", strong); }, "fairness");
    auto cap = weak;
    cap.max_dpor_probes = 1;
    auto fallback = expect(p, solver, "Drains", Status::Counterexample, cap);
    check(
        fallback.dpor_fallbacks && fallback.dpor_probes == 1 && !fallback.coverage.truncated(),
        "probe exhaustion changed coverage");
    cap.max_embeddings = 1;
    expect(p, solver, "Drains", Status::BoundedVerified, cap);
    cap = opts;
    cap.max_depth = 1;
    expect(p, solver, "Drains", Status::BoundedVerified, cap);
    cap = opts;
    cap.max_round_candidates = 1;
    expect(p, solver, "Drains", Status::BoundedVerified, cap);
    cap = opts;
    cap.partial_order_reduction = true;
    rejected([&] { (void)solver.verify_claim("Drains", cap); }, "either");
    cap = opts;
    cap.symmetry_group.back().pop_back();
    rejected([&] { (void)solver.verify_claim("Drains", cap); }, "equal nonempty");
    cap = opts;
    cap.symmetry_group.back()[1] = "busy";
    rejected([&] { (void)solver.verify_claim("Drains", cap); }, "Claim");
    auto pair = parse(load(dir, "sb_buffered"));
    const auto accesses = transition_dependencies(pair);
    check(accesses.size() == 6 && !accesses[0].conflicts_with(accesses[3]) &&
              accesses[1].conflicts_with(accesses[5]) && accesses[1].writes.contains("x") &&
              accesses[5].reads.contains("x"),
          "wrong transition footprint");
    SolverLimits dynamic;
    dynamic.dynamic_partial_order_reduction = true;
    const auto bad =
        expect(pair, Solver(pair, encoding), "NoBothZero", Status::Counterexample, dynamic);
    check(bad.dpor_backtracks && bad.dpor_pruned_edges, "missing dynamic backtrack");
  }

  void boundaries() const {
    auto text = load(dir, "sb_buffered");
    text += "\nClaim Left @ procedure Run:\n  always(not r0)\n";
    const auto p = parse(text);
    Solver solver(p, encoding);
    SolverLimits limits;
    limits.symmetry = {{"x", "y"}, {"issued0", "issued1"}, {"read0", "read1"}, {"r0", "r1"}};
    limits.partial_order_reduction = true;
    rejected([&] { (void)solver.verify_claim("Left", limits); }, "changes the Claim");
    expect(p, solver, "BothVisible", Status::Verified, limits);
    const auto reject = [&](std::string_view reason) {
      rejected([&] { (void)solver.verify_claim("NoBothZero", limits); }, reason);
    };
    limits.weak_fair = {"Store0"};
    reject("fairness");
    limits.weak_fair.clear();
    limits.profile = Profile::OpenEvent;
    reject("single-transition");
    limits.profile = Profile::SingleTransition;
    limits.max_round_candidates = 1;
    const auto limited = expect(p, solver, "NoBothZero", Status::BoundedVerified, limits);
    check(limited.por_pruned_edges == 0 && limited.coverage.candidate_limited,
          "incomplete enumeration was reduced");
    limits.max_round_candidates = 4096;
    limits.max_embeddings = 2;
    expect(p, solver, "NoBothZero", Status::BoundedVerified, limits);
    check(solver.cached_base_embeddings() == 0, "partial graph leaked");
    limits.max_embeddings = 1000;
    expect(p, solver, "NoBothZero", Status::Counterexample, limits);
    expect(p, solver, "Left", Status::Counterexample);
    text.replace(text.find("false"), 5, "true");
    const auto asymmetric = parse(text);
    rejected([&] { (void)Solver(asymmetric, encoding).verify_claim("NoBothZero", limits); },
             "initial state");
    limits.symmetry = {{"x", "y"}};
    reject("transition relation");
    limits.symmetry.emplace_back("x", "r0");
    reject("disjoint");
    limits.symmetry = {{"x", "missing"}};
    reject("disjoint");
    // Start looks independent of Enable. Delayed reads started after
    // Enable, so commuting Start ahead of Enable loses a real violation.
    const auto conflict = parse(R"(state S @ sys initial:
  started: bool = false
  gate: bool = false
  bad: bool = false
transition Start():
  case go (S @ sys) -> (S @ sys):
    where:
      not started
    set @ sys:
      started = true
transition Enable():
  case go (S @ sys) -> (S @ sys):
    set @ sys:
      gate = true
transition Delayed():
  case go (S @ sys) -> (S @ sys):
    where:
      gate and not started
    set @ sys:
      bad = true
procedure P @ sys:
  initial (S @ sys)
Claim Safe @ procedure P:
  always(not bad)
)");
    SolverLimits por;
    por.partial_order_reduction = true;
    const auto bad =
        expect(conflict, Solver(conflict, encoding), "Safe", Status::Counterexample, por);
    check(bad.por_pruned_edges == 0 && bad.counterexample[1].transition == "Enable.go",
          "ignored disabled dependency or visible step");
    SolverLimits dynamic;
    dynamic.dynamic_partial_order_reduction = true;
    const auto raced =
        expect(conflict, Solver(conflict, encoding), "Safe", Status::Counterexample, dynamic);
    check(raced.dpor_backtracks && raced.counterexample[1].transition == "Enable.go",
          "DPOR missed a race after an independent prefix");
  }
};
}  // namespace

int main(int argc, char** argv) try {
  if (argc != 3) return 2;
  const std::string suite = argv[2];
  for (auto encoding : {SolverEncoding::DenseIds, SolverEncoding::ReferenceStrings}) {
    Runner run{argv[1], encoding,
               encoding == SolverEncoding::DenseIds ? SolverEncoding::ReferenceStrings
                                                    : SolverEncoding::DenseIds};
    if (suite == "combined")
      run.combined();
    else if (suite == "group")
      run.group();
    else if (suite == "litmus")
      run.litmus();
    else if (suite == "fairness")
      run.fairness();
    else if (suite == "reductions")
      run.reductions();
    else if (suite == "boundaries")
      run.boundaries();
    else
      return 2;
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
