#pragma once

#include "internal_ast.hpp"

namespace dtessl::internal {

// Internal interfaces between verification passes. Only verify_program
// is called by the frontend, with a fresh Program::Impl.
void verify_relations_and_functions(Program::Impl& program);
ActionPortRegistry verify_actions(const Program::Impl& program);
void index_states(Program::Impl& program);
void verify_routes(Program::Impl& program, const ActionPortRegistry& action_ports);
void index_routes(Program::Impl& program);

DataType infer_type(const ExprPtr& expr, const TypeEnvironment& state,
                    const TypeEnvironment& event, const TypeEnvironment& locals,
                    const TypeRegistry& types);
TypeEnvironment lexical_context_types(const TypeEnvironment& state, std::string_view context,
                                      std::size_t line, std::size_t column);
void verify_temporal_expression(const TemporalExprPtr& expression, const TypeEnvironment& state,
                                const TypeRegistry& types);

void verify_pure_expression(const Program::Impl& program, const ExprPtr& expr,
                            std::set<std::string, std::less<>>* calls = nullptr);
void collect_reads(const ExprPtr& expr, const TypeEnvironment& state,
                   std::set<std::string, std::less<>> shadowed,
                   std::set<std::string, std::less<>>& reads);
void collect_action_reads(const std::shared_ptr<ActionExpr>& action,
                          const TypeEnvironment& state,
                          const std::set<std::string, std::less<>>& shadowed,
                          std::set<std::string, std::less<>>& reads);

void verify_route_action(const Program::Impl& program, const Transition& transition,
                         const TransitionRoute& route, const TypeEnvironment& local_types,
                         const TypeEnvironment& event_types,
                         const ActionPortRegistry& action_ports);

}  // namespace dtessl::internal
