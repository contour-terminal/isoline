// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <isoline/Features.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace isoline::spectest
{

/// The engine a script runs on: an engine row (api::engines), the dispatch its code is lowered for and run
/// with, one this build compiled, and the execution mode its code is made and run in.
struct SpecEngine
{
    api::engines::EngineRow const* row =
        api::engines::rowOf(runtime::ExecutionEngine::Reference);     ///< Never null.
    interpreter::Dispatch dispatch = interpreter::bestDispatch();     ///< The reference ignores it.
    runtime::ExecutionMode mode = runtime::ExecutionMode::Production; ///< The execution mode.

    /// Two engines are equal when row, dispatch and mode are.
    bool operator==(SpecEngine const&) const = default;
};

/// What a command line asks of a run, beside the script's directory and its expected skips.
struct RunOptions
{
    FeatureSet features; ///< The features the decoder and the validator accept.
    SpecEngine engine;   ///< The engine the script runs on.
};

/// The core features a `--features` value names: a named set (featureSetNamed()), then any of its
/// features switched off as `-name` (FeatureTable's names), joined by commas.
/// @param value The value, such as `wasm3` or `all,-gc`.
/// @return The features, closed over their prerequisites; or why the value names none: no set of that
///         name, a part that switches off no feature, or one that switches off a feature another needs.
[[nodiscard]] std::expected<FeatureSet, std::string> featuresNamed(std::string_view value);

/// Reads the options of a command line: `--features <wasm2|wasm3|all>[,-name…]` (featuresNamed()), required,
/// then `--engine <name>` (an api::engines row; reference unless named), for the interpreter only,
/// `--dispatch <name>` (a interpreter::dispatchNamed() name; this build's fastest unless named), and
/// `--mode <production|deterministic>` (production unless named), each at most once, in any order.
/// @param arguments The arguments after the directory and the expected skips.
/// @return The options, or why the command line names none: an unknown or repeated option, a value no
///         table names, a dispatch for an engine that lowers nothing, or one this build did not compile.
[[nodiscard]] std::expected<RunOptions, std::string> parseOptions(std::span<char const* const> arguments);

/// The execution mode named @p name: production or deterministic.
/// @param name A name.
/// @return The mode, or nothing when no mode has that name.
[[nodiscard]] std::optional<runtime::ExecutionMode> modeNamed(std::string_view name) noexcept;

} // namespace isoline::spectest
