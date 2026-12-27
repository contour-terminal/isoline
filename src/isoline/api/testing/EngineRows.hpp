// SPDX-License-Identifier: Apache-2.0
//
// Test-only: the engines every engine-parametrised api case runs on, one row each, so that a case is
// written once and an engine is added as a row (GENERATE(from_range(engineRows()))). A case names its
// engine through a row, never through EngineConfig's default engine.
#pragma once

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_tostring.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/EngineUse.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/ContractLimits.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

namespace isoline::api::testing
{

/// What an engine costs to run a heavy workload on: a suite whose cases differ in cost by orders of magnitude
/// (a JavaScript engine running a benchmark) runs its heaviest cases on the fast engines alone.
enum class EngineCost : uint8_t
{
    Fast,   ///< An engine meant to run guests: the interpreter under each dispatch, and the compiled engine.
    Oracle, ///< The reference interpreter: the oracle, an order of magnitude or two slower than the
            ///< interpreter.
};

/// An engine an api case runs on: its name, the execution engine, its dispatch, the features it is
/// configured with and its cost.
struct EngineRow
{
    std::string_view name;                               ///< How a case's report names the row.
    ExecutionEngine engine = ExecutionEngine::Reference; ///< The engine that runs the code.
    Dispatch dispatch = Dispatch::Switch;      ///< The interpreter's dispatch; the reference ignores it.
    FeatureSet features = FeatureSet::wasm3(); ///< The features modules load with.
    EngineCost cost = EngineCost::Fast;        ///< What it costs to run a heavy workload on.
    /// The widest features its engine may be constructed with: every one for the interpreters, those it
    /// compiles for the compiled engine (compiler::compiledFeatures()).
    FeatureSet widest = FeatureSet::all();
    /// The published layout whose guard pages the compiled engine leaves its bounds checks to
    /// (EngineConfig::guardPages); none for explicit checks.
    std::optional<runtime::LayoutRow> guardPages {};
};

/// Every engine row, in the order the cases run them: the reference engine, the interpreter under each
/// dispatch, then the compiled one; a build runs those it compiled, and the compiled one where a backend
/// generates code for the host (engineRows()).
inline constexpr auto EngineRowTable = std::to_array<EngineRow>({
    { .name = "reference",
      .engine = ExecutionEngine::Reference,
      .features = FeatureSet::wasm3(),
      .cost = EngineCost::Oracle },
    { .name = "interpreter-switch",
      .engine = ExecutionEngine::Interpreter,
      .dispatch = Dispatch::Switch,
      .features = FeatureSet::wasm3() },
    { .name = "interpreter-threaded",
      .engine = ExecutionEngine::Interpreter,
      .dispatch = Dispatch::Threaded,
      .features = FeatureSet::wasm3() },
    { .name = "interpreter-tailcall",
      .engine = ExecutionEngine::Interpreter,
      .dispatch = Dispatch::TailCall,
      .features = FeatureSet::wasm3() },
    // The compiled engine compiles a subset: its engine is constructed with that subset (P5 R11).
    { .name = "compiled",
      .engine = ExecutionEngine::Compiled,
      .features = compiler::compiledFeatures(),
      .widest = compiler::compiledFeatures() },
    // Guard pages of the layout 64-bit Linux, macOS and Windows publish: checks elided, every out-of-bounds
    // access a fault the process's handler turns into its trap (engineRowsWithGuardPages()).
    { .name = "compiled-guard",
      .engine = ExecutionEngine::Compiled,
      .features = compiler::compiledFeatures(),
      .widest = compiler::compiledFeatures(),
      .guardPages = runtime::LayoutRow::WasmtimeParity },
});

/// Whether this build's tests may run guard pages: every build but ThreadSanitizer's, whose jobs do not run
/// guard mode (spec §7). The build tells every test target that includes this (cmake/IsolineOptions.cmake's
/// ISOLINE_TEST_RUNS_GUARD_PAGES, the rule the guardpages label follows too).
inline constexpr bool BuildRunsGuardPages = ISOLINE_TEST_RUNS_GUARD_PAGES != 0;

/// Whether this build runs @p row: the reference engine always, the interpreter under a dispatch it compiled,
/// the compiled one where it runs compiled code (execution::hostRunsCompiledCode()), and a guard-page row
/// where the build runs guard pages and the host's backend offers guard-page code
/// (execution::hostRunsGuardPageCode(); Contract.guardPageRowRunsWhereGuardPageCodeRuns skips with the
/// reason where it does not).
/// @param row The row.
/// @return Whether the row's engine can be constructed and run code.
[[nodiscard]] inline bool isAvailable(EngineRow const& row) noexcept
{
    if (row.guardPages && !(BuildRunsGuardPages && execution::hostRunsGuardPageCode()))
        return false;
    auto const use = engines::engineUseOf(row.engine);
    if (use.compile == engines::CompileUse::Compiled)
        return execution::hostRunsCompiledCode();
    return use.dispatch == engines::DispatchUse::None || interpreter::isAvailable(row.dispatch);
}

/// Every explicitly checking engine row this build runs (EngineRowTable, isAvailable()), as
/// GENERATE(from_range(…)) takes it.
/// @return The rows.
[[nodiscard]] inline std::span<EngineRow const> engineRows()
{
    static auto const rows = [] {
        auto available = std::vector<EngineRow> {};
        std::ranges::copy_if(EngineRowTable, std::back_inserter(available), [](EngineRow const& row) {
            return !row.guardPages && isAvailable(row);
        });
        return available;
    }();
    return rows;
}

/// engineRows() and the guard-page rows this build runs: what the contract and the latency cases run on.
/// Their out-of-bounds accesses fault, so a process running them lets Isoline's handler over a sanitizer's
/// (AddressSanitizer's allow_user_segv_handler, which the test areas set).
/// @return The rows.
[[nodiscard]] inline std::span<EngineRow const> engineRowsWithGuardPages()
{
    static auto const rows = [] {
        auto available = std::vector<EngineRow> {};
        std::ranges::copy_if(EngineRowTable, std::back_inserter(available), &isAvailable);
        return available;
    }();
    return rows;
}

/// The process's fault handler on the system's interception while any guard-page row's engine, module or
/// instance holds it: installed by the first caller, shared by every later one, and uninstalled with the last
/// holder, so that a case running two runtimes at once shares one and the next case installs afresh.
/// @return The handler (Require: installed).
[[nodiscard]] inline std::shared_ptr<execution::FaultHandler> sharedFaultHandler()
{
    static auto mutex = std::mutex {};
    static auto shared = std::weak_ptr<execution::FaultHandler> {};
    auto const lock = std::scoped_lock { mutex };
    if (auto live = shared.lock())
        return live;
    auto installed = execution::FaultHandler::install(execution::FaultHandlerConfig {},
                                                      platform::systemFaultInterception());
    REQUIRE(installed.has_value());
    shared = *installed;
    return std::move(*installed);
}

/// Skips the case on @p row when its engine cannot be constructed with @p needed (the compiled engine defers
/// exception handling, SIMD, tail calls, typed function references and wide arithmetic to P5b, and garbage
/// collection to P20b): what a case whose modules use one of them calls first.
/// @param row The row.
/// @param needed The features the case's modules use.
inline void skipUnlessWithin(EngineRow const& row, FeatureSet needed)
{
    if (row.widest.includes(needed))
        return;
    auto const deferred = std::ranges::find_if(compiler::CompilerFeatureTable, [&](auto const& feature) {
        return needed.has(feature.feature) && !row.widest.has(feature.feature);
    });
    SKIP(std::string { row.name } + " defers a feature the case's modules use ("
         + std::string { deferred->plan } + ")");
}

/// Skips the case where this build runs no compiled code (execution::hostRunsCompiledCode(): Windows on
/// arm64, a host without a backend): what a case that names the compiled engine itself, not a row, calls
/// first. The case, not a helper it calls: a SKIP thrown within an assertion's expression fails the
/// assertion.
inline void skipUnlessCompiledCodeRuns()
{
    if (!execution::hostRunsCompiledCode())
        SKIP("this build runs no compiled code");
}

namespace contract
{
    /// The guard pages of @p row under a memory cap of @p maxMemoryBytes, with the process's shared handler;
    /// none for an explicitly checking row.
    [[nodiscard]] inline std::optional<GuardPageMode> guardPagesOf(EngineRow const& row,
                                                                   uint64_t maxMemoryBytes)
    {
        if (!row.guardPages)
            return std::nullopt;
        return GuardPageMode { .layout = runtime::layoutOf(*row.guardPages,
                                                           maxMemoryBytes,
                                                           platform::SystemVirtualMemory {}.pageSize()),
                               .faultHandler = sharedFaultHandler() };
    }

    /// An engine configuration of @p row's engine and features, the running CPU's features (which only the
    /// compiled engine reads), under @p limits; @p maxSteps bounds a
    /// call that should have been interrupted.
    /// @param limits The store caps.
    /// @param row The engine and its features.
    /// @param maxSteps The steps a call may take; a backstop only, for the cases that spin.
    /// @return The configuration.
    [[nodiscard]] inline EngineConfig configOf(ContractLimits limits,
                                               EngineRow const& row,
                                               uint64_t maxSteps = std::numeric_limits<uint64_t>::max())
    {
        auto config = EngineConfig {};
        config.features = row.features;
        config.engine = row.engine;
        config.dispatch = row.dispatch;
        config.cpuFeatures = HostCpuFeatureProbe {}.features();
        config.store.maxMemoryBytes = limits.memoryBytes;
        config.store.maxTableElements = limits.tableElements;
        config.store.maxSteps = maxSteps;
        config.guardPages = guardPagesOf(row, limits.memoryBytes);
        return config;
    }

    /// An engine configuration of @p row's engine and features, under the whole of @p limits.
    /// @param limits The store limits, every one of them.
    /// @param row The engine and its features.
    /// @return The configuration.
    [[nodiscard]] inline EngineConfig configOf(StoreLimits const& limits, EngineRow const& row)
    {
        auto config = EngineConfig {};
        config.features = row.features;
        config.engine = row.engine;
        config.dispatch = row.dispatch;
        config.cpuFeatures = HostCpuFeatureProbe {}.features();
        config.store = limits;
        config.guardPages = guardPagesOf(row, limits.maxMemoryBytes);
        return config;
    }
} // namespace contract

} // namespace isoline::api::testing

/// How Catch2 reports an engine row: by its name, so that a failing GENERATE case names its engine.
template <>
struct Catch::StringMaker<isoline::api::testing::EngineRow>
{
    /// The row's name.
    /// @param row The row.
    /// @return Its name.
    static std::string convert(isoline::api::testing::EngineRow const& row)
    {
        return std::string { row.name };
    }
};
