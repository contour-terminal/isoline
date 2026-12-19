// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>

/// The extension benchmark (plan P11 Task 23): the C guest of tests/component/extension driven through
/// `load`, `update` and `render` by three call paths over the same core module, so that P9 knows what moving
/// Contour's extension host from its hand-written codec to Isoline's component calls costs.
/// ExtensionBenchmarkMain.cpp is the composition root measure.py runs; the tests drive the same runs.
namespace isoline::benchmarks::component
{

/// How the host calls the extension.
enum class CallPath : uint8_t
{
    Dynamic,     ///< Component calls on canonical::Values: ComponentInstance::call, IHostComponentFunction.
    Typed,       ///< Component calls through the typed bindings: TypedFunction, makeTypedHostFunction.
    HandWritten, ///< The component's main core module, called through Contour's codec (HandWrittenCodec.hpp).
};

/// What a run repeats.
enum class Phase : uint8_t
{
    Load,   ///< `load(config)`.
    Update, ///< `update(title(...))`, after one load.
    Render, ///< `render(120, 1)`, after one load and one update.
};

/// One row of CallPaths: a path and the name measure.py and the report call it by.
struct CallPathRow
{
    CallPath path;         ///< The path.
    std::string_view name; ///< Its name.
};

/// Every call path, in the report's order.
inline constexpr auto CallPaths = std::to_array<CallPathRow>({
    { .path = CallPath::Dynamic, .name = "dynamic" },
    { .path = CallPath::Typed, .name = "typed" },
    { .path = CallPath::HandWritten, .name = "hand-written" },
});

/// One row of Phases: a phase, its name, the calls the measurement counts, and the calls before them it
/// leaves out. A count is the steady state, the cost a session pays per call once it runs: the first calls
/// also pay for what is set up once (a lazily built plan, the host allocator finding its feet), which a
/// session pays once, not per call, so the measurement takes the calls after a warm-up, (I(W + N) - I(W)) /
/// N.
struct PhaseRow
{
    Phase phase;           ///< The phase.
    std::string_view name; ///< Its name.
    uint32_t iterations;   ///< How many calls the instruction count is taken over: N.
    uint32_t warmup;       ///< How many calls of the phase come before them, left out of the count: W.
};

/// Every phase, in the report's order.
inline constexpr auto Phases = std::to_array<PhaseRow>({
    { .phase = Phase::Load, .name = "load", .iterations = 1'000, .warmup = 100 },
    { .phase = Phase::Update, .name = "update", .iterations = 1'000, .warmup = 100 },
    { .phase = Phase::Render, .name = "render", .iterations = 1'000, .warmup = 100 },
});

/// One row of Engines: an execution engine and its name.
struct EngineRow
{
    isoline::api::ExecutionEngine engine; ///< The engine.
    std::string_view name;                ///< Its name.
};

/// Every execution engine the build provides, each at the dispatch EngineConfig defaults to (bestDispatch()).
/// The compiled engine is given the probe's CPU features and the proposals its compiler compiles
/// (engineConfigOf()); it is the engine Contour ships, so its typed / hand-written ratio is the one that
/// weighs most (isoline#55).
inline constexpr auto Engines = std::to_array<EngineRow>({
    { .engine = isoline::api::ExecutionEngine::Reference, .name = "reference" },
    { .engine = isoline::api::ExecutionEngine::Interpreter, .name = "interpreter" },
    { .engine = isoline::api::ExecutionEngine::Compiled, .name = "compiled" },
});

/// The surface `render` is called for: Contour's status line, 120 columns by one row.
inline constexpr uint32_t RenderColumns = 120;
/// The surface's rows.
inline constexpr uint32_t RenderRows = 1;
/// The title each `update` carries, as a shell's prompt sets it.
inline constexpr std::string_view UpdateTitle = "christian@box: ~/projects/contour (master)";

/// The row of @p name in @p rows: a CallPaths, Phases or Engines row.
/// @param rows The table.
/// @param name The name.
/// @return The row; none when no row has that name.
template <typename Row, std::size_t Count>
[[nodiscard]] constexpr std::optional<Row> rowNamed(std::array<Row, Count> const& rows,
                                                    std::string_view name) noexcept
{
    for (auto const& row: rows)
        if (row.name == name)
            return row;
    return std::nullopt;
}

/// One run: the guest's bytes, the path and engine, and the phase repeated so many times.
struct ExtensionRunRequest
{
    std::span<std::byte const> component; ///< The guest: tests/component/extension/guest.wasm.
    CallPath path = CallPath::Typed;      ///< How the host calls it.
    isoline::api::ExecutionEngine engine = isoline::api::ExecutionEngine::Reference; ///< What runs it.
    Phase phase = Phase::Render;                                                     ///< What is repeated.
    uint32_t iterations = 0; ///< How many times; 0 runs only what the phase follows.
};

/// What a run saw: the same on every path, which is what the paths are compared by.
struct ExtensionRunResult
{
    uint32_t eventKinds = 0;           ///< The last load's answer, as its bits; 0 before one.
    uint32_t renderRequest = 0;        ///< The last update's answer, as its case index; 0 before one.
    std::vector<uint8_t> rendered {};  ///< The last render's bytes; empty before one.
    std::vector<std::string> logs {};  ///< Every host.log call, as `<level index> <message>`.
    std::vector<uint32_t> frames {};   ///< Every host.request-frame call's delay.
    std::vector<std::string> commands; ///< Every host.run-command call's name.
    uint32_t calls = 0;                ///< The exports the run called.

    bool operator==(ExtensionRunResult const&) const = default;
};

/// Which step of a run failed.
enum class ExtensionRunError : uint8_t
{
    LoadFailed,        ///< The component did not load.
    InstantiateFailed, ///< It did not instantiate.
    ExportMissing,     ///< It lacks an export the world requires, or one is of another type.
    CallFailed,        ///< A call failed.
};

/// A failed run: the step, and what the engine or codec said.
struct ExtensionRunFailure
{
    ExtensionRunError error = ExtensionRunError::LoadFailed; ///< The step.
    std::string detail;                                      ///< Its description.
};

/// Runs one request: loads the component, instantiates it in a fresh store, and makes the calls its phase
/// asks for, the host answering as HostServices does on every path.
/// @param request The run.
/// @return What it saw; or the step that failed.
[[nodiscard]] std::expected<ExtensionRunResult, ExtensionRunFailure> runExtension(
    ExtensionRunRequest const& request);

/// A checksum of @p result, which measure.py compares across paths: FNV-1a over its fields.
/// @param result The result.
/// @return The checksum.
[[nodiscard]] uint64_t checksumOf(ExtensionRunResult const& result) noexcept;

} // namespace isoline::benchmarks::component
