// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include <isoline/wit/Ast.hpp>
#include <isoline/wit/Resolve.hpp>

namespace isoline::wit
{

/// A function a world reaches, with the direction it is reached in and its P13 map path.
struct QualifiedFunction
{
    std::string path; ///< `namespace:package/interface#[resource.]function`, or the bare name of a world's
                      ///< own function.
    Direction direction = Direction::Import;         ///< Whether the world imports or exports it.
    ast::Asyncness asyncness = ast::Asyncness::Sync; ///< Whether it is `async`.
    FunctionId function = 0;                         ///< The function.
};

/// Every (function, direction) a world imports or exports: its own functions and those of every
/// interface it imports or exports, includes and used interfaces elaborated, in entry order, an
/// interface's freestanding functions before its resources' in declaration order.
/// @param resolve The graph.
/// @param world The world.
/// @return The functions.
[[nodiscard]] std::vector<QualifiedFunction> functionsOf(Resolve const& resolve, WorldId world);

} // namespace isoline::wit
