#pragma once

// Only passes that read or build the complete program need its indexes.
#include "program_ast.hpp"
#include "dtessl/embedding.hpp"

namespace dtessl {
namespace internal {

struct RouteStateIndexBucket {
  std::vector<std::string> contexts;
  std::map<std::vector<std::string>, std::vector<std::size_t>> routes;
};

struct DenseRouteStateIndexBucket {
  std::vector<ContextId> contexts;
  std::map<std::vector<StateId>, std::vector<RouteId>> routes;
};

}  // namespace internal

struct Program::Impl {
  std::string source_digest;
  internal::TypeRegistry types;
  internal::FunctionRegistry functions;
  internal::RelationRegistry relations;
  std::map<std::string, internal::StateRelationTemplate, std::less<>>
      state_relation_templates;
  std::vector<internal::ActionPortDeclaration> action_ports;
  internal::DoRegistry dos;
  std::vector<internal::State> states;
  std::vector<internal::StateSchema> state_schemas;
  std::vector<internal::Transition> transitions;
  std::vector<internal::TraceDeclaration> traces;
  std::vector<internal::ClaimDeclaration> claims;
  std::map<std::string, internal::ProcedureDeclaration, std::less<>> procedures;
  std::map<std::string, internal::ContextId, std::less<>> context_index;
  std::vector<std::string> context_names;
  std::map<std::string, internal::StateId, std::less<>> state_index;
  std::map<std::string, internal::StateId, std::less<>> state_alias_index;
  std::vector<std::size_t> state_positions_by_id;
  RawKeyMap raw_key_map;
  std::map<std::string, internal::TransitionId, std::less<>> transition_index;
  std::map<std::string, std::vector<internal::TransitionId>, std::less<>>
      event_index;
  std::map<std::string, std::vector<internal::RouteStateIndexBucket>,
           std::less<>>
      route_state_index;
  std::vector<std::vector<internal::DenseRouteStateIndexBucket>>
      dense_route_state_index;
};

namespace internal {

std::string source_digest(std::string_view source);
void verify_program(Program::Impl& program);
const State& find_state(const Program::Impl& program, std::string_view name);
const State& find_state(const Program::Impl& program, StateId state_id);

}  // namespace internal
}  // namespace dtessl
