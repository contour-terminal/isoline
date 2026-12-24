// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>

/// What each runtime::ExecutionEngine's code depends on, one row each: data both the engine (its rows in
/// api/ExecutionEngines.cpp) and api::identityOf() read, so that the identity an embedder computes without
/// the engine and the one the engine computes cannot disagree on it.
namespace isoline::api::engines
{

/// Whether an engine's code depends on a interpreter::Dispatch.
enum class DispatchUse : uint8_t
{
    None = 0, ///< It lowers nothing, and ignores the dispatch.
    Lowered,  ///< It lowers for the dispatch and runs with it: part of its identity, and one this build
              ///< compiled.
};

/// Whether an engine's code depends on the compile configuration: EngineConfig::cpuFeatures, ::spectre,
/// ::compile and ::guardPages, and the host's target.
enum class CompileUse : uint8_t
{
    None = 0, ///< It compiles nothing, and ignores them.
    Compiled, ///< It compiles with them: part of its identity.
};

/// Whether an engine's code depends on whether it is debug code (runtime::DebugCode).
enum class DebugCodeUse : uint8_t
{
    None = 0, ///< It makes no debug code.
    Lowered,  ///< It lowers debug code where asked: part of its identity.
};

/// One engine's dependencies: a row of EngineUseTable.
struct EngineUseRow
{
    runtime::ExecutionEngine engine = runtime::ExecutionEngine::Reference; ///< The engine.
    DispatchUse dispatch = DispatchUse::None;    ///< Whether its code depends on the dispatch.
    CompileUse compile = CompileUse::None;       ///< Whether its code depends on the compile configuration.
    DebugCodeUse debugCode = DebugCodeUse::None; ///< Whether its code depends on runtime::DebugCode.
};

/// Every runtime::ExecutionEngine, at its enumerator's index.
inline constexpr auto EngineUseTable = std::to_array<EngineUseRow>({
    { .engine = runtime::ExecutionEngine::Reference,
      .dispatch = DispatchUse::None,
      .compile = CompileUse::None,
      .debugCode = DebugCodeUse::None },
    { .engine = runtime::ExecutionEngine::Interpreter,
      .dispatch = DispatchUse::Lowered,
      .compile = CompileUse::None,
      .debugCode = DebugCodeUse::Lowered },
    { .engine = runtime::ExecutionEngine::Compiled,
      .dispatch = DispatchUse::None,
      .compile = CompileUse::Compiled,
      .debugCode = DebugCodeUse::None },
});

static_assert(meta::firstMisplacedRow<runtime::LastExecutionEngine>(EngineUseTable, &EngineUseRow::engine)
                  == meta::NoMisplacedRow,
              "EngineUseTable has one row per ExecutionEngine, at its index");

/// What @p engine's code depends on.
/// @param engine Any value of the type.
/// @return Its row; for a value that is no enumerator, a row that depends on none of it.
[[nodiscard]] constexpr EngineUseRow engineUseOf(runtime::ExecutionEngine engine) noexcept
{
    auto const index = static_cast<std::size_t>(std::to_underlying(engine));
    return index < EngineUseTable.size() ? EngineUseTable[index] : EngineUseRow { .engine = engine };
}

/// Whether @p engine makes code as @p debugCode asks: every engine makes production code, only one that
/// lowers debug code makes that.
/// @param engine Any value of the type.
/// @param debugCode Whether debug code is asked for.
/// @return Whether it does.
[[nodiscard]] constexpr bool admitsDebugCode(runtime::ExecutionEngine engine,
                                             runtime::DebugCode debugCode) noexcept
{
    return debugCode == runtime::DebugCode::Omitted || engineUseOf(engine).debugCode == DebugCodeUse::Lowered;
}

} // namespace isoline::api::engines
