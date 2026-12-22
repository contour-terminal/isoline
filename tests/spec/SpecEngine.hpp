// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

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
    /// Whether the interpreter runs debug code; every other engine has production code alone.
    runtime::DebugCode debugCode = runtime::DebugCode::Omitted;
    /// The published layout (runtime::MemoryLayoutTable) the compiled engine's code leaves its bounds checks
    /// to guard pages of; none for explicit checks, which every other engine makes.
    std::optional<runtime::LayoutRow> guardPages {};
    /// What builds each agent's store's collector (runtime::StoreServices::collector): the copying collector,
    /// unless a run names another (CollectorNames), as the stress runs name the stress collector.
    std::unique_ptr<garbagecollection::ICollector> (*collector)() =
        garbagecollection::CollectorTable[std::to_underlying(garbagecollection::CollectorKind::Copying)]
            .factory;

    /// Two engines are equal when row, dispatch, mode, debug code, bounds and collector are.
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
/// `--dispatch <name>` (a interpreter::dispatchNamed() name; this build's fastest unless named),
/// `--debug-code <omitted|emitted>` (omitted unless named; emitted for the interpreter only),
/// `--mode <production|deterministic>` (production unless named), `--collector <copying|none|stress>`
/// (collectorNamed(); copying unless named), and for the compiled engine only
/// `--bounds <explicit|guard-parity|guard-capped>` (boundsNamed(); explicit unless named), each at most once,
/// in any order.
/// @param arguments The arguments after the directory and the expected skips.
/// @return The options, or why the command line names none: an unknown or repeated option, a value no
///         table names, a dispatch for an engine that lowers nothing, or one this build did not compile,
///         debug code of an engine that makes none, or
///         guard pages for an engine that compiles nothing.
[[nodiscard]] std::expected<RunOptions, std::string> parseOptions(std::span<char const* const> arguments);

/// The execution mode named @p name: production or deterministic.
/// @param name A name.
/// @return The mode, or nothing when no mode has that name.
[[nodiscard]] std::optional<runtime::ExecutionMode> modeNamed(std::string_view name) noexcept;

/// How a run's compiled code bounds-checks, as a command line names it.
struct BoundsName
{
    std::optional<runtime::LayoutRow> guardPages; ///< The published layout of guard pages; none for explicit.
    std::string_view name;                        ///< Its name.
};

/// Every bounds mode a run may name: explicit checks, and guard pages of each published layout.
inline constexpr auto BoundsNames = std::to_array<BoundsName>({
    { .guardPages = std::nullopt, .name = "explicit" },
    { .guardPages = runtime::LayoutRow::WasmtimeParity, .name = "guard-parity" },
    { .guardPages = runtime::LayoutRow::Capped, .name = "guard-capped" },
});

/// A collector a command line names, and what builds it.
struct CollectorName
{
    std::unique_ptr<garbagecollection::ICollector> (*factory)(); ///< What builds it.
    std::string_view name;                                       ///< Its name.
};

/// Every collector a run may name: CollectorTable's rows, and the stress collector of the stress runs
/// (garbagecollection::testing::makeStressCollector(): a collection at every safepoint, moving every object).
inline constexpr auto CollectorNames = std::to_array<CollectorName>({
    { .factory =
          garbagecollection::CollectorTable[std::to_underlying(garbagecollection::CollectorKind::Copying)]
              .factory,
      .name = "copying" },
    { .factory = garbagecollection::CollectorTable[std::to_underlying(garbagecollection::CollectorKind::None)]
                     .factory,
      .name = "none" },
    { .factory = garbagecollection::testing::makeStressCollector, .name = "stress" },
});

/// The collector named @p name (CollectorNames).
/// @param name A name.
/// @return Its row, or nothing when no collector has that name.
[[nodiscard]] CollectorName const* collectorNamed(std::string_view name) noexcept;

/// The bounds mode named @p name (BoundsNames).
/// @param name A name.
/// @return Its row, or nothing when no bounds mode has that name.
[[nodiscard]] BoundsName const* boundsNamed(std::string_view name) noexcept;

} // namespace isoline::spectest
