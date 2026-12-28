#include "solver_product.hpp"
#include "internal_ast.hpp"

#include <algorithm>

namespace dtessl::internal {
namespace {

const std::string& fair_name(const SolverLimits& limits, std::size_t index) {
  return index < limits.weak_fair.size() ? limits.weak_fair[index]
                                         : limits.strong_fair[index - limits.weak_fair.size()];
}

bool takes(std::span<const std::string> paths, const std::string& action) {
  return std::any_of(paths.begin(), paths.end(),
                     [&](const auto& path) { return transition_matches(path, action); });
}

using Graph = std::vector<ProductNode>;
using Vertices = std::vector<std::size_t>;

// Iterative Kosaraju. Excluded vertices must be ignored in both passes.
std::vector<Vertices> components(const Graph& graph, const std::vector<bool>& live) {
  std::vector<Vertices> reverse(graph.size());
  for (std::size_t v = 0; v < graph.size(); ++v) {
    if (!live[v]) continue;
    for (const auto& edge : graph[v].edges) {
      if (live[edge.target]) reverse[edge.target].push_back(v);
    }
  }
  std::vector<bool> seen(graph.size());
  Vertices order;
  for (std::size_t v = 0; v < graph.size(); ++v) {
    if (!live[v] || seen[v]) continue;
    std::vector<ProductArc> stack{{v, 0}};
    seen[v] = true;
    while (!stack.empty()) {
      auto& [source, cursor] = stack.back();
      if (cursor == graph[source].edges.size()) {
        order.push_back(source);
        stack.pop_back();
      } else {
        const auto next = graph[source].edges[cursor++].target;
        if (live[next] && !seen[next]) {
          seen[next] = true;
          stack.emplace_back(next, 0);
        }
      }
    }
  }
  std::vector<Vertices> result;
  while (!order.empty()) {
    const auto v = order.back();
    order.pop_back();
    if (!seen[v]) continue;
    seen[v] = false;
    auto& part = result.emplace_back(1U, v);
    for (std::size_t i = 0; i < part.size(); ++i) {
      for (const auto pred : reverse[part[i]]) {
        if (seen[pred]) {
          seen[pred] = false;
          part.push_back(pred);
        }
      }
    }
  }
  return result;
}

// A fair closed walk may need several simple cycles (e.g. two different
// self-loops). Join required edges and disabling states inside this SCC.
std::vector<ProductArc> stitch(const Graph& graph, const std::vector<bool>& member,
                               const std::vector<ProductArc>& edges, const Vertices& stops) {
  std::vector<ProductArc> walk;
  std::size_t current = edges.front().first;
  const auto connect = [&](std::size_t target) {
    if (target == current) return;
    std::vector<ProductArc> parent(graph.size(), {graph.size(), 0});
    parent[current] = {current, 0};
    Vertices queue{current};
    for (std::size_t i = 0; i < queue.size() && parent[target].first == graph.size(); ++i) {
      const auto source = queue[i];
      for (std::size_t j = 0; j < graph[source].edges.size(); ++j) {
        const auto v = graph[source].edges[j].target;
        if (!member[v] || parent[v].first != graph.size()) continue;
        parent[v] = {source, j};
        queue.push_back(v);
      }
    }
    if (parent[target].first == graph.size()) throw Error("broken fair component");
    const auto start = walk.size();
    for (auto v = target; v != current; v = parent[v].first) walk.push_back(parent[v]);
    std::reverse(walk.begin() + static_cast<std::ptrdiff_t>(start), walk.end());
    current = target;
  };
  for (const auto& arc : edges) {
    connect(arc.first);
    walk.push_back(arc);
    current = graph[current].edges[arc.second].target;
  }
  for (auto v : stops) connect(v);
  connect(edges.front().first);
  return walk;
}

}  // namespace

void validate_fairness(const Program::Impl& program, const ClaimDeclaration& claim,
                       const SolverLimits& limits) {
  std::set<std::string> seen;
  for (std::size_t i = 0; i < fair_count(limits); ++i) {
    const auto& name = fair_name(limits, i);
    const auto it = program.transition_index.find(name);
    if (claim.target_kind == ClaimDeclaration::TargetKind::State ||
        it == program.transition_index.end()) {
      throw Error("fairness needs an in-scope transition family: " + name);
    }
    const auto& scope = program.transitions[it->second].procedure_scope;
    if (!scope.empty() && (claim.target_kind != ClaimDeclaration::TargetKind::Procedure ||
                           scope != claim.target)) {
      throw Error("fair transition outside Claim procedure: " + name);
    }
    if (!seen.insert(name).second) throw Error("duplicate fair transition: " + name);
  }
}

void record_fair_actions(const SolverLimits& limits, std::span<const std::string> paths,
                         std::vector<bool>& mask) {
  for (std::size_t i = 0; i < mask.size(); ++i) {
    if (takes(paths, fair_name(limits, i))) mask[i] = true;
  }
}

std::vector<ProductArc> fair_cycle(const Graph& graph, std::vector<bool> eligible,
                                   const SolverLimits& limits) {
  std::vector<bool> member(graph.size());
  for (;;) {
    bool retry = false;
    for (const auto& part : components(graph, eligible)) {
      for (auto v : part) member[v] = true;
      std::vector<ProductArc> required;
      Vertices stops;
      std::optional<ProductArc> any;
      std::vector<std::optional<ProductArc>> taken(fair_count(limits));
      for (auto v : part) {
        for (std::size_t i = 0; i < graph[v].edges.size(); ++i) {
          const auto& edge = graph[v].edges[i];
          if (!member[edge.target]) continue;
          any = {v, i};
          for (std::size_t j = 0; j < taken.size(); ++j) {
            if (takes(edge.transitions, fair_name(limits, j))) taken[j] = any;
          }
        }
      }
      bool possible = any.has_value();
      for (std::size_t j = 0; j < taken.size() && possible; ++j) {
        if (taken[j]) {
          required.push_back(*taken[j]);
        } else if (j < limits.weak_fair.size()) {
          const auto off = std::find_if(part.begin(), part.end(),
                                        [&](auto v) { return !graph[v].enabled[j]; });
          if (off == part.end())
            possible = false;
          else
            stops.push_back(*off);
        } else {
          // No internal occurrence. A strongly fair subcycle must avoid
          // every enabling vertex. Recompute SCCs instead of losing it.
          for (auto v : part) {
            if (graph[v].enabled[j]) {
              eligible[v] = false;
              possible = false;
              retry = true;
            }
          }
        }
      }
      if (possible) {
        if (required.empty()) required.push_back(*any);
        return stitch(graph, member, required, stops);
      }
      for (auto v : part) member[v] = false;
    }
    if (!retry) return {};
  }
}

}  // namespace dtessl::internal
