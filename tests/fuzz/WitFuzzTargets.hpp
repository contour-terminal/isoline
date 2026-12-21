// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the WIT fuzz targets do with one input (P14a Task 20), as a library their executables and the batch
// writer of Generator.generatedCodeAlwaysCompiles share: the input is one WIT file, read as one package,
// resolved with no `@unstable` feature enabled under the reader's default caps; the generator's target then
// generates the bindings of every world the package graph resolved to. Each is a function of the input alone,
// returning the finding it made, if any: a crash or a sanitizer report is a finding too, which the process
// reports itself.

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/generator/Generator.hpp>

namespace isoline::fuzz::wit
{

/// The name the input's one file is read as, which every error it makes names.
inline constexpr auto InputFileName = std::string_view { "input.wit" };

/// Resolves @p input as one WIT file, one package (InputFileName), under WitLimits' defaults and no feature.
/// @param input The file's bytes.
/// @return The package graph, or the error that refused it.
[[nodiscard]] isoline::wit::WitResult<isoline::wit::Resolve> resolveInput(std::span<std::byte const> input);

/// What generating one world of a graph came to.
struct WorldBindings
{
    std::string world; ///< The world's qualified name (`namespace:package/world`, `@version` with one).
    /// Its bindings, or the generator's refusal.
    isoline::wit::WitResult<std::vector<isoline::wit::generator::GeneratedFile>> files;
};

/// Generates the bindings of every world of @p graph, in id order, as @p options say.
/// @param graph The package graph.
/// @param options The namespace, include prefix and header comment.
/// @return One entry per world.
[[nodiscard]] std::vector<WorldBindings> generateEveryWorld(
    isoline::wit::Resolve const& graph, isoline::wit::generator::GeneratorOptions const& options);

/// wit_reader: parses and resolves @p input (resolveInput()). A refusal must name the input's file, at a
/// position within it; a graph must name each of its worlds and interfaces by its qualified name.
/// @param input The bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runReader(std::span<std::byte const> input);

/// wit_generator: resolves @p input and generates the bindings of every world it resolved to
/// (generateEveryWorld()). A world's bindings must be the same twice (the generator is deterministic), and
/// their paths sorted and unique; a refusal is the generator's to make.
/// @param input The bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runGenerator(std::span<std::byte const> input);

} // namespace isoline::fuzz::wit
