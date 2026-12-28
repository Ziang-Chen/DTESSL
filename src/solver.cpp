#include "solver_product.hpp"
#include "solver_reduction.hpp"
#include "internal_ast.hpp"
#include "solver_expansion.hpp"
#include "dtessl/scratch_pool.hpp"
#include "dtessl/version.hpp"

#include <algorithm>
#include <tuple>

namespace dtessl {
using namespace internal;

namespace {

struct BaseGraphCacheKey {
  int entry_kind{0};
  std::string entry_target;
  SolverExplorationProfile profile{SolverExplorationProfile::SingleTransition};
  std::size_t max_batch_size{1};
  std::size_t max_round_candidates{4096};

  friend bool operator<(const BaseGraphCacheKey& left,
                        const BaseGraphCacheKey& right) {
    return std::tie(left.entry_kind, left.entry_target, left.profile,
                    left.max_batch_size, left.max_round_candidates) <
           std::tie(right.entry_kind, right.entry_target, right.profile,
                    right.max_batch_size, right.max_round_candidates);
  }
};

// Nodes refer to their parent's edge by index. A vector reallocation or a
// later expansion of a previously bounded base embedding cannot invalidate it.
struct ProductPaths {
  const std::vector<ProductNode>& nodes;
  const EmbeddingStore& embeddings;

  void append(std::vector<CounterexampleFrame>& frames, const ProductEdgeInfo& edge) const {
    const auto& record = embeddings.at(nodes[edge.target].embedding);
    frames.push_back(CounterexampleFrame{frames.size(), record.digest, edge.summary,
                                        edge.transitions, edge.inputs, edge.delta,
                                        record.embedding});
  }

  std::vector<CounterexampleFrame> prefix(std::size_t index) const {
    std::vector<std::size_t> path;
    while (nodes[index].parent) {
      path.push_back(index);
      index = *nodes[index].parent;
    }
    const auto& root = embeddings.at(nodes[index].embedding);
    std::vector<CounterexampleFrame> frames;
    frames.reserve(path.size() + 1U);
    frames.push_back(CounterexampleFrame{0U, root.digest, {}, {}, {}, {}, root.embedding});
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
      const auto& node = nodes[*it];
      append(frames, nodes[*node.parent].edges[node.incoming]);
    }
    return frames;
  }

  bool find_cycle(const ClaimDeclaration& claim, const ClaimMonitorSpec& monitor,
                  const std::vector<TransitionObligationSpec>& obligation_specs,
                  ScratchPool& scratch, ClaimSolveResult& result) const {
    for (std::size_t condition = 0;
         condition <= obligation_specs.size(); ++condition) {
      if (condition == 0U && !needs_acceptance_cycle(monitor.goal)) continue;
      if (condition != 0U &&
          !needs_acceptance_cycle(
              obligation_specs[condition - 1U].monitor.goal)) {
        continue;
      }
      const auto waiting = [&](std::size_t node) {
        if (condition == 0U) {
          return nodes[node].monitor.phase == MonitorPhase::Waiting;
        }
        const ActiveObligation& obligation =
            nodes[node].obligations[condition - 1U];
        return obligation.active &&
               obligation.state.phase == MonitorPhase::Waiting;
      };
      if (has_fairness(result.limits)) {
        std::vector<bool> eligible(nodes.size());
        for (std::size_t i = 0; i < nodes.size(); ++i) {
          eligible[i] = waiting(i) && !nodes[i].enabled.empty();
        }
        const auto walk = fair_cycle(nodes, std::move(eligible), result.limits);
        if (walk.empty()) continue;
        result.status = ClaimSolveStatus::Counterexample;
        result.witness_kind = CounterexampleKind::Lasso;
        result.violated_property = condition == 0U
            ? claim.name : obligation_specs[condition - 1U].use.name;
        result.counterexample = prefix(walk.front().first);
        result.loop_start = result.counterexample.size() - 1U;
        for (const auto& [source, index] : walk) {
          append(result.counterexample, nodes[source].edges[index]);
        }
        result.detail = "a fair cycle postpones a pending temporal obligation";
        return true;
      }
      scratch.reset();
      auto* color = static_cast<std::uint8_t*>(scratch.allocate(
          nodes.size() * sizeof(std::uint8_t), alignof(std::uint8_t)));
      std::fill_n(color, nodes.size(), std::uint8_t{0U});
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        if (!waiting(index) || color[index] != 0U) continue;
        std::vector<std::pair<std::size_t, std::size_t>> stack{{index, 0U}};
        color[index] = 1U;
        while (!stack.empty()) {
          auto& [current, edge_index] = stack.back();
          if (edge_index == nodes[current].edges.size()) {
            color[current] = 2U;
            stack.pop_back();
            continue;
          }
          const ProductEdgeInfo& edge = nodes[current].edges[edge_index++];
          if (!waiting(edge.target)) continue;
          if (color[edge.target] == 0U) {
            color[edge.target] = 1U;
            stack.emplace_back(edge.target, 0U);
          } else if (color[edge.target] == 1U) {
            result.status = ClaimSolveStatus::Counterexample;
            result.witness_kind = CounterexampleKind::Lasso;
            result.violated_property = condition == 0U
                ? claim.name : obligation_specs[condition - 1U].use.name;
            const auto begin = std::find_if(
                stack.begin(), stack.end(), [&](const auto& frame) {
                  return frame.first == edge.target;
                });
            result.counterexample = prefix(edge.target);
            result.loop_start = result.counterexample.size() - 1U;
            // The last visited edge of every active DFS frame leads to the
            // next frame, including the closing edge or a self-loop.
            for (auto item = begin; item != stack.end(); ++item) {
              append(result.counterexample, nodes[item->first].edges[item->second - 1U]);
            }
            result.detail =
                "pending temporal obligation has a reachable accepting-cycle counterexample";
            return true;
          }
        }
      }
    }
    return false;
  }
};

}  // namespace

struct Solver::Cache {
  std::map<BaseGraphCacheKey, BaseGraphCache> graphs;
  ScratchPool scratch{64U * 1024U, 16U * 1024U * 1024U};
};

Solver::Solver(Program program, SolverEncoding encoding)
    : program_(std::move(program)),
      encoding_(encoding),
      cache_(std::make_shared<Cache>()) {
  if (program_.empty()) {
    throw Error("cannot construct a Solver from an empty program");
  }
}

Embedding Solver::initial_embedding() const {
  return embedding_of(Engine(program_, encoding_));
}

const RawKeyMap& Solver::raw_key_map() const {
  return program_.implementation()->raw_key_map;
}

std::size_t Solver::cached_base_embeddings() const noexcept {
  if (!cache_) return 0U;
  std::size_t total = 0U;
  for (const auto& [key, graph] : cache_->graphs) {
    static_cast<void>(key);
    total += graph.embeddings.size();
  }
  return total;
}

ClaimSolveResult Solver::verify_claim(std::string_view claim_name,
                                      SolverLimits limits) const {
  if (limits.max_embeddings == 0U || limits.max_depth == 0U ||
      limits.max_round_candidates == 0U) {
    throw Error("Solver limits must be positive");
  }
  const std::size_t effective_batch_size =
      resolve_effective_batch_size(limits);
  const Program::Impl& program = *program_.implementation();
  const auto claim = std::find_if(
      program.claims.begin(), program.claims.end(),
      [&](const ClaimDeclaration& item) { return item.name == claim_name; });
  if (claim == program.claims.end()) {
    throw Error("unknown Claim '" + std::string(claim_name) + "'");
  }

  validate_fairness(program, *claim, limits);
  const auto reduction = plan_reductions(program, *claim, limits);
  ClaimSolveResult result;
  result.claim = claim->name;
  result.limits = limits;
  result.source_digest = program.source_digest;
  result.solver_version = version;
  result.profile = limits.profile;
  result.effective_max_batch_size = effective_batch_size;
  if (claim_uses_time(program, *claim)) {
    result.status = ClaimSolveStatus::Inconclusive;
    result.detail =
        "round-dependent semantics need an explicit finite time model in the "
        "EmbeddingExpand product";
    return result;
  }
  const std::optional<ClaimMonitorSpec> compiled = compile_claim_monitor(*claim);
  if (!compiled) {
    result.status = ClaimSolveStatus::Inconclusive;
    result.detail =
        "temporal nesting is outside the deterministic ClaimMonitor fragment";
    return result;
  }
  FunctionScope function_scope(program.functions, &program.relations,
                               &program.types);
  const ClaimMonitorSpec& monitor = *compiled;
  const PropertyScope claim_scope =
      claim->target_kind == ClaimDeclaration::TargetKind::Trace
          ? PropertyScope::Trace
          : (claim->target_kind == ClaimDeclaration::TargetKind::State
                 ? PropertyScope::State
                 : (claim->target_kind == ClaimDeclaration::TargetKind::Procedure
                        ? PropertyScope::Procedure
                        : PropertyScope::Relation));
  const PropertyUse claim_use{claim->name, claim_scope,
                              PropertyTrigger::Target,
                              PropertyFailure::Counterexample};
  const auto compiled_obligations = compile_obligations(program);
  if (!compiled_obligations) {
    result.detail = "transition ensure uses unsupported temporal nesting";
    return result;
  }
  const auto& obligation_specs = *compiled_obligations;

  const int entry_kind =
      claim->target_kind == ClaimDeclaration::TargetKind::Procedure
          ? 1
          : (claim->target_kind == ClaimDeclaration::TargetKind::State ? 2 : 0);
  const std::string entry_target =
      entry_kind == 0 ? std::string{} : claim->target;
  const BaseGraphCacheKey cache_key{entry_kind, entry_target, limits.profile,
                                    effective_batch_size,
                                    limits.max_round_candidates};
  // Visibility and orbit representatives are query-specific. Never expose a
  // pruned expansion to ordinary queries sharing the same entry point.
  BaseGraphCache local_graph;
  BaseGraphCache& base_cache = reduction.requested ? local_graph : cache_->graphs[cache_key];
  if (base_cache.embeddings.size() == 0U) {
    Engine initial =
        make_claim_initial_engine(program_, program, *claim, encoding_);
    const auto root = base_cache.embeddings.insert(embedding_of(initial));
    if (root.index != 0U) {
      throw Error("initial Embedding must occupy index zero");
    }
    base_cache.engines.push_back(std::move(initial));
    base_cache.expansions.emplace_back();
  }

  ClaimMonitorState empty_monitor;
  empty_monitor.since_values.assign(monitor.since_slots.size(), 0U);
  ClaimMonitorState initial_monitor =
      advance_monitor(monitor, empty_monitor, base_cache.engines.front());
  std::vector<ProductNode> nodes;
  std::vector<ActiveObligation> initial_obligations(obligation_specs.size());
  nodes.push_back(ProductNode{0U, std::move(initial_monitor), std::move(initial_obligations),
                              {}, 0U, 0U, {}});
  const ProductPaths paths{nodes, base_cache.embeddings};
  std::map<std::pair<std::size_t, std::string>, std::size_t> product_index;
  product_index.emplace(
      std::pair{std::size_t{0U},
                monitor_key(nodes.front().monitor) +
                    obligation_key(nodes.front().obligations)},
      0U);
  std::set<std::string, std::less<>> monitor_states{
      monitor_key(nodes.front().monitor)};
  std::set<std::size_t> reachable_embeddings{0U};

  const auto update_counts = [&]() {
    result.explored_embeddings = reachable_embeddings.size();
    result.explored_product_states = nodes.size();
    result.executable_embedding_snapshots = reachable_embeddings.size();
    result.claim_monitor_states = monitor_states.size();
  };

  if (nodes.front().monitor.phase == MonitorPhase::Violated) {
    const PropertyDecision decision =
        decide_property(claim_use, PropertyTruth::Violated);
    if (decision.disposition != PropertyDisposition::Counterexample) {
      throw Error("invalid Claim Property disposition");
    }
    result.status = ClaimSolveStatus::Counterexample;
    result.witness_kind = CounterexampleKind::Finite;
    result.violated_property = claim->name;
    result.counterexample = paths.prefix(0U);
    result.detail = "initial Embedding is rejected by ClaimMonitor";
    update_counts();
    return result;
  }
  if (claim->target_kind == ClaimDeclaration::TargetKind::State) {
    if (nodes.front().monitor.phase == MonitorPhase::Satisfied ||
        monitor.goal == MonitorGoal::Always ||
        monitor.goal == MonitorGoal::WeakUntil ||
        monitor.goal == MonitorGoal::CountAtMost) {
      result.status = ClaimSolveStatus::Verified;
      result.detail = "typed state satisfies the local ClaimMonitor";
    } else {
      result.status = ClaimSolveStatus::Inconclusive;
      result.detail =
          "a state target has no path on which to discharge a future obligation";
    }
    update_counts();
    return result;
  }

  std::size_t cursor = 0;
  auto& depth_limited = result.coverage.depth_limited;
  auto& embedding_limited = result.coverage.embedding_limited;
  auto& candidate_limited = result.coverage.candidate_limited;
  bool parameterized_inputs = false;

  while (cursor < nodes.size()) {
    result.max_depth_reached =
        std::max(result.max_depth_reached, nodes[cursor].depth);
    if (nodes[cursor].depth >= limits.max_depth) {
      depth_limited = true;
      ++cursor;
      continue;
    }
    if (nodes[cursor].monitor.phase == MonitorPhase::Satisfied &&
        terminal_satisfaction(monitor.goal) && obligation_specs.empty() &&
        std::none_of(nodes[cursor].obligations.begin(),
                     nodes[cursor].obligations.end(),
                     [](const ActiveObligation& item) { return item.active; })) {
      ++cursor;
      continue;
    }

    const std::size_t base_index = nodes[cursor].embedding;
    if (base_cache.expansions.at(base_index).expanded) {
      ++result.cached_embedding_hits;
    } else {
      const std::size_t remaining_budget =
          limits.max_embeddings > reachable_embeddings.size()
              ? base_cache.embeddings.size() +
                    (limits.max_embeddings - reachable_embeddings.size())
              : base_cache.embeddings.size();
      expand_base_embedding(program, *claim, limits.profile,
                            effective_batch_size, limits.max_round_candidates,
                            base_cache, base_index, remaining_budget,
                            reduction, result);
    }

    const auto& expansion = base_cache.expansions.at(base_index);
    parameterized_inputs |= expansion.parameterized_inputs;
    candidate_limited |= expansion.candidate_limited;
    result.coverage.input_domain_complete = !parameterized_inputs;
    result.coverage.candidate_enumeration_complete =
        !candidate_limited && !parameterized_inputs && !expansion.fatal_error;
    if (expansion.fatal_error) {
      result.status = ClaimSolveStatus::Inconclusive;
      update_counts();
      result.detail = *expansion.fatal_error;
      return result;
    }

    if (has_fairness(limits) && !expansion.parameterized_inputs &&
        !expansion.candidate_limited) {
      // Admission includes edges leaving the waiting subgraph, even when a
      // storage cap prevented us from retaining their target.
      auto& enabled = nodes[cursor].enabled;
      if (!expansion.expanded || reduction.requested) {
        enabled = fair_enabled_at(program, *claim, limits, base_cache.engines[base_index]);
      } else {
        enabled.resize(fair_count(limits));
        for (const auto& edge : expansion.edges) {
          record_fair_actions(limits, edge.transitions, enabled);
        }
      }
    }

    for (const CachedOutgoingEdge& edge : expansion.edges) {
      if (!reachable_embeddings.contains(edge.target_embedding) &&
          reachable_embeddings.size() >= limits.max_embeddings) {
        embedding_limited = true;
        continue;
      }
      ++result.explored_edges;
      reachable_embeddings.insert(edge.target_embedding);
      const Engine& successor = base_cache.engines.at(edge.target_embedding);
      ClaimMonitorState successor_monitor = advance_monitor_round(
          monitor, nodes[cursor].monitor, successor, edge.transitions);
      std::vector<ActiveObligation> successor_obligations =
          advance_obligations(obligation_specs, nodes[cursor].obligations,
                              successor, edge.transitions);
      const std::string next_monitor_key =
          monitor_key(successor_monitor) + obligation_key(successor_obligations);
      monitor_states.insert(next_monitor_key);
      const auto key = std::pair{edge.target_embedding, next_monitor_key};
      std::size_t successor_index = 0;
      bool discovered = false;
      if (const auto existing = product_index.find(key);
          existing != product_index.end()) {
        successor_index = existing->second;
      } else {
        if (nodes.size() >= limits.max_embeddings) {
          embedding_limited = true;
          continue;
        }
        discovered = true;
        successor_index = nodes.size();
        product_index.emplace(key, successor_index);
        nodes.push_back(ProductNode{
            edge.target_embedding, std::move(successor_monitor),
            std::move(successor_obligations), cursor, nodes[cursor].edges.size(),
            nodes[cursor].depth + 1U, {}});
      }
      nodes[cursor].edges.push_back(ProductEdgeInfo{
          successor_index, edge.summary, edge.transitions, edge.inputs, edge.delta});
      if (discovered) {
        const bool claim_counterexample =
            nodes.back().monitor.phase == MonitorPhase::Violated &&
            decide_property(claim_use, PropertyTruth::Violated).disposition ==
                PropertyDisposition::Counterexample;
        const auto ensure_violation = obligation_with_disposition(
            obligation_specs, nodes.back().obligations,
            PropertyDisposition::RecordViolation);
        if (claim_counterexample || ensure_violation) {
          result.status = ClaimSolveStatus::Counterexample;
          result.witness_kind = CounterexampleKind::Finite;
          result.violated_property = claim_counterexample
              ? claim->name : obligation_specs[*ensure_violation].use.name;
          result.counterexample = paths.prefix(successor_index);
          result.max_depth_reached = nodes.back().depth;
          result.detail =
              claim_counterexample
                  ? "reachable Product state is a Claim counterexample"
                  : "reachable Product state violates transition ensure";
          update_counts();
          return result;
        }
      }
    }

    const bool pending_claim = requires_witness(monitor.goal) &&
        nodes[cursor].monitor.phase == MonitorPhase::Waiting;
    const auto pending_ensure = pending_terminal_obligation(
        obligation_specs, nodes[cursor].obligations);
    if ((pending_claim || pending_ensure) && !expansion.admitted_any &&
        !expansion.parameterized_inputs && !expansion.candidate_limited) {
      result.status = ClaimSolveStatus::Counterexample;
      result.witness_kind = CounterexampleKind::Deadlock;
      result.violated_property = pending_claim
          ? claim->name : obligation_specs[*pending_ensure].use.name;
      result.counterexample = paths.prefix(cursor);
      result.detail = "pending temporal obligation reaches a deadlock";
      update_counts();
      return result;
    }
    ++cursor;
  }

  if (paths.find_cycle(*claim, monitor, obligation_specs, cache_->scratch, result)) {
    update_counts();
    return result;
  }

  update_counts();
  if (parameterized_inputs) {
    result.status = ClaimSolveStatus::Inconclusive;
    result.detail = "parameterized transitions need explicit finite input domains";
  } else if (depth_limited || embedding_limited || candidate_limited) {
    result.status = ClaimSolveStatus::BoundedVerified;
    result.detail = "no counterexample found within configured Solver bounds";
  } else {
    result.status = ClaimSolveStatus::Verified;
    result.detail = reduction.requested
        ? "checked safety quotient exhausted without a counterexample"
        : "finite EmbeddingExpand x ClaimMonitor product exhausted without a counterexample";
  }
  return result;
}

std::string_view claim_solve_status_name(ClaimSolveStatus status) noexcept {
  switch (status) {
    case ClaimSolveStatus::Counterexample: return "counterexample";
    case ClaimSolveStatus::Verified: return "verified";
    case ClaimSolveStatus::BoundedVerified: return "bounded-verified";
    case ClaimSolveStatus::Inconclusive: return "inconclusive";
  }
  return "unknown";
}

std::string_view solver_exploration_profile_name(
    SolverExplorationProfile profile) noexcept {
  switch (profile) {
    case SolverExplorationProfile::SingleTransition: return "single-transition";
    case SolverExplorationProfile::OpenEvent: return "open-event";
    case SolverExplorationProfile::AtomicTransitionBag:
      return "atomic-transition-bag";
    case SolverExplorationProfile::AtomicEventBag: return "atomic-event-bag";
  }
  return "unknown";
}

}  // namespace dtessl
