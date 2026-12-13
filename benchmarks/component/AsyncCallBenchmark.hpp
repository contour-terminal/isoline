// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <isoline/api/EngineIdentity.hpp>

/// The async call benchmark (P12 D20): what calling the component model's asynchronous half costs where
/// nothing waits. Four scenarios, each called many times on one store: a sync export, an async export that
/// returns at once (started with callAsync()), the same async export called with call(), and a sync export
/// whose async host import resolves at once. measure.py's `run --benchmark async` reports the instructions
/// per call of each and the async export's over the sync one's, which D20 wants within 2x. A run checks that
/// "at once" is true, before it counts anything: a call that suspends, however briefly, fails it. The host's
/// settling and the guest's shape are configuration (AsyncRunConfig), so that tests make the check refuse.
/// AsyncCallBenchmarkMain.cpp is the composition root measure.py runs; the tests drive the same runs.
namespace isoline::benchmarks::component
{

/// What a run calls, and how.
enum class AsyncScenario : uint8_t
{
    SyncExport,                    ///< A sync-typed export, called with ComponentInstance::call().
    AsyncExportReturnsAtOnce,      ///< An async export (lifted with a callback) that returns before it
                                   ///< blocks, started with ComponentStore::callAsync() and run to its end.
    AsyncExportCalledDirectly,     ///< The same async export, called with ComponentInstance::call(): the
                                   ///< lift's cost without the embedder's per-call bookkeeping of
                                   ///< callAsync() (its record, its handle).
    AsyncHostImportResolvesAtOnce, ///< A sync-typed export whose async host import resolves in its start,
                                   ///< called as SyncExport is.
};

/// How the host calls a scenario's export.
enum class AsyncCallStyle : uint8_t
{
    Call,      ///< ComponentInstance::call(): the call returns its results.
    CallAsync, ///< ComponentStore::callAsync(), runUntil() and PendingCall::takeResults().
};

/// One row of AsyncScenarios: a scenario, the name measure.py and the report call it by, the guest's export
/// it calls and how.
struct AsyncScenarioRow
{
    AsyncScenario scenario;      ///< The scenario.
    std::string_view name;       ///< Its name.
    std::string_view exportName; ///< The export of AsyncCallGuest it calls.
    AsyncCallStyle style;        ///< How the host calls it.
};

/// Every scenario, in the report's order. The first is the one the others are measured against.
inline constexpr auto AsyncScenarios = std::to_array<AsyncScenarioRow>({
    { .scenario = AsyncScenario::SyncExport,
      .name = "sync-export",
      .exportName = "sync",
      .style = AsyncCallStyle::Call },
    { .scenario = AsyncScenario::AsyncExportReturnsAtOnce,
      .name = "async-export-returns-at-once",
      .exportName = "async",
      .style = AsyncCallStyle::CallAsync },
    { .scenario = AsyncScenario::AsyncExportCalledDirectly,
      .name = "async-export-called-directly",
      .exportName = "async",
      .style = AsyncCallStyle::Call },
    { .scenario = AsyncScenario::AsyncHostImportResolvesAtOnce,
      .name = "async-host-import-resolves-at-once",
      .exportName = "relay",
      .style = AsyncCallStyle::Call },
});

/// How many calls measure.py's instruction count is taken over (N), and how many come before them, left out
/// of the count (W): the steady state, (I(W + N) - I(W)) / N, as ExtensionBenchmark.hpp's Phases take it.
inline constexpr uint32_t AsyncIterations = 1'000;
/// The calls before them: W.
inline constexpr uint32_t AsyncWarmup = 100;

/// The argument every call passes.
inline constexpr uint32_t AsyncCallArgument = 41;

/// What each call adds to the guest's running total: the guest adds it in `sync` and `async`, and the host
/// import in `relay`. The k-th call of a run returns k times AsyncCallAdded, so that a run of N calls
/// checksums to AsyncCallAdded × N(N + 1) / 2, whatever the scenario; a call that does not do its part
/// (a result not lowered, an import not called) is told by it.
inline constexpr uint32_t AsyncCallAdded = 1;

/// When the host import `host` settles its call.
enum class HostSettles : uint8_t
{
    AtOnce,     ///< In its start: the call never waits. What the benchmark measures.
    AtNextTurn, ///< In work deferred to the store's loop: a call of it needs a turn, which the probe refuses.
};

/// What the guest's async export does.
enum class AsyncGuestShape : uint8_t
{
    ReturnsAtOnce, ///< It calls `task.return` and exits before it blocks. What the benchmark measures.
    YieldsOnce,    ///< It yields to the loop and returns from its callback: it suspends once, which the probe
                   ///< refuses.
};

/// What a run is configured with: the two things a test varies to make the "at once" probe refuse. The
/// benchmark's own runs use the defaults.
struct AsyncRunConfig
{
    HostSettles hostSettles = HostSettles::AtOnce;               ///< When the host import settles.
    AsyncGuestShape guestShape = AsyncGuestShape::ReturnsAtOnce; ///< What the async export does.
};

/// Runs @p scenario: loads the guest (a component with a running total in a core global: `sync` adds its
/// argument plus AsyncCallAdded to it and returns it; `async`, async-typed and lifted with a callback, does
/// the same and returns it through `task.return`; `relay` passes its argument to the async host import
/// `host`, which resolves with it plus AsyncCallAdded, and adds that to the total) on @p engine, instantiates
/// it in a fresh store with the host import settling as @p runConfig says, and calls the scenario's export @p
/// iterations times with AsyncCallArgument.
/// @param scenario What is called, and how.
/// @param engine What runs it.
/// @param iterations How many calls.
/// @param runConfig When the host settles, and what the async export does.
/// A call that suspends is refused: before the calls it counts, one probe call of the export, started with
/// ComponentStore::callAsync(), must have returned when callAsync() did and left the store's loop idle; and
/// each callAsync() of a CallAsync scenario must have returned by then.
/// @return The sum of what the calls returned, AsyncCallAdded × @p iterations × (@p iterations + 1) / 2 when
///         each did its part; or the step that failed, described.
[[nodiscard]] std::expected<uint64_t, std::string> runAsyncScenario(AsyncScenario scenario,
                                                                    isoline::api::ExecutionEngine engine,
                                                                    uint32_t iterations,
                                                                    AsyncRunConfig runConfig);

} // namespace isoline::benchmarks::component
