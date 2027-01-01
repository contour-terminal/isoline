// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostArchitecture.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/binary/BodyUnits.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FunctionArena.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/testing/TableTarget.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/runtime/testing/ThreadCpuTime.hpp>
#include <isoline/text/TextError.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::I64;
using isoline::binary::ValueType;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::ModuleBuilder;
using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompiledCode;
using isoline::compiler::CompileError;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::Compiler;
using isoline::compiler::compileReservationOf;
using isoline::execution::testing::configFor;
using isoline::runtime::CountingArena;
using isoline::runtime::ExecutionMode;
using isoline::validate::ValidatedModule;

namespace
{

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::OperatingSystemAbi;

/// The architecture P5's hostile caps (Hostile.*) are compiled for, on every host; arm64's are
/// Arm64Hostile.*, which share the checks below (P6 Task 15).
constexpr auto P5Architecture = Architecture::X64;

/// A compile for @p architecture on every host, in @p mode, with @p features, under @p abi; the host's ABI
/// when none.
[[nodiscard]] isoline::compiler::CompileConfig hostileConfigFor(
    Architecture architecture,
    isoline::runtime::ExecutionMode mode,
    isoline::compiler::machine::CpuFeatures features,
    std::optional<OperatingSystemAbi> abi = {})
{
    auto config = configFor(architecture, mode, features);
    if (abi)
        config.target.abi = *abi;
    return config;
}

/// The compile P5's caps are for: x86-64's, on every host.
[[nodiscard]] isoline::compiler::CompileConfig hostileConfig(isoline::runtime::ExecutionMode mode,
                                                             isoline::compiler::machine::CpuFeatures features)
{
    return hostileConfigFor(P5Architecture, mode, features);
}

/// A budget no hostile shape reaches: what bounds the shapes here is the compiler's own accounting, which
/// the tests read off the arena, while the memory cap of the [.hostile] run bounds what is really allocated.
constexpr auto LargeBudget = uint64_t { 1 } << 40;

/// One function's window of a compile: from its reservation to the next function's.
struct FunctionWindow
{
    uint64_t reservation = 0; ///< What it reserved: its bound, and what its liveness charged on top of it.
    uint64_t baseline = 0;    ///< The bytes allocated when it reserved: the module's, the code so far.
    uint64_t peak = 0;        ///< The most bytes allocated at once within the window.
    /// What the window allocated that was still allocated when the next window opened: the artifact's
    /// containers (the code, its fixups and labels), which grow by doubling; zero for the last window, which
    /// no window closes.
    uint64_t kept = 0;
};

/// A free a MeasuringArena passed upstream after the cancellation: what releaseOf() frees again.
struct FreedPiece
{
    std::size_t bytes = 0;     ///< Its size.
    std::size_t alignment = 0; ///< Its alignment.
};

/// Whether a MeasuringArena keeps every allocation it has not seen freed, for each window's kept bytes.
enum class AllocationTracking : uint8_t
{
    Totals,         ///< Totals and peaks only: cheap enough not to slow what it measures.
    EachAllocation, ///< Every live allocation too, so that each window knows what it kept
                    ///< (FunctionWindow::kept).
};

/// A counting arena that also measures what is allocated, reservations aside: per function (each window
/// opens at the reservation that follows a release, as the compiler gives back what is left of a function's
/// before it reserves the next one's; a reservation with no release before it, liveness's charge, adds to
/// its function's) and for the whole compile. It can cancel a compile from its own thread once a
/// given allocation is made (cancelAt), or tell another thread (started()).
class MeasuringArena final: public isoline::runtime::ICountingArena
{
  public:
    explicit MeasuringArena(uint64_t budget,
                            AllocationTracking tracking = AllocationTracking::Totals) noexcept:
        _arena { budget, *std::pmr::new_delete_resource() }, _tracking { tracking }
    {
    }

    [[nodiscard]] uint64_t budget() const noexcept override { return _arena.budget(); }
    [[nodiscard]] uint64_t charged() const noexcept override { return _arena.charged(); }
    [[nodiscard]] uint64_t reserved() const noexcept override { return _arena.reserved(); }
    [[nodiscard]] uint64_t peak() const noexcept override { return _arena.peak(); }
    [[nodiscard]] std::expected<void, isoline::runtime::ArenaBudgetExceeded> reserve(
        uint64_t bytes) noexcept override
    {
        if (!_windows.empty() && !_isAfterRelease)
        {
            _windows.back().reservation += bytes;
            return _arena.reserve(bytes);
        }
        _isAfterRelease = false;
        if (!_windows.empty())
            for (auto const& [pointer, allocation]: _live)
                if (allocation.window == _windows.size() - 1)
                    _windows.back().kept += allocation.bytes;
        _windows.push_back(
            FunctionWindow { .reservation = bytes, .baseline = allocated(), .peak = allocated(), .kept = 0 });
        return _arena.reserve(bytes);
    }
    void release(uint64_t bytes) noexcept override
    {
        _isAfterRelease = true;
        _arena.release(bytes);
    }
    [[nodiscard]] std::optional<isoline::runtime::ArenaRefusal> lastRefusal() const noexcept override
    {
        return _arena.lastRefusal();
    }

    /// Each function's window, in code order.
    [[nodiscard]] std::span<FunctionWindow const> windows() const noexcept { return _windows; }

    /// The most bytes allocated at once over the compile, reservations aside.
    [[nodiscard]] uint64_t allocationPeak() const noexcept { return _allocationPeak; }

    /// The bytes allocated now, reservations aside: what another thread reads at the moment it cancels.
    [[nodiscard]] uint64_t allocated() const noexcept { return _allocated.load(std::memory_order_relaxed); }

    /// The allocations made so far.
    [[nodiscard]] uint64_t allocations() const noexcept
    {
        return _allocations.load(std::memory_order_acquire);
    }

    /// From now on, times each free passed upstream and keeps its shape: called by the thread that cancels
    /// the compile, just before it does.
    void timeFreesFromNow() noexcept { _isTimingFrees.store(true, std::memory_order_release); }

    /// The time the frees took upstream since timeFreesFromNow(): read by the compile's thread once it
    /// returned.
    [[nodiscard]] std::chrono::nanoseconds released() const noexcept { return _released; }

    /// The CPU time the compile's thread spent in those frees, in runtime::testing::threadCpuTicks(): read by
    /// the compile's thread once it returned.
    [[nodiscard]] uint64_t releasedCpuTicks() const noexcept { return _releasedCpuTicks; }

    /// The frees passed upstream since timeFreesFromNow(), in order: read by the compile's thread once it
    /// returned.
    [[nodiscard]] std::span<FreedPiece const> freed() const noexcept { return _freed; }

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        auto* const pointer = _arena.allocate(bytes, alignment);
        auto const allocated = _allocated.fetch_add(bytes, std::memory_order_relaxed) + bytes;
        _allocationPeak = std::max(_allocationPeak, allocated);
        if (!_windows.empty())
            _windows.back().peak = std::max(_windows.back().peak, allocated);
        _allocations.fetch_add(1, std::memory_order_release);
        if (_tracking == AllocationTracking::EachAllocation)
            _live.emplace(pointer, Allocation { .bytes = bytes, .window = _windows.size() - 1 });
        return pointer;
    }
    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
    {
        if (_tracking == AllocationTracking::EachAllocation)
            _live.erase(pointer);
        _allocated.fetch_sub(bytes, std::memory_order_relaxed);
        if (!_isTimingFrees.load(std::memory_order_acquire))
        {
            _arena.deallocate(pointer, bytes, alignment);
            return;
        }
        auto const started = std::chrono::steady_clock::now();
        auto const startedCpu = isoline::runtime::testing::threadCpuTicks();
        _arena.deallocate(pointer, bytes, alignment);
        _releasedCpuTicks += isoline::runtime::testing::threadCpuTicks() - startedCpu;
        _released += std::chrono::steady_clock::now() - started;
        _freed.push_back(FreedPiece { .bytes = bytes, .alignment = alignment });
    }
    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

    /// One allocation not yet freed: its size and the window it was made in (SIZE_MAX before the first).
    struct Allocation
    {
        std::size_t bytes;
        std::size_t window;
    };

    CountingArena _arena;
    AllocationTracking _tracking;
    std::vector<FunctionWindow> _windows;
    std::unordered_map<void*, Allocation> _live;
    std::atomic<uint64_t> _allocated { 0 }; ///< Written by the compile, read by the thread that cancels it.
    uint64_t _allocationPeak = 0;
    bool _isAfterRelease =
        true; ///< Whether the next reservation opens a window: no reservation since a release.
    std::atomic<uint64_t> _allocations { 0 };
    std::atomic<bool> _isTimingFrees { false }; ///< Set by the thread that cancels, read by the compile's.
    std::chrono::nanoseconds _released {};      ///< The compile's thread's alone.
    uint64_t _releasedCpuTicks = 0;             ///< The compile's thread's alone.
    std::vector<FreedPiece> _freed;             ///< The compile's thread's alone.
};

/// The module @p builder builds, validated with every feature and the default decode limits.
[[nodiscard]] std::shared_ptr<ValidatedModule const> validated(ModuleBuilder const& builder)
{
    auto module =
        ValidatedModule::load(builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// A compile of @p module for @p config on @p arena.
[[nodiscard]] std::expected<CompiledCode, CompileError> compileOn(ValidatedModule const& module,
                                                                  CompileConfig const& config,
                                                                  isoline::runtime::ICountingArena& arena,
                                                                  CompileCancellation const& cancellation)
{
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    return Compiler { config, **target, arena, cancellation }.compile(module, {});
}

/// @p count copies of @p piece.
[[nodiscard]] Bytes repeated(Bytes const& piece, std::size_t count)
{
    auto out = Bytes {};
    out.reserve(piece.size() * count);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        out.insert(out.end(), piece.begin(), piece.end());
    return out;
}

/// Appends @p piece to @p body.
void append(Bytes& body, Bytes const& piece)
{
    body.insert(body.end(), piece.begin(), piece.end());
}

/// The block type of the type at @p typeIndex, as a block, loop or if takes it (a non-negative s33).
[[nodiscard]] Bytes typeIndexBlockType(uint32_t typeIndex)
{
    return isoline::binary::testing::encodeS64(typeIndex);
}

/// 100'000 nested blocks around a nop.
[[nodiscard]] std::shared_ptr<ValidatedModule const> nestedBlocks()
{
    constexpr auto Depth = std::size_t { 100'000 };
    auto body = repeated({ 0x02, 0x40 }, Depth);
    body.push_back(0x01);
    body.insert(body.end(), Depth, 0x0B);
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, std::move(body));
    return validated(builder);
}

/// 70 br_tables of 65'520 labels each, every one inside a loop that takes an i32 and a block that gives one:
/// each label passes the loop's argument on, to the loop (a back edge, polled) or out of the block,
/// alternately, so that every switch edge is a critical edge with a block argument.
[[nodiscard]] std::shared_ptr<ValidatedModule const> switchLoops()
{
    constexpr auto Tables = std::size_t { 70 };
    constexpr auto Labels = uint32_t { 65'520 };
    auto table = Bytes { 0x0E };
    append(table, isoline::binary::testing::encodeU32(Labels));
    for (auto const label: std::views::iota(uint32_t { 0 }, Labels))
        table.push_back(static_cast<uint8_t>(label % 2));
    table.push_back(0x00);
    // local.get 0; block (type 1) loop (type 1) local.get 0 br_table … end end drop
    auto one = Bytes { 0x20, 0x00, 0x02 };
    append(one, typeIndexBlockType(1));
    one.push_back(0x03);
    append(one, typeIndexBlockType(1));
    append(one, { 0x20, 0x00 });
    append(one, table);
    append(one, { 0x0B, 0x0B, 0x1A });
    auto body = repeated(one, Tables);
    append(body, { 0x20, 0x00 });
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I32 } })
        .type(FuncType { .params = { I32 }, .results = { I32 } })
        .function(0, {}, std::move(body));
    return validated(builder);
}

/// 50'000 i64 locals, each incremented inside a loop and all of them summed after it into the result: every
/// one is live across the loop, a loop parameter of its own.
[[nodiscard]] std::shared_ptr<ValidatedModule const> localsAcrossALoop()
{
    constexpr auto Locals = uint32_t { 50'000 };
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    auto body = Bytes { 0x03, 0x40 };
    for (auto const local: std::views::iota(uint32_t { 1 }, Locals + 1))
    {
        append(body, localGet(local));
        append(body, { 0x42, 0x01, 0x7C }); // i64.const 1, i64.add
        append(body, localSet(local));
    }
    append(body, { 0x20, 0x00, 0x0D, 0x00, 0x0B }); // local.get 0, br_if 0, end
    append(body, localGet(1));
    for (auto const local: std::views::iota(uint32_t { 2 }, Locals + 1))
    {
        append(body, localGet(local));
        body.push_back(0x7C);
    }
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I64 } })
        .function(0, std::vector(Locals, I64), std::move(body));
    return validated(builder);
}

/// 50'000 i64 locals, each incremented inside a loop after a br_table of 65'520 labels to one block, and all
/// of them summed after the loop: every one is live across the switch, whose block is its edge block's
/// predecessor once per label. A liveness that walked each label would push 3 × 10⁹ predecessors.
[[nodiscard]] std::shared_ptr<ValidatedModule const> localsAcrossASwitch()
{
    constexpr auto Locals = uint32_t { 50'000 };
    constexpr auto Labels = uint32_t { 65'520 };
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    // loop, block, local.get 0, br_table 0 … 0, end
    auto body = Bytes { 0x03, 0x40, 0x02, 0x40, 0x20, 0x00, 0x0E };
    append(body, isoline::binary::testing::encodeU32(Labels));
    body.insert(body.end(), Labels + 1, 0x00);
    body.push_back(0x0B);
    for (auto const local: std::views::iota(uint32_t { 1 }, Locals + 1))
    {
        append(body, localGet(local));
        append(body, { 0x42, 0x01, 0x7C }); // i64.const 1, i64.add
        append(body, localSet(local));
    }
    append(body, { 0x20, 0x00, 0x0D, 0x00, 0x0B }); // local.get 0, br_if 0, end
    append(body, localGet(1));
    for (auto const local: std::views::iota(uint32_t { 2 }, Locals + 1))
    {
        append(body, localGet(local));
        body.push_back(0x7C);
    }
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I64 } })
        .function(0, std::vector(Locals, I64), std::move(body));
    return validated(builder);
}

/// 100'000 nested loops around 50'000 distinct local.sets: 5 × 10⁹ loop parameters, uncapped.
[[nodiscard]] std::shared_ptr<ValidatedModule const> loopsAroundSets()
{
    constexpr auto Depth = std::size_t { 100'000 };
    constexpr auto Locals = uint32_t { 50'000 };
    auto body = repeated({ 0x03, 0x40 }, Depth);
    for (auto const local: std::views::iota(uint32_t { 0 }, Locals))
    {
        append(body, { 0x41, 0x00 });
        append(body, isoline::binary::testing::localSet(local));
    }
    body.insert(body.end(), Depth, 0x0B);
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, std::vector(Locals, I32), std::move(body));
    return validated(builder);
}

/// An if whose two arms set 10'000 locals to different constants, all read after it: 10'000 block
/// parameters at the merge.
[[nodiscard]] std::shared_ptr<ValidatedModule const> wideMerge()
{
    constexpr auto Locals = uint32_t { 10'000 };
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    auto body = Bytes { 0x20, 0x00, 0x04, 0x40 };
    for (auto const local: std::views::iota(uint32_t { 1 }, Locals + 1))
    {
        append(body, { 0x41, 0x01 });
        append(body, localSet(local));
    }
    body.push_back(0x05);
    for (auto const local: std::views::iota(uint32_t { 1 }, Locals + 1))
    {
        append(body, { 0x41, 0x02 });
        append(body, localSet(local));
    }
    body.push_back(0x0B);
    append(body, localGet(1));
    for (auto const local: std::views::iota(uint32_t { 2 }, Locals + 1))
    {
        append(body, localGet(local));
        body.push_back(0x6A);
    }
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I32 } })
        .function(0, std::vector(Locals, I32), std::move(body));
    return validated(builder);
}

/// @p count functions of the type of 1'000 i64 parameters and no result, each empty: almost nothing of the
/// module per function, and the most an entry adapter moves.
[[nodiscard]] std::shared_ptr<ValidatedModule const> manyTinyFunctions(uint32_t count,
                                                                       std::vector<ValueType> params)
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = std::move(params), .results = {} });
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        builder.function(0, {}, {});
    return validated(builder);
}

/// A hostile shape, by name, and what becomes of it.
struct HostileShape
{
    /// Its case's name after "Hostile.hostileShapesStayWithinTheBudget.", and so its ctest entry's
    /// (tests/CMakeLists.txt reads it from this table).
    std::string_view entry;
    std::string_view name;                            ///< What it is.
    std::shared_ptr<ValidatedModule const> (*make)(); ///< Its module, of one function.
    /// The named error a compile refuses it with whatever its budget and artifact cap; none when it compiles.
    std::optional<CompileErrorCode> refusal = std::nullopt;
    /// The named error a compile under the default LoadLimits::maxCompileBytes and CompileLimits refuses it
    /// with; none when it compiles there.
    std::optional<CompileErrorCode> defaultRefusal = std::nullopt;
};

// Under the default budget: the nested blocks compile; the switches, the locals and the loops are past
// maxCompileBytes, refused before any of their work; the merge's spills are past the artifact cap.
constexpr auto PastTheBudget = CompileErrorCode::BudgetExceeded;

/// Review Focus 5's shapes, one function each.
constexpr auto HostileShapes = std::array {
    HostileShape { .entry = "nested_blocks", .name = "100'000 nested blocks", .make = &nestedBlocks },
    HostileShape { .entry = "switch_loops",
                   .name = "70 br_tables of 65'520 labels to a loop with an argument",
                   .make = &switchLoops,
                   .defaultRefusal = PastTheBudget },
    HostileShape { .entry = "locals_across_a_loop",
                   .name = "50'000 locals live across a loop",
                   .make = &localsAcrossALoop,
                   .defaultRefusal = PastTheBudget },
    HostileShape { .entry = "locals_across_a_switch",
                   .name = "50'000 locals live across a loop's br_table of 65'520 labels to one block",
                   .make = &localsAcrossASwitch,
                   .defaultRefusal = PastTheBudget },
    HostileShape { .entry = "loops_around_sets",
                   .name = "100'000 nested loops around 50'000 local.sets",
                   .make = &loopsAroundSets,
                   .refusal = CompileErrorCode::TooManyBlockParameters,
                   .defaultRefusal = PastTheBudget },
    HostileShape { .entry = "wide_merge", .name = "10'000 block parameters at a merge", .make = &wideMerge },
};

/// Limits whose artifact cap no shape reaches: what a measurement of the compile memory compiles under.
[[nodiscard]] CompileConfig uncapped(CompileConfig config)
{
    config.limits.artifactBytesFloor = isoline::compiler::MaxModuleCodeBytes;
    config.limits.artifactBytesCeiling = isoline::compiler::MaxModuleCodeBytes;
    return config;
}

/// uncapped() of P5's compile.
[[nodiscard]] CompileConfig uncappedConfig(ExecutionMode mode = ExecutionMode::Production)
{
    return uncapped(hostileConfig(mode, {}));
}

/// What a compile of @p module on @p arena has measured of @p function, its function, for a failure's
/// message.
[[nodiscard]] std::string describe(std::expected<CompiledCode, CompileError> const& compiled,
                                   MeasuringArena const& arena,
                                   ValidatedModule const& module,
                                   isoline::binary::Function const& function,
                                   Architecture architecture = P5Architecture)
{
    auto const outcome = compiled ? std::format("{} bytes of code", compiled->code.size())
                                  : isoline::compiler::describe(compiled.error());
    return std::format("{}; {} units, reservation {}, allocation peak {}, arena peak {}",
                       outcome,
                       isoline::binary::bodyUnits(function),
                       compileReservationOf(module.module(), function, architecture, {}),
                       arena.allocationPeak(),
                       arena.peak());
}

/// Review Focus 5, for @p shape. Under the default limits it compiles, or is refused with its named error,
/// never past LoadLimits::maxCompileBytes. On a budget and an artifact cap it does not reach, what it
/// allocates stays within the bound its function reserved (its units' weights, CompileWeights, and
/// CompileFunctionOverheadBytes), which was charged before any of its work and covers all of it, the code
/// buffer included. In @p mode: each of ShapeModes is a case of its own, Deterministic adding a countdown to
/// every poll. Run capped (tests/CMakeLists.txt's isoline_hostile entries). Compiled for @p architecture
/// under @p abi (the host's when none), on every host.
void checkHostileShape(HostileShape const& shape,
                       Architecture architecture,
                       std::optional<OperatingSystemAbi> abi,
                       ExecutionMode mode)
{
    auto const defaultBudget = isoline::api::LoadLimits {}.maxCompileBytes;
    auto const module = shape.make();
    auto const& function = module->module().code.front();
    auto const units = isoline::binary::bodyUnits(function);
    {
        auto arena = MeasuringArena { defaultBudget };
        auto const compiled =
            compileOn(*module, hostileConfigFor(architecture, mode, {}, abi), arena, CompileCancellation {});
        INFO(shape.name << " under the defaults: "
                        << describe(compiled, arena, *module, function, architecture));
        CHECK(compiled.has_value() == !shape.defaultRefusal.has_value());
        if (!compiled && shape.defaultRefusal)
        {
            CHECK(compiled.error().code == *shape.defaultRefusal);
            CHECK(compiled.error().function == 0);
        }
        CHECK(arena.peak() <= defaultBudget);
        CHECK(arena.charged() == 0);
    }
    auto arena = MeasuringArena { LargeBudget };
    auto const compiled = compileOn(
        *module, uncapped(hostileConfigFor(architecture, mode, {}, abi)), arena, CompileCancellation {});
    INFO(shape.name << ": " << describe(compiled, arena, *module, function, architecture));
    CHECK(compiled.has_value() == !shape.refusal.has_value());
    if (!compiled && shape.refusal)
        CHECK(compiled.error().code == *shape.refusal);
    std::println("{} ({}): {} units, {} bytes allocated at the peak, {} per unit",
                 shape.name,
                 mode == ExecutionMode::Production ? "Production" : "Deterministic",
                 units,
                 arena.allocationPeak(),
                 arena.allocationPeak() / std::max(units, uint64_t { 1 }));
    CHECK(arena.allocationPeak() <= arena.windows().front().reservation);
    CHECK(arena.peak() >= compileReservationOf(module->module(), function, architecture, {}));
    CHECK(arena.charged() == 0);
}

/// A suite the hostile shapes run in: its cases' name prefix, and the compile they check.
struct ShapeSuite
{
    std::string_view prefix;               ///< Each case's name before its shape's entry.
    Architecture architecture;             ///< What the shapes compile for, on every host.
    std::optional<OperatingSystemAbi> abi; ///< Under which ABI; the host's when none.
};

/// The suites: P5's caps, x86-64's under the host's ABI; and arm64's (P6 Task 15) under a row with BTI pads
/// (SystemV) and one without (Apple, standing for Windows: the same code, CrossHost.abiRowsDiffer), within
/// the budget arm64's weights reserve or refused with their named error.
[[nodiscard]] std::span<ShapeSuite const> shapeSuites()
{
    static auto const suites = std::to_array<ShapeSuite>({
        { .prefix = "Hostile.hostileShapesStayWithinTheBudget.",
          .architecture = P5Architecture,
          .abi = std::nullopt },
        { .prefix = "Arm64Hostile.hostileShapesStayWithinTheBudget.",
          .architecture = Architecture::Arm64,
          .abi = OperatingSystemAbi::SystemV },
        { .prefix = "Arm64Hostile.hostileShapesStayWithinTheBudgetUnpadded.",
          .architecture = Architecture::Arm64,
          .abi = OperatingSystemAbi::Apple },
    });
    return suites;
}

/// A mode the hostile shapes compile in, and its cases' name suffix.
struct ShapeMode
{
    std::string_view suffix; ///< Each case's name after its shape's entry and a dot.
    ExecutionMode mode;      ///< What the shapes compile in.
};

/// The modes, each case one of its own: a debug build verifies the function after every pass, and the
/// largest shape's two compiles in one case came close to its entry's limit under a sanitizer on arm64.
constexpr auto ShapeModes = std::array {
    ShapeMode { .suffix = "Production", .mode = ExecutionMode::Production },
    ShapeMode { .suffix = "Deterministic", .mode = ExecutionMode::Deterministic },
};

/// The case of the row at @p Case of HostileShapes × ShapeModes (shape-major) in the suite at @p Suite of
/// shapeSuites().
template <std::size_t Suite, std::size_t Case>
void hostileShapeCase()
{
    auto const& suite = shapeSuites()[Suite];
    checkHostileShape(HostileShapes[Case / ShapeModes.size()],
                      suite.architecture,
                      suite.abi,
                      ShapeModes[Case % ShapeModes.size()].mode);
}

/// Registers one [.hostile] case per row of HostileShapes and mode of ShapeModes in the suite at @p Suite,
/// its prefix, the shape's entry and the mode's suffix
/// (Hostile.hostileShapesStayWithinTheBudget.<entry>.<mode>), in their order; noexcept as TEST_CASE's own
/// registration is: a failure at static initialization ends the binary.
template <std::size_t Suite, std::size_t... Case>
bool registerHostileShapeCases(std::index_sequence<Case...> /*rows*/) noexcept
{
    static auto const names =
        std::array { (std::string { shapeSuites()[Suite].prefix }
                      + std::string { HostileShapes[Case / ShapeModes.size()].entry } + "."
                      + std::string { ShapeModes[Case % ShapeModes.size()].suffix })... };
    (Catch::AutoReg { Catch::makeTestInvoker(&hostileShapeCase<Suite, Case>),
                      CATCH_INTERNAL_LINEINFO,
                      Catch::StringRef {},
                      Catch::NameAndTags { names[Case], "[.hostile]" } },
     ...);
    return true;
}

/// Registers every suite's cases.
template <std::size_t... Suite>
bool registerHostileShapeSuites(std::index_sequence<Suite...> /*suites*/) noexcept
{
    return (registerHostileShapeCases<Suite>(
                std::make_index_sequence<HostileShapes.size() * ShapeModes.size()> {})
            && ...);
}

// One case per suite, shape and mode, each its own ctest entry: together they came close to one entry's limit
// under a sanitizer on a busy host.
[[maybe_unused]] auto const hostileShapeCasesRegistered =
    registerHostileShapeSuites(std::make_index_sequence<3> {});

} // namespace

namespace
{

/// @p values i32 locals, each set from the parameter before @p ifs ifs in a row and all of them summed after
/// them: every one is live into every block of the run, values × blocks live-in entries from a body linear in
/// the two, which no reservation linear in the body bounds.
[[nodiscard]] std::shared_ptr<ValidatedModule const> valuesAcrossBlocks(uint32_t values, std::size_t ifs)
{
    using isoline::binary::testing::encodeS64;
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    auto body = Bytes {};
    for (auto const local: std::views::iota(uint32_t { 1 }, values + 1))
    {
        append(body, { 0x20, 0x00, 0x41 }); // local.get 0, i32.const local
        append(body, encodeS64(local));
        body.push_back(0x6A); // i32.add
        append(body, localSet(local));
    }
    // local.get 0, if, local.get 0, i32.const 1, i32.add, local.set 0, end
    append(body, repeated({ 0x20, 0x00, 0x04, 0x40, 0x20, 0x00, 0x41, 0x01, 0x6A, 0x21, 0x00, 0x0B }, ifs));
    append(body, localGet(1));
    for (auto const local: std::views::iota(uint32_t { 2 }, values + 1))
    {
        append(body, localGet(local));
        body.push_back(0x6A);
    }
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I32 } })
        .function(0, std::vector(values, I32), std::move(body));
    return validated(builder);
}

/// The blocks valuesAcrossBlocks()'s values are live into across @p ifs ifs: three each, and two more.
[[nodiscard]] constexpr uint64_t blocksAcross(std::size_t ifs) noexcept
{
    return (uint64_t { 3 } * ifs) + 2;
}

static_assert(blocksAcross(2'048) == 6'146, "the counts the comments below state");

/// A run of liveInEntriesStayWithinTheReservation: the values live across a run of ifs.
struct LiveInRow
{
    uint32_t values;  ///< The values live across the run of ifs.
    std::size_t ifs;  ///< The ifs: three blocks each, and two more.
    uint64_t entries; ///< The live-in entries it has at least.
};

/// 2'048 values live across the 6'146 blocks of 2'048 ifs: 12.6 M live-in entries from a body of 22 K units.
constexpr auto DenseLiveIns =
    LiveInRow { .values = 2'048, .ifs = 2'048, .entries = uint64_t { 2'048 } * blocksAcross(2'048) };
/// 1'365 values, 2^23 + 682 entries, just past a power of two: where a table of the entries grown by
/// doubling holds twice what it needs, the most it ever holds past the charge.
constexpr auto PastAPowerOfTwoLiveIns =
    LiveInRow { .values = 1'365, .ifs = 2'048, .entries = (uint64_t { 1 } << 23U) + 1 };

/// Liveness is the one analysis quadratic in its input (values live across blocks × those blocks). What the
/// function of @p row allocates in @p mode stays within what it reserved, its liveness's charge included
/// (CompileLiveInEntryBytes per entry, ILiveInCharge), which is charged before the entries are stored; under
/// the default budget it compiles or is refused BudgetExceeded, never past the budget. It prints the bytes
/// per entry measured past the function's own bound, which docs/compiler.md records.
void checkLiveInEntries(LiveInRow const& row, ExecutionMode mode)
{
    auto const& [values, ifs, entries] = row;
    INFO(values << " values across " << ifs << " ifs");
    auto const module = valuesAcrossBlocks(values, ifs);
    auto const& function = module->module().code.front();
    INFO((mode == ExecutionMode::Production ? "Production" : "Deterministic"));
    {
        auto const defaultBudget = isoline::api::LoadLimits {}.maxCompileBytes;
        auto arena = MeasuringArena { defaultBudget };
        auto const compiled = compileOn(*module, hostileConfig(mode, {}), arena, CompileCancellation {});
        INFO("under the defaults: " << describe(compiled, arena, *module, function));
        if (!compiled)
            CHECK(compiled.error().code == CompileErrorCode::BudgetExceeded);
        CHECK(arena.peak() <= defaultBudget);
        CHECK(arena.charged() == 0);
    }
    auto arena = MeasuringArena { LargeBudget };
    auto const compiled = compileOn(*module, uncappedConfig(mode), arena, CompileCancellation {});
    INFO(describe(compiled, arena, *module, function));
    REQUIRE(compiled.has_value());
    auto const& window = arena.windows().front();
    auto const allocated = window.peak - window.baseline;
    auto const bound = compileReservationOf(module->module(), function, P5Architecture, {});
    auto const charged = (window.reservation - bound) / isoline::compiler::CompileLiveInEntryBytes;
    INFO("reservation " << window.reservation << ", " << charged << " live-in entries charged");
    CHECK(allocated <= window.reservation);
    CHECK(arena.allocationPeak() <= window.reservation);
    CHECK(charged >= entries);
    std::println(
        "live-in entries, {} values across {} ifs ({}): {} charged, {} bytes allocated past the bound "
        "of {}, {} per entry (CompileLiveInEntryBytes {})",
        values,
        ifs,
        mode == ExecutionMode::Production ? "Production" : "Deterministic",
        charged,
        allocated > bound ? allocated - bound : 0,
        bound,
        (allocated > bound ? allocated - bound : 0) / std::max(charged, uint64_t { 1 }),
        isoline::compiler::CompileLiveInEntryBytes);
    CHECK(arena.charged() == 0);
}

} // namespace

// One case per row and mode, each its own ctest entry: together they ran past one entry's limit under a
// sanitizer on a CI runner.
TEST_CASE("Hostile.liveInEntriesStayWithinTheReservation.dense.Production", "[.hostile]")
{
    checkLiveInEntries(DenseLiveIns, ExecutionMode::Production);
}

TEST_CASE("Hostile.liveInEntriesStayWithinTheReservation.dense.Deterministic", "[.hostile]")
{
    checkLiveInEntries(DenseLiveIns, ExecutionMode::Deterministic);
}

TEST_CASE("Hostile.liveInEntriesStayWithinTheReservation.pastAPowerOfTwo.Production", "[.hostile]")
{
    checkLiveInEntries(PastAPowerOfTwoLiveIns, ExecutionMode::Production);
}

TEST_CASE("Hostile.liveInEntriesStayWithinTheReservation.pastAPowerOfTwo.Deterministic", "[.hostile]")
{
    checkLiveInEntries(PastAPowerOfTwoLiveIns, ExecutionMode::Deterministic);
}

namespace
{

/// What each copy of a weight probe's piece adds to its compile, so that a test can see every copy compiled.
enum class ProbeReach : uint8_t
{
    Selections, ///< Instructions selected: its operations reach the selector.
    Blocks,     ///< Blocks alone, nothing to select: an empty loop.
};

/// One measurement of the weight column: a body of @p repetitions copies of @p piece (and @p locals declared
/// locals), whose units of @p weightClass are what it measures. What a probe's function allocates, less the
/// weights of its units of other classes, is its class's share; each class's weight (CompileWeights) is the
/// most share per unit of any of its probes, with half again of headroom.
struct WeightProbe
{
    isoline::compiler::CompileWeightClass weightClass; ///< What it measures.
    std::string_view name;                             ///< What its piece is.
    std::string_view piece;                            ///< One copy of its body's piece, stack-neutral.
    std::size_t repetitions = 0;                       ///< How many copies its body holds.
    uint32_t locals = 0;                               ///< The i64 locals it declares beyond the prelude's.
    ProbeReach reach = ProbeReach::Selections;         ///< What each copy adds.
    uint32_t parameters = 0; ///< The i64 parameters it takes beyond the prelude's, after them.
};

/// The module every probe's function lives in: $probe (params 0–1 i32, 2 i64, 3 f64, then the probe's own
/// i64 parameters; locals 4 i32 and 5 f32 ($f32, which moduleOf() seeds from 3 for a piece that reads it)
/// past those), first, so that its window is the first, then what its pieces reach: a 32-bit memory, a 64-bit
/// one ($wide) and a third ($other), whose accesses each lower differently, and GC's: a struct type ($pair),
/// an array type ($words) and globals of each and of anyref, which GC probes read and write (P20b Task 26). A
/// piece of a probe of its own parameters names its locals by name.
constexpr auto ProbeModuleBefore = std::string_view { R"wat((module
    (type $none (func))
    (type $two (func (param i32 i32) (result i32)))
    (type $twenty (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 f64 f64 f64 f64 f64 f64 f64 f64 f64 f64)
                        (result i64)))
    (import "env" "imported" (table $imported 1 funcref))
    (memory 1)
    (memory $wide i64 1)
    (memory $other 1)
    (table $table 4 funcref)
    (global $global (mut i32) (i32.const 0))
    (global $reference (mut funcref) (ref.func $callee))
    (data $data "abcdefgh")
    (elem $element func $callee)
    (type $pair (struct (field (mut i32)) (field (mut i64))))
    (type $words (array (mut i32)))
    (global $object (mut (ref null $pair)) (ref.null $pair))
    (global $array (mut (ref null $words)) (ref.null $words))
    (global $any (mut anyref) (ref.null any))
    (func $probe (param i32 i32 i64 f64))wat" };

/// What follows $probe's parameters: its result and its locals.
constexpr auto ProbeLocals = std::string_view { " (result i32) (local i32) (local $f32 f32)" };

/// What follows $probe's locals and body: its result reads the i32, i64, f64 and f32 values the pieces write,
/// so that no piece's chain of values is dead, which the passes would remove before it is measured.
constexpr auto ProbeModuleAfter = std::string_view { R"wat(
        local.get 0 local.get 2 i32.wrap_i64 i32.add local.get 3 i64.reinterpret_f64 i32.wrap_i64 i32.add
        local.get $f32 i32.reinterpret_f32 i32.add)
    (func $callee (type $two) local.get 0)
    (func $nothing (type $none))
    (func $wide (type $twenty) i64.const 0)))wat" };

/// Twenty arguments to $wide: ten i64, ten f64, the most a Wasm call passes in registers and then some.
constexpr auto WideCall = "local.get 2 local.get 2 local.get 2 local.get 2 local.get 2 local.get 2 local.get "
                          "2 local.get 2 local.get 2 "
                          "local.get 2 local.get 3 local.get 3 local.get 3 local.get 3 local.get 3 local.get "
                          "3 local.get 3 local.get 3 "
                          "local.get 3 local.get 3 call $wide local.set 2";

/// A br_table of @p count labels (1'000 by default), alternating between two blocks.
[[nodiscard]] std::string wideSwitch(int count = 1'000)
{
    auto labels = std::string {};
    for (auto const label: std::views::iota(0, count))
        labels += label % 2 == 0 ? " 0" : " 1";
    return "block block local.get 0 br_table" + labels + " 0 end end";
}

/// A call of $probe itself, as its probe of 996 own parameters declares it, with 1'000 arguments: its first
/// four from its prelude's parameters, the others distinct constants, each a value of its own live up to the
/// call, as a tail-call chain's are (Hostile.tailCallChainsWithThousandArguments).
[[nodiscard]] std::string thousandArgumentCall()
{
    auto piece = std::string { "local.get 0 local.get 1 local.get 2 local.get 3" };
    for (auto const argument: std::views::iota(1, 997))
        piece += std::format(" i64.const {}", 7 * argument);
    return piece + " call $probe local.set 0";
}

/// How many shuffles shufflePiece() chains, each of a mask of its own.
constexpr auto ProbeShuffles = uint32_t { 4'096 };

/// ProbeShuffles shuffles of an accumulator and $v128, each of a mask of its own, as a module of many
/// distinct shuffles has them (#95): each a constant of its own wherever a lowering keeps its mask in a pool,
/// and one no cheaper pattern matches. With SSSE3, pshufb of each operand and por; without it, each word
/// built of two pextrw (StepRows.def's ShuffleWords), its low byte odd, so that none is whole and each takes
/// the shift besides. The low bytes of the first three words are the shuffle's index in base 16, which makes
/// the masks distinct; the other bytes a pseudo-random choice of the 32 lanes. A shuffle reads one plain unit
/// besides, as one of a chain of them does.
[[nodiscard]] std::string shufflePiece()
{
    auto piece = std::string { "local.get 2 i64x2.splat" };
    for (auto const shuffle: std::views::iota(uint32_t { 0 }, ProbeShuffles))
    {
        piece += " local.get $v128 i8x16.shuffle";
        auto state = (uint64_t { shuffle } * 0x9E37'79B9'7F4A'7C15U) | 1U;
        for (auto const word: std::views::iota(uint32_t { 0 }, uint32_t { 8 }))
        {
            state = (state * 6'364'136'223'846'793'005U) + 1'442'695'040'888'963'407U;
            auto const digit = word < 3 ? (shuffle >> (4 * word)) & 15U : static_cast<uint32_t>(state >> 60U);
            piece += std::format(" {} {}", (2 * digit) + 1, (state >> 32U) & 31U);
        }
    }
    return piece + " i64x2.extract_lane 1 local.set 2";
}

/// Every probe of the weight column, by class.
std::vector<WeightProbe> const& weightProbes()
{
    using isoline::compiler::CompileWeightClass;
    static auto const wideSwitchPiece = wideSwitch();
    // One table as wide as a power of two: its labels' temporaries are alive at once, where a run of narrow
    // tables frees each before the next, and its operand list has just outgrown a doubling.
    static auto const widestSwitchPiece = wideSwitch(16'384);
    static auto const thousandArgumentPiece = thousandArgumentCall();
    static auto const shuffles = shufflePiece();
    static auto const probes = std::vector<WeightProbe> {
        { CompileWeightClass::Plain,
          "arithmetic",
          "local.get 0 local.get 1 i32.add local.get 1 i32.mul local.set 0",
          20'000 },
        // Each copy's loads come before its store, so that no window of checks (bounds-check elimination's
        // widening) spans two copies: every copy then compiles alike, the first included.
        { CompileWeightClass::MemoryAccess,
          "loads and stores",
          "local.get 2 local.get 0 i64.load32_u i64.add local.set 2 local.get 0 local.get 0 i32.load "
          "offset=4 "
          "i32.store offset=8",
          20'000 },
        { CompileWeightClass::MemoryAccess,
          "chained loads",
          "local.get 0 i32.load offset=4 i32.load offset=4 i32.load offset=4 i32.load offset=4 i32.load "
          "offset=4 "
          "i32.load offset=4 i32.load offset=4 i32.load offset=4 i32.load offset=4 i32.load offset=4 "
          "i32.load offset=4 i32.load offset=4 i32.load offset=4 i32.load offset=4 i32.load offset=4 "
          "i32.load offset=4 local.set 0",
          2'000 },
        { CompileWeightClass::MemoryAccess,
          "loads and stores of a 64-bit memory",
          "local.get 2 local.get 2 i64.load $wide offset=8 i64.store $wide offset=16",
          20'000 },
        { CompileWeightClass::MemoryAccess,
          "loads and stores of another memory",
          "local.get 0 local.get 0 i32.load $other offset=4 i32.store $other offset=8",
          20'000 },
        { CompileWeightClass::FloatOperation,
          "unsigned conversions to floats",
          "local.get 3 local.get 0 f64.convert_i32_u f64.add local.get 2 f64.convert_i64_u f64.add local.get "
          "2 "
          "f32.convert_i64_u f64.promote_f32 f64.add local.set 3",
          10'000 },
        { CompileWeightClass::FloatOperation,
          "float minima, maxima and signs",
          "local.get 3 local.get 3 f64.min local.get 3 f64.max f64.abs f64.neg local.get 3 f64.copysign "
          "local.set "
          "3",
          10'000 },
        { CompileWeightClass::BitCount,
          "bit counts without POPCNT, LZCNT and BMI1",
          "local.get 0 i32.popcnt local.get 0 i32.clz i32.add local.get 2 i64.ctz i32.wrap_i64 i32.add "
          "local.set "
          "0",
          10'000 },
        // Garbage collection (P20b Task 26): each piece stores what it makes or reads, so that the passes
        // keep every copy.
        { CompileWeightClass::GcAllocation,
          "struct.new",
          "local.get 0 local.get 2 struct.new $pair global.set $object",
          5'000 },
        { CompileWeightClass::GcAllocation,
          "array.new and array.new_default",
          "local.get 0 local.get 1 array.new $words global.set $array local.get 1 array.new_default $words "
          "global.set $array",
          5'000 },
        { CompileWeightClass::GcAllocation,
          "array.new_fixed",
          "local.get 0 local.get 1 local.get 0 local.get 1 array.new_fixed $words 4 global.set $array",
          5'000 },
        { CompileWeightClass::GcAccess,
          "struct.get and struct.set",
          "global.get $object local.get 0 struct.set $pair 0 global.get $object struct.get $pair 0 local.get "
          "0 "
          "i32.add local.set 0",
          5'000 },
        { CompileWeightClass::GcAccess,
          "array.get, array.set and array.len",
          "global.get $array local.get 1 local.get 0 array.set $words global.get $array local.get 0 "
          "array.get "
          "$words global.get $array array.len i32.add local.get 0 i32.add local.set 0",
          5'000 },
        { CompileWeightClass::GcCast,
          "ref.test and ref.cast",
          "global.get $any ref.test (ref $pair) local.get 0 i32.add local.set 0 global.get $any ref.cast "
          "(ref null $pair) global.set $object",
          5'000 },
        { CompileWeightClass::GcCast,
          "br_on_cast and br_on_cast_fail",
          "block (result (ref null $pair)) global.get $any br_on_cast 0 anyref (ref null $pair) drop "
          "global.get $object end global.set $object block (result anyref) global.get $any br_on_cast_fail 0 "
          "anyref (ref $pair) global.set $object global.get $any end global.set $any",
          5'000 },
        { CompileWeightClass::Plain,
          "branches",
          "block local.get 0 br_if 0 local.get 1 local.set 0 end",
          20'000 },
        // Wide arithmetic: each instruction two results, its carry chain or its product in fixed registers.
        { CompileWeightClass::Plain,
          "wide arithmetic",
          "local.get 2 local.get 2 local.get 2 local.get 2 i64.add128 i64.mul_wide_u local.get 2 local.get 2 "
          "i64.sub128 i64.mul_wide_s i64.xor local.set 2",
          20'000 },
        // Wide arithmetic of constants: each instruction folds, its high half a constant listed after it
        // (ConstantFolding's split), which an add and an xor of a parameter read, so that it survives.
        { CompileWeightClass::Plain,
          "wide arithmetic of constants",
          "i64.const -1 i64.const 0 i64.const 1 i64.const 0 i64.add128 local.get 2 i64.add i64.const -1 "
          "i64.const 3 i64.mul_wide_u local.get 2 i64.xor i64.add i64.add i64.add local.set 2",
          20'000 },
        { CompileWeightClass::Plain,
          "ifs",
          "local.get 0 if local.get 1 local.set 0 else local.get 0 local.set 1 end",
          20'000 },
        { CompileWeightClass::CheckedArithmetic,
          "trapping conversions and divisions",
          "local.get 0 local.get 3 i32.trunc_f64_s i32.add local.get 2 i64.const 3 i64.div_s i32.wrap_i64 "
          "i32.add local.set 0",
          5'000 },
        { CompileWeightClass::CheckedArithmetic,
          "remainders and saturating conversions",
          "local.get 0 local.get 1 i32.rem_u local.get 3 i64.trunc_sat_f64_u i32.wrap_i64 i32.add local.set "
          "0",
          5'000 },
        { CompileWeightClass::CheckedArithmetic,
          "signed remainders and unsigned divisions",
          "local.get 0 local.get 1 i32.rem_s local.get 2 i64.const 7 i64.div_u i32.wrap_i64 i32.add "
          "local.set 0",
          5'000 },
        { CompileWeightClass::CheckedArithmetic,
          "unsigned divisions by constants",
          "local.get 0 i32.const 7 i32.div_u local.get 1 i32.const 10 i32.rem_u i32.add local.set 0",
          5'000 },
        { CompileWeightClass::Plain,
          "selects",
          "local.get 0 local.get 1 local.get 0 select local.set 0",
          20'000 },
        { CompileWeightClass::Plain,
          "globals",
          "global.get $global i32.const 1 i32.add global.set $global",
          20'000 },
        { CompileWeightClass::SwitchLabel, "br_tables of 1'000 labels", wideSwitchPiece, 100 },
        { CompileWeightClass::SwitchLabel, "one br_table of 16'384 labels", widestSwitchPiece, 1 },
        { CompileWeightClass::Local, "49'000 unused i64 locals", "", 0, 49'000 },
        // A thousand parameters, the most a type has (P5b Task 8's tail-call chains), alone and around a
        // call.
        { CompileWeightClass::Parameter, "1'000 parameters", "", 0, 0, ProbeReach::Blocks, 996 },
        { CompileWeightClass::Parameter,
          "1'000 parameters around a call",
          "call $nothing",
          1,
          0,
          ProbeReach::Selections,
          996 },
        // A thousand arguments, the most a type has, to a call: each argument a value of its own.
        { CompileWeightClass::CallArgument,
          "calls of 1'000 arguments",
          thousandArgumentPiece,
          20,
          0,
          ProbeReach::Selections,
          996 },
        { CompileWeightClass::Plain, "empty loops", "loop end", 20'000, 0, ProbeReach::Blocks },
        { CompileWeightClass::Plain,
          "countdown loops",
          "loop local.get 0 i32.const 1 i32.sub local.tee 0 br_if 0 end",
          10'000 },
        { CompileWeightClass::StubCall, "data.drops", "data.drop $data", 20'000 },
        { CompileWeightClass::StubCall,
          "memory.fill",
          "local.get 0 local.get 1 local.get 0 memory.fill",
          10'000 },
        { CompileWeightClass::StubCall,
          "memory.copy",
          "local.get 0 local.get 1 local.get 0 memory.copy",
          10'000 },
        { CompileWeightClass::StubCall,
          "memory.fill and memory.copy of constants",
          "i32.const 0 i32.const 255 i32.const 64 memory.fill i32.const 64 i32.const 0 i32.const 64 "
          "memory.copy",
          5'000 },
        { CompileWeightClass::StubCall,
          "memory.init",
          "local.get 0 local.get 1 local.get 0 memory.init $data",
          10'000 },
        { CompileWeightClass::StubCall, "memory.grow", "local.get 0 memory.grow local.set 0", 10'000 },
        { CompileWeightClass::StubCall,
          "table.grow",
          "ref.null func local.get 0 table.grow $table local.set 0",
          10'000 },
        { CompileWeightClass::StubCall,
          "table.get of an import",
          "local.get 0 table.get $imported drop",
          10'000 },
        { CompileWeightClass::StubCall, "table.set", "local.get 0 ref.null func table.set $table", 10'000 },
        { CompileWeightClass::StubCall,
          "table.fill",
          "local.get 0 ref.null func local.get 1 table.fill $table",
          10'000 },
        { CompileWeightClass::StubCall,
          "table.copy",
          "local.get 0 local.get 1 local.get 0 table.copy $table $table",
          10'000 },
        { CompileWeightClass::StubCall,
          "table.init",
          "local.get 0 local.get 1 local.get 0 table.init $table $element",
          10'000 },
        { CompileWeightClass::StubCall, "elem.drops", "elem.drop $element", 20'000 },
        { CompileWeightClass::Plain, "memory.size", "local.get 0 memory.size i32.add local.set 0", 10'000 },
        { CompileWeightClass::Plain,
          "table.size",
          "local.get 0 table.size $table i32.add local.set 0",
          10'000 },
        { CompileWeightClass::Plain,
          "ref.func",
          "local.get 0 ref.func $callee ref.is_null i32.add local.set 0",
          10'000 },
        { CompileWeightClass::FloatRounding,
          "f64.floor without SSE4.1",
          "local.get 3 f64.floor local.set 3",
          20'000 },
        { CompileWeightClass::FloatRounding,
          "f64 roundings without SSE4.1",
          "local.get 3 f64.ceil f64.trunc f64.nearest local.set 3",
          10'000 },
        { CompileWeightClass::FloatRounding,
          "f32 roundings without SSE4.1",
          "local.get 5 f32.floor f32.ceil f32.trunc f32.nearest local.set 5",
          10'000 },
        { CompileWeightClass::FloatOperation,
          "float arithmetic",
          "local.get 3 local.get 3 f64.add local.get 3 f64.mul local.get 3 f64.div local.get 3 f64.sub "
          "f64.sqrt "
          "local.set 3",
          10'000 },
        { CompileWeightClass::FloatOperation,
          "f32 minima, maxima and signs",
          "local.get 5 local.get 5 f32.min local.get 5 f32.max f32.abs f32.neg local.get 5 f32.copysign "
          "local.set 5",
          10'000 },
        { CompileWeightClass::FloatOperation,
          "f32 arithmetic and conversions",
          "local.get 5 local.get 5 f32.add local.get 5 f32.mul local.get 5 f32.div local.get 5 f32.sub "
          "f32.sqrt "
          "f64.promote_f32 f32.demote_f64 local.set 5",
          10'000 },
        { CompileWeightClass::Call,
          "calls of two arguments",
          "local.get 0 local.get 1 call $callee local.set 0",
          10'000 },
        { CompileWeightClass::Call, "calls of twenty arguments", WideCall, 5'000 },
        { CompileWeightClass::Call, "calls of no argument", "call $nothing", 20'000 },
        { CompileWeightClass::CallIndirect,
          "call_indirects of two arguments",
          "local.get 0 local.get 1 i32.const 0 call_indirect (type $two) local.set 0",
          10'000 },
        { CompileWeightClass::CallIndirect,
          "call_indirects of no argument",
          "i32.const 0 call_indirect (type $none)",
          10'000 },
        { CompileWeightClass::CallIndirect,
          "call_refs of two arguments",
          "local.get 0 local.get 1 ref.func $callee call_ref $two local.set 0",
          10'000 },
        // Tail calls (P5b Task 8), each in an if of its own, so that the copies after it are reached: they
        // reserve as their calls do.
        { CompileWeightClass::Call,
          "return_calls of two arguments",
          "local.get 0 if local.get 0 local.get 1 return_call $callee end",
          10'000 },
        { CompileWeightClass::CallIndirect,
          "return_call_indirects of two arguments",
          "local.get 0 if local.get 0 local.get 1 i32.const 0 return_call_indirect (type $two) end",
          10'000 },
        { CompileWeightClass::CallIndirect,
          "return_call_refs of two arguments",
          "local.get 0 if local.get 0 local.get 1 ref.func $callee return_call_ref $two end",
          10'000 },
        { CompileWeightClass::ReferenceCheck,
          "br_on_null and ref.as_non_null",
          "block global.get $reference br_on_null 0 drop end global.get $reference ref.as_non_null drop",
          20'000 },
        { CompileWeightClass::VectorShuffle, "4'096 distinct i8x16.shuffles of two operands", shuffles, 1 },
    };
    return probes;
}

/// A row of StepRows.def that was a lowering sequence until it became steps (#536), and the weight probe that
/// measures it: a selection's code grows past its opcode's look as the sequence's did.
struct StepRowProbe
{
    isoline::compiler::x86_64::StepRowId row; ///< The row.
    std::string_view probe;                   ///< The name of the probe whose piece lowers to it.
};

/// The step rows of the sequences that became steps, each with its sequence's probe; a probe's piece reaches
/// the width it computes (all of them at least one).
constexpr auto StepRowProbes = std::to_array<StepRowProbe>({
    { isoline::compiler::x86_64::StepRowId::PopcntBaseline32, "bit counts without POPCNT, LZCNT and BMI1" },
    { isoline::compiler::x86_64::StepRowId::ClzBaseline32, "bit counts without POPCNT, LZCNT and BMI1" },
    { isoline::compiler::x86_64::StepRowId::CtzBaseline64, "bit counts without POPCNT, LZCNT and BMI1" },
    { isoline::compiler::x86_64::StepRowId::DivSigned64, "trapping conversions and divisions" },
    { isoline::compiler::x86_64::StepRowId::RemSigned32, "signed remainders and unsigned divisions" },
    { isoline::compiler::x86_64::StepRowId::DivUnsigned64, "signed remainders and unsigned divisions" },
    { isoline::compiler::x86_64::StepRowId::RemUnsigned32, "remainders and saturating conversions" },
    { isoline::compiler::x86_64::StepRowId::DivUnsignedConst, "unsigned divisions by constants" },
    { isoline::compiler::x86_64::StepRowId::RemUnsignedConst, "unsigned divisions by constants" },
    { isoline::compiler::x86_64::StepRowId::FloatMinMax64, "float minima, maxima and signs" },
    { isoline::compiler::x86_64::StepRowId::FloatAbs64, "float minima, maxima and signs" },
    { isoline::compiler::x86_64::StepRowId::FloatNeg64, "float minima, maxima and signs" },
    { isoline::compiler::x86_64::StepRowId::FloatCopysign64, "float minima, maxima and signs" },
    { isoline::compiler::x86_64::StepRowId::CanonicalizeNan, "float minima, maxima and signs" },
    { isoline::compiler::x86_64::StepRowId::ConvertU32, "unsigned conversions to floats" },
    { isoline::compiler::x86_64::StepRowId::ConvertU64To32, "unsigned conversions to floats" },
    { isoline::compiler::x86_64::StepRowId::ConvertU64To64, "unsigned conversions to floats" },
    { isoline::compiler::x86_64::StepRowId::TruncI32F64S, "trapping conversions and divisions" },
    { isoline::compiler::x86_64::StepRowId::TruncSatI64F64U, "remainders and saturating conversions" },
});

/// The module of @p probe.
[[nodiscard]] std::shared_ptr<ValidatedModule const> moduleOf(WeightProbe const& probe)
{
    auto wat = std::string { ProbeModuleBefore };
    if (probe.parameters != 0)
    {
        wat += " (param";
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, probe.parameters))
            wat += " i64";
        wat += ')';
    }
    wat += ProbeLocals;
    if (probe.locals != 0)
    {
        wat += " (local";
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, probe.locals))
            wat += " i64";
        wat += ")";
    }
    if (probe.piece.contains("$v128"))
        wat += " (local $v128 v128)";
    // A piece of the f32 local has it start as the f64 parameter, not as the constant 0 it would fold to
    // nothing; the others leave it constant, so that it is not one more value live across all their blocks.
    if (probe.piece.contains("local.get 5"))
        wat += " local.get 3 f32.demote_f64 local.set $f32";
    // A piece of $v128 declares it, and has it start as the f64 parameter for the same reason.
    if (probe.piece.contains("$v128"))
        wat += " local.get 3 f64x2.splat local.set $v128";
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, probe.repetitions))
        wat.append(" ").append(probe.piece);
    wat += ProbeModuleAfter;
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    INFO(probe.name << ": " << (bytes ? std::string {} : isoline::text::specMessage(bytes.error()))
                    << " at line " << (bytes ? 0 : bytes.error().position.line) << ", column "
                    << (bytes ? 0 : bytes.error().position.column));
    REQUIRE(bytes.has_value());
    // Every proposal runnable: the compiler runs garbage collection's (P20b), which UnrunnableProposals still
    // names for the fast interpreter.
    auto module = ValidatedModule::load(*bytes,
                                        isoline::FeatureSet::all(),
                                        isoline::binary::DecodeLimits {},
                                        isoline::validate::BodyOrder::InSectionOrder,
                                        isoline::FeatureSet::none());
    INFO((module ? std::string {}
                 : std::visit([](auto const& error) { return specMessage(error); }, module.error())));
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// How many units of @p weightClass @p function, a function of @p module, has.
[[nodiscard]] uint64_t unitsOf(isoline::binary::Module const& module,
                               isoline::binary::Function const& function,
                               isoline::compiler::CompileWeightClass weightClass)
{
    using isoline::compiler::CompileWeightClass;
    if (weightClass == CompileWeightClass::Parameter)
        return module.funcType(function.typeIndex).params.size();
    if (weightClass == CompileWeightClass::CallArgument)
        return isoline::compiler::callArgumentsOf(
            isoline::compiler::translation::ModuleIndex { module, *std::pmr::new_delete_resource() },
            function);
    if (weightClass == CompileWeightClass::SwitchLabel)
        return function.brTableLabels.size();
    if (weightClass == CompileWeightClass::Local)
        return function.localCount;
    return static_cast<uint64_t>(std::ranges::count_if(function.body, [&](auto const& instruction) {
        return isoline::compiler::classOf(instruction.opcode) == weightClass;
    }));
}

/// Per selection row, how often @p copies copies of @p probe's piece select it, compiled as the weight probe
/// is (this host's ABI, no CPU feature past the baseline) in Production and in Deterministic mode, summed.
[[nodiscard]] std::array<uint64_t, isoline::compiler::x86_64::SelectionRowCount> selectionHitsOf(
    WeightProbe const& probe, std::size_t copies)
{
    using isoline::compiler::x86_64::SelectionTable;
    auto copied = probe;
    copied.repetitions = copies;
    auto const module = moduleOf(copied);
    auto hits = std::array<uint64_t, isoline::compiler::x86_64::SelectionRowCount> {};
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        auto const config = hostileConfig(mode, {});
        auto const target = isoline::compiler::x86_64::testing::TableTarget::create(
            config.target, std::vector(SelectionTable.begin(), SelectionTable.end()));
        REQUIRE(target.has_value());
        auto arena = MeasuringArena { LargeBudget };
        auto const compiled =
            Compiler { config, **target, arena, CompileCancellation {} }.compile(*module, {});
        REQUIRE(compiled.has_value());
        for (auto const& selection: SelectionTable)
            hits[static_cast<std::size_t>(selection.row)] += (*target)->statistics().hitsOf(selection.row);
    }
    return hits;
}

/// The copies selectionHitsOf() compiles of a probe's piece to see each one compiled: from the second on,
/// every copy adds the same selections, so that one the passes removed shows as a copy that adds fewer; the
/// first (from none) adds at least as much, and may add more: the work a function does once for all its
/// copies (its memory context loaded, a bounds check a later access shares). That the passes thin out no
/// copy in part, as they would a piece whose written local nothing reads, is
/// everyWeightProbeReadsWhatItWrites'.
constexpr auto ProbeCopies = std::to_array<std::size_t>({ 0, 1, 2, 3 });

/// The words of @p piece, a weight probe's text, in order.
[[nodiscard]] std::vector<std::string_view> wordsOf(std::string_view piece)
{
    auto words = std::vector<std::string_view> {};
    for (auto const word: std::views::split(piece, ' '))
        if (!word.empty())
            words.emplace_back(word.begin(), word.end());
    return words;
}

} // namespace

TEST_CASE("Hostile.everyWeightProbeReachesItsSequences")
{
    // The probe a step row that was a lowering sequence names (StepRowProbes) selects it, once per copy of
    // its piece: a second and a third copy each add the sequence's selections, as many as the second did, in
    // Production or in Deterministic mode (where CanonicalizeNan is). A probe that lowered otherwise, on a
    // CPU feature or a pattern of its own, would measure some other code; one whose copies the passes remove
    // (a result nothing reads) would measure one copy's code against all copies' units.
    using isoline::compiler::x86_64::EmitterKind;
    using isoline::compiler::x86_64::SelectionTable;
    auto const checkReaches = [](std::string_view probeName, EmitterKind kind, uint16_t parameter) {
        INFO(probeName);
        auto const probe = std::ranges::find(weightProbes(), probeName, &WeightProbe::name);
        REQUIRE(probe != weightProbes().end());
        auto sequenceHits = std::array<uint64_t, ProbeCopies.size()> {};
        for (auto const [index, copies]: core::views::enumerate(ProbeCopies))
        {
            auto const hits = selectionHitsOf(*probe, copies);
            for (auto const& selection: SelectionTable)
                if (selection.emitter.kind == kind && selection.emitter.parameter == parameter)
                    sequenceHits[index] += hits[static_cast<std::size_t>(selection.row)];
        }
        auto const perCopy = sequenceHits[2] - sequenceHits[1];
        CHECK(perCopy > 0);
        CHECK(sequenceHits[1] - sequenceHits[0] >= perCopy);
        for (auto const copy: std::views::iota(std::size_t { 3 }, ProbeCopies.size()))
            CHECK(sequenceHits[copy] - sequenceHits[copy - 1] == perCopy);
    };
    for (auto const& row: StepRowProbes)
    {
        INFO(isoline::compiler::x86_64::StepRowTable[std::to_underlying(row.row)].name);
        checkReaches(row.probe, EmitterKind::Steps, std::to_underlying(row.row));
    }
}

TEST_CASE("Hostile.everyWeightProbeCompilesEveryCopy")
{
    // A weight probe measures its allocation against all its copies' units, so every copy must reach the
    // selector: per selection row, each copy of a probe's piece from the second on adds exactly the
    // selections the second did, and those are some (but for a piece of blocks alone); the first adds no
    // fewer. A piece whose result nothing reads, the passes remove from all copies but the last, and one
    // computed from constants they fold: its copies then add nothing.
    for (auto const& probe: weightProbes())
    {
        if (probe.repetitions == 0)
            continue;
        INFO(probe.name);
        auto hits = std::vector<std::array<uint64_t, isoline::compiler::x86_64::SelectionRowCount>> {};
        for (auto const copies: ProbeCopies)
            hits.push_back(selectionHitsOf(probe, copies));
        auto added = uint64_t { 0 };
        for (auto const& selection: isoline::compiler::x86_64::SelectionTable)
        {
            auto const row = static_cast<std::size_t>(selection.row);
            INFO(selection.name);
            auto const perCopy = hits[2][row] - hits[1][row];
            CHECK(hits[1][row] - hits[0][row] >= perCopy);
            for (auto const copy: std::views::iota(std::size_t { 3 }, ProbeCopies.size()))
                CHECK(hits[copy][row] - hits[copy - 1][row] == perCopy);
            added += perCopy;
        }
        if (probe.reach == ProbeReach::Selections)
            CHECK(added > 0);
    }
}

TEST_CASE("Hostile.everyWeightProbeReadsWhatItWrites")
{
    // A local a piece writes, the piece itself reads, before (so that the copy before it feeds it) or after
    // the write. Otherwise the next copy overwrites the value unread, and the passes remove what computed it
    // from every copy but the last, which then measures part of a copy's code against all copies' units: the
    // selection counts cannot tell that from work a function shares between copies.
    for (auto const& probe: weightProbes())
    {
        INFO(probe.name);
        auto const words = wordsOf(probe.piece);
        auto const localAfter = [&](std::size_t position) {
            return position + 1 < words.size() ? words[position + 1] : std::string_view {};
        };
        for (auto const position: std::views::iota(std::size_t { 0 }, words.size()))
        {
            if (words[position] != "local.set" && words[position] != "local.tee")
                continue;
            auto const local = localAfter(position);
            auto const isRead =
                std::ranges::any_of(std::views::iota(std::size_t { 0 }, words.size()), [&](std::size_t at) {
                    return words[at] == "local.get" && localAfter(at) == local;
                });
            INFO("local " << local);
            CHECK(isRead);
        }
    }
}

TEST_CASE("Hostile.everyLoweringSequenceHasAWeightProbe")
{
    // A lowering sequence nothing measures would reserve as its opcodes' class, Plain by default, whatever it
    // costs: each step row that was one names a probe of the weight column (StepRowProbes), and the probe is
    // there.
    auto probes = std::vector<std::string_view> {};
    for (auto const& row: StepRowProbes)
        probes.push_back(row.probe);
    for (auto const name: probes)
    {
        INFO(name);
        CHECK(std::ranges::any_of(weightProbes(),
                                  [&](WeightProbe const& probe) { return probe.name == name; }));
    }
}

namespace
{

/// How many operations a vector weight probe chains (vectorPieceOf()).
constexpr auto VectorProbeOperations = uint32_t { 1'024 };

/// The lanes of @p info's lane immediate: 128 bits over the width its name gives (`i16x8.…` 8,
/// `v128.load32_lane` 4).
[[nodiscard]] uint32_t lanesOf(isoline::binary::OpcodeInfo const& info)
{
    auto const text = info.text;
    for (auto const& [prefix, lanes]: { std::pair { std::string_view { "i8x16" }, 16U },
                                        std::pair { std::string_view { "i16x8" }, 8U },
                                        std::pair { std::string_view { "i32x4" }, 4U },
                                        std::pair { std::string_view { "f32x4" }, 4U },
                                        std::pair { std::string_view { "i64x2" }, 2U },
                                        std::pair { std::string_view { "f64x2" }, 2U },
                                        std::pair { std::string_view { "v128.load8_" }, 16U },
                                        std::pair { std::string_view { "v128.store8_" }, 16U },
                                        std::pair { std::string_view { "v128.load16_" }, 8U },
                                        std::pair { std::string_view { "v128.store16_" }, 8U },
                                        std::pair { std::string_view { "v128.load32_" }, 4U },
                                        std::pair { std::string_view { "v128.store32_" }, 4U },
                                        std::pair { std::string_view { "v128.load64_" }, 2U },
                                        std::pair { std::string_view { "v128.store64_" }, 2U } })
        if (text.starts_with(prefix))
            return lanes;
    FAIL("no lanes for " << text);
    return 0;
}

/// How a vector weight probe's operation reads its operand count: a shift's from a local, or a constant.
enum class ShiftCount : uint8_t
{
    Variable, ///< From local 0.
    Constant, ///< i32.const 3: a shift's immediate form.
};

/// One vector weight probe: VectorProbeOperations of one SIMD opcode, chained.
struct VectorProbe
{
    isoline::binary::OpcodeInfo const* info = nullptr; ///< The opcode.
    std::string name;                                  ///< The opcode's text, and how it is chained.
    std::string piece;                                 ///< The chain, one piece (repetitions 1).
};

/// The chain of VectorProbeOperations of @p info: a v128 accumulator, seeded from $v128, through each
/// operation in turn, and its lane 1 into local 2 at the end, which the function's result reads. An operation
/// takes the accumulator as its first operand, $v128 as its others; one to a scalar is followed by the splat
/// of the scalar's lanes, one from a scalar preceded by lane 0's extraction, so that each operation's operand
/// is the operation before; a lane operation names the highest lane, a memory access an offset of its own.
/// The vector shuffle has a probe of its own (shufflePiece()).
[[nodiscard]] std::optional<std::string> vectorPieceOf(isoline::binary::OpcodeInfo const& info,
                                                       ShiftCount count)
{
    using isoline::binary::ImmediateKind;
    using isoline::binary::OpcodeSignature;
    if (info.immediate == ImmediateKind::Shuffle)
        return std::nullopt;
    auto const lane = [&] {
        return std::format(" {}", lanesOf(info) - 1);
    };
    auto const chained = [&](auto const& operation) {
        auto piece = std::string { "local.get $v128" };
        for (auto const index: std::views::iota(uint32_t { 0 }, VectorProbeOperations))
            piece += operation(index);
        return piece + " i64x2.extract_lane 1 local.set 2";
    };
    auto const text = std::string { info.text };
    if (info.immediate == ImmediateKind::MemArg || info.immediate == ImmediateKind::MemArgLane)
    {
        // Each access an offset of its own, further from the one before than a widened check spans, so that
        // each keeps its own bounds check, as accesses of distinct indices do.
        auto const offset = [](uint32_t index) {
            return std::format(" offset={}",
                               (isoline::compiler::intermediate::MaximumCheckSpan + 16) * uint64_t { index });
        };
        auto const laneOf = [&] {
            return info.immediate == ImmediateKind::MemArgLane ? lane() : std::string {};
        };
        if (text.starts_with("v128.store"))
        {
            auto piece = std::string {};
            for (auto const index: std::views::iota(uint32_t { 0 }, VectorProbeOperations))
                piece += " local.get 0 local.get $v128 " + text + offset(index) + laneOf();
            return piece;
        }
        if (info.immediate == ImmediateKind::MemArgLane)
            return chained([&](uint32_t index) {
                return " local.set $v128 local.get 0 local.get $v128 " + text + offset(index) + laneOf();
            });
        return chained([&](uint32_t index) { return " local.get 0 " + text + offset(index) + " v128.xor"; });
    }
    auto const immediate = info.immediate == ImmediateKind::LaneIndex ? lane() : std::string {};
    auto const operation = " " + text + immediate;
    switch (info.signature)
    {
        case OpcodeSignature::ToV128:
            return chained([](uint32_t index) {
                return std::format(
                    " v128.const i32x4 {} {} {} {} v128.xor", index, ~index, index * 7, index + 1);
            });
        case OpcodeSignature::V128ToV128: return chained([&](uint32_t) { return std::string { operation }; });
        case OpcodeSignature::V128V128ToV128:
            return chained([&](uint32_t) { return " local.get $v128" + operation; });
        case OpcodeSignature::V128V128V128ToV128:
            return chained([&](uint32_t) { return " local.get $v128 local.get $v128" + operation; });
        case OpcodeSignature::V128ToI32: return chained([&](uint32_t) { return operation + " i32x4.splat"; });
        case OpcodeSignature::V128ToI64: return chained([&](uint32_t) { return operation + " i64x2.splat"; });
        case OpcodeSignature::V128ToF32: return chained([&](uint32_t) { return operation + " f32x4.splat"; });
        case OpcodeSignature::V128ToF64: return chained([&](uint32_t) { return operation + " f64x2.splat"; });
        case OpcodeSignature::I32ToV128:
            return chained([&](uint32_t) { return " i32x4.extract_lane 0" + operation; });
        case OpcodeSignature::I64ToV128:
            return chained([&](uint32_t) { return " i64x2.extract_lane 0" + operation; });
        case OpcodeSignature::F32ToV128:
            return chained([&](uint32_t) { return " f32x4.extract_lane 0" + operation; });
        case OpcodeSignature::F64ToV128:
            return chained([&](uint32_t) { return " f64x2.extract_lane 0" + operation; });
        case OpcodeSignature::V128I32ToV128:
            return chained([&](uint32_t) {
                return (count == ShiftCount::Constant ? " i32.const 3" : " local.get 0") + operation;
            });
        case OpcodeSignature::V128I64ToV128:
            return chained([&](uint32_t) { return " local.get 2" + operation; });
        case OpcodeSignature::V128F32ToV128:
            return chained([&](uint32_t) { return " local.get 5" + operation; });
        case OpcodeSignature::V128F64ToV128:
            return chained([&](uint32_t) { return " local.get 3" + operation; });
        default: FAIL("no vector probe for " << text); return std::nullopt;
    }
}

/// Whether @p info is a shift: its count an i32 operand, a constant one lowered to an immediate form.
[[nodiscard]] bool isShift(isoline::binary::OpcodeInfo const& info)
{
    return info.signature == isoline::binary::OpcodeSignature::V128I32ToV128
           && !info.text.contains("replace_lane");
}

/// Every vector weight probe: one per opcode of the SIMD proposals (but the shuffle's), and a shift's second,
/// of a constant count.
std::vector<VectorProbe> const& vectorProbes()
{
    static auto const probes = [] {
        auto all = std::vector<VectorProbe> {};
        for (auto const& info: isoline::binary::OpcodeTable)
        {
            if (info.proposal != isoline::Feature::Simd && info.proposal != isoline::Feature::RelaxedSimd)
                continue;
            auto counts = std::vector { ShiftCount::Variable };
            if (isShift(info))
                counts.push_back(ShiftCount::Constant);
            for (auto const count: counts)
                if (auto piece = vectorPieceOf(info, count))
                    all.push_back(
                        VectorProbe { .info = &info,
                                      .name = std::string { info.text }
                                              + (count == ShiftCount::Constant ? " (constant)" : ""),
                                      .piece = std::move(*piece) });
        }
        return all;
    }();
    return probes;
}

/// The vector probes of @p weightClass: of the opcodes classOf() puts in it.
[[nodiscard]] auto vectorProbesOf(isoline::compiler::CompileWeightClass weightClass)
{
    return vectorProbes() | std::views::filter([weightClass](VectorProbe const& probe) {
               return isoline::compiler::classOf(probe.info->opcode) == weightClass;
           });
}

/// @p probe measured as checkWeightClass() measures a weight probe, compiled for @p architecture with
/// @p features (named @p target) in both modes: its function allocates no more than its opcode's class's
/// weight there (compileWeightOf()) per unit of the opcode, the weights of its Plain units and of its units
/// that are no instruction taken off, and so no more than its reservation; and its code holds at least two
/// bytes per operation, so that none was removed before it was measured. The operations a chain needs
/// besides its own (a splat after an extraction, an extraction before a splat) are charged to the opcode,
/// not taken off at their weights: so its share rests on Plain alone, as every other class's does, and no
/// SIMD class's weight lowers another's. It prints what it measured, which docs/compiler.md's table records.
void checkVectorProbe(VectorProbe const& probe,
                      Architecture architecture,
                      isoline::compiler::machine::CpuFeatures features,
                      std::string_view target)
{
    auto const weightClass = isoline::compiler::classOf(probe.info->opcode);
    auto const module = moduleOf(WeightProbe {
        .weightClass = weightClass, .name = probe.name, .piece = probe.piece, .repetitions = 1 });
    auto const& function = module->module().code.front();
    auto const units = static_cast<uint64_t>(
        std::ranges::count(function.body, probe.info->opcode, &isoline::binary::Instruction::opcode));
    REQUIRE(units >= VectorProbeOperations);
    auto const bytesPerUnit = isoline::compiler::compileWeightOf(weightClass, architecture, features);
    auto const reservation =
        isoline::compiler::compileReservationOf(module->module(), function, architecture, features);
    auto charged = uint64_t { 0 };
    for (auto const& instruction: function.body)
        if (auto const unitClass = isoline::compiler::classOf(instruction.opcode);
            unitClass != isoline::compiler::CompileWeightClass::Plain
            || instruction.opcode == probe.info->opcode)
            charged += isoline::compiler::compileWeightOf(unitClass, architecture, features);
    auto const others =
        reservation - isoline::compiler::CompileFunctionOverheadBytes[static_cast<std::size_t>(architecture)]
        - charged;
    auto perUnit = uint64_t { 0 };
    auto allocated = uint64_t { 0 };
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        auto arena = MeasuringArena { LargeBudget };
        auto const compiled = compileOn(
            *module, uncapped(hostileConfigFor(architecture, mode, features)), arena, CompileCancellation {});
        INFO(target << ' ' << probe.name << ": "
                    << (compiled ? std::string { "compiled" }
                                 : isoline::compiler::describe(compiled.error())));
        REQUIRE(compiled.has_value());
        CHECK(compiled->code.size() >= 2 * units);
        REQUIRE(arena.windows().size() == 4);
        auto const& window = arena.windows().front();
        allocated = std::max(allocated, window.peak - window.baseline);
        perUnit = std::max(perUnit, (allocated > others ? allocated - others : 0) / units);
    }
    std::println("vector weight {} {} [{}]: {} units, {} allocated, {} per unit (weight {})",
                 target,
                 probe.name,
                 isoline::compiler::CompileWeights[static_cast<std::size_t>(weightClass)].name,
                 units,
                 allocated,
                 perUnit,
                 bytesPerUnit);
    INFO(target << ' ' << probe.name);
    CHECK(perUnit <= bytesPerUnit);
    CHECK(allocated <= reservation);
}

} // namespace

namespace
{
/// One weight probe's measurement (checkWeightClass()): @p probe compiled for @p architecture in @p mode with
/// @p features under @p abi (the host's when none) allocates within its class's weight per unit of the class.
void checkWeightProbe(WeightProbe const& probe,
                      Architecture architecture,
                      ExecutionMode mode,
                      isoline::compiler::machine::CpuFeatures features,
                      std::optional<OperatingSystemAbi> abi = {})
{
    auto const column = static_cast<std::size_t>(architecture);
    auto const module = moduleOf(probe);
    auto const& function = module->module().code.front();
    auto arena = MeasuringArena { LargeBudget };
    auto const compiled = compileOn(*module,
                                    uncapped(hostileConfigFor(architecture, mode, features, abi)),
                                    arena,
                                    CompileCancellation {});
    INFO(probe.name << (mode == ExecutionMode::Production ? " (Production)" : " (Deterministic)") << ": "
                    << (compiled ? std::string { "compiled" }
                                 : isoline::compiler::describe(compiled.error())));
    REQUIRE(compiled.has_value());
    REQUIRE(arena.windows().size() == 4);
    auto const& window = arena.windows().front();
    auto const allocated = window.peak - window.baseline;
    auto const units = unitsOf(module->module(), function, probe.weightClass);
    REQUIRE(units > 0);
    auto const& weight = isoline::compiler::CompileWeights[static_cast<std::size_t>(probe.weightClass)];
    auto const bytesPerUnit = isoline::compiler::compileWeightOf(probe.weightClass, architecture, features);
    // The class's share: the allocation less the weights of the function's other units.
    auto const reservation =
        isoline::compiler::compileReservationOf(module->module(), function, architecture, features);
    auto const others =
        reservation - isoline::compiler::CompileFunctionOverheadBytes[column] - (units * bytesPerUnit);
    auto const perUnit = (allocated > others ? allocated - others : 0) / units;
    std::println("{} weight probe {} ({}): {} units of {}, {} bytes allocated, {} per unit (weight {})",
                 isoline::compiler::CompileArchitectureNames[column],
                 probe.name,
                 mode == ExecutionMode::Production ? "Production" : "Deterministic",
                 units,
                 weight.name,
                 allocated,
                 perUnit,
                 bytesPerUnit);
    CHECK(perUnit <= bytesPerUnit);
    CHECK(allocated <= reservation);
}

/// The weight column (CompileWeights), measured for @p weightClass: each of its probes' functions
/// allocates, from its reservation on and its code included, no more than the class's weight per unit of
/// the class, the whole allocation counted against those units alone; and so within its reservation. It
/// prints what it measured, which docs/compiler.md's table records; a weight is the most of its class's
/// probes with half again of headroom. Both modes: Deterministic adds a countdown to every poll. Measured
/// for @p architecture's column, compiled for it with @p features on every host: the column's own weight
/// without any, a row of CompileWeightsWithFeature's with its features (compileWeightOf()). A class of SIMD
/// opcodes is measured on each opcode's vector probe besides (checkVectorProbe()), Plain's and MemoryAccess's
/// on those of the opcodes they hold.
void checkWeightClass(isoline::compiler::CompileWeightClass weightClass,
                      Architecture architecture,
                      isoline::compiler::machine::CpuFeatures features,
                      std::string_view target)
{
    REQUIRE((std::ranges::any_of(weightProbes(),
                                 [&](WeightProbe const& probe) { return probe.weightClass == weightClass; })
             || !std::ranges::empty(vectorProbesOf(weightClass))));
    for (auto const& probe: vectorProbesOf(weightClass))
        checkVectorProbe(probe, architecture, features, target);
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        for (auto const& probe: weightProbes() | std::views::filter([&](WeightProbe const& candidate) {
                                    return candidate.weightClass == weightClass;
                                }))
            checkWeightProbe(probe, architecture, mode, features);
}

/// The case of the weight class at @p Index of CompileWeights, for @p Target's column.
template <Architecture Target, std::size_t Index>
void weightClassCase()
{
    checkWeightClass(isoline::compiler::CompileWeights[Index].weightClass,
                     Target,
                     {},
                     isoline::compiler::CompileArchitectureNames[static_cast<std::size_t>(Target)]);
}

/// The case name of weight class @p row for @p architecture: Hostile.eachWeightClassStaysWithinItsWeight.<its
/// name> for x86-64's column, Arm64Hostile.… for arm64's, spaces as underscores (tests/CMakeLists.txt
/// registers each as its own ctest entry, so that they run side by side).
[[nodiscard]] std::string weightClassCaseName(isoline::compiler::CompileWeightRow const& row,
                                              Architecture architecture)
{
    auto name = std::string { architecture == Architecture::Arm64 ? "Arm64Hostile" : "Hostile" }
                + ".eachWeightClassStaysWithinItsWeight." + std::string { row.name };
    std::ranges::replace(name, ' ', '_');
    return name;
}

/// Registers one [.hostile] case per row of CompileWeights for @p Target's column, in its order; noexcept as
/// TEST_CASE's own registration is: a failure at static initialization ends the binary.
template <Architecture Target, std::size_t... Index>
bool registerWeightClassCases(std::index_sequence<Index...> /*rows*/) noexcept
{
    static auto const names =
        std::array { weightClassCaseName(isoline::compiler::CompileWeights[Index], Target)... };
    (Catch::AutoReg { Catch::makeTestInvoker(&weightClassCase<Target, Index>),
                      CATCH_INTERNAL_LINEINFO,
                      Catch::StringRef {},
                      Catch::NameAndTags { names[Index], "[.hostile]" } },
     ...);
    return true;
}

// One case per column and weight class, each its own ctest entry: together they took longer than one
// entry's limit under a sanitizer on a busy host. arm64's column is measured as x86-64's is: its own
// selection, register allocation, branch layout and encoding allocate what they allocate (docs/compiler.md,
// "How the weights were measured").
[[maybe_unused]] auto const weightClassCasesRegistered =
    registerWeightClassCases<P5Architecture>(
        std::make_index_sequence<isoline::compiler::CompileWeights.size()> {})
    && registerWeightClassCases<Architecture::Arm64>(
        std::make_index_sequence<isoline::compiler::CompileWeights.size()> {});
} // namespace

TEST_CASE("Hostile.runtimeStubCallsStayWithinTheirWeightUnderWindowsAbi", "[.hostile]")
{
    // A stub call costs the most under Windows' x64 ABI, whose weight a host of another ABI would not measure
    // (the class's own case compiles for the host's): memory.init, whose share table.copy and table.init
    // equal (the class's largest, docs/compiler.md), and table.set, the next, compiled for Windows on every
    // host. A Windows host's own case measures every piece.
    constexpr auto Heaviest =
        std::array { std::string_view { "memory.init" }, std::string_view { "table.set" } };
    auto measured = std::size_t { 0 };
    for (auto const& probe: weightProbes())
        if (probe.weightClass == isoline::compiler::CompileWeightClass::StubCall
            && std::ranges::contains(Heaviest, std::string_view { probe.name }))
        {
            checkWeightProbe(
                probe, P5Architecture, ExecutionMode::Production, {}, OperatingSystemAbi::Windows);
            ++measured;
        }
    CHECK(measured == Heaviest.size());
}

TEST_CASE("Hostile.eachFeatureWeightStaysWithinItsWeight", "[.hostile]")
{
    // A row of CompileWeightsWithFeature is measured as its column's weight is, its class's probes compiled
    // for its architecture with its features: within the row's weight per unit, and so within the reservation
    // a target with the features makes.
    for (auto const& row: isoline::compiler::CompileWeightsWithFeature)
    {
        INFO(row.measuredBy);
        checkWeightClass(row.weightClass, row.architecture, row.features, row.featuresName);
    }
}

namespace
{
/// Hostile.everyVectorOpcodeStaysWithinItsWeight at x86-64's SIMD tier @p Index (SimdTierTable): every vector
/// probe compiled with the tier's features stays within its class's weight there (checkVectorProbe()), the
/// least of its column's and the rows of CompileWeightsWithFeature the tier has. The baseline (SSE2) and
/// arm64 are each class's column, measured by Hostile.eachWeightClassStaysWithinItsWeight; the tiers above
/// check that a tier with more features costs no more than the weight its rows give it.
template <std::size_t Index>
void vectorTierCase()
{
    auto const& tier = isoline::compiler::x86_64::SimdTierTable[Index];
    for (auto const& probe: vectorProbes())
        checkVectorProbe(probe, Architecture::X64, tier.features, tier.name);
}

/// The case name of SIMD tier @p tier: Hostile.everyVectorOpcodeStaysWithinItsWeight.<its name>, spaces as
/// underscores (tests/CMakeLists.txt registers each as its own ctest entry).
[[nodiscard]] std::string vectorTierCaseName(isoline::compiler::x86_64::SimdTierRow const& tier)
{
    auto name = "Hostile.everyVectorOpcodeStaysWithinItsWeight." + std::string { tier.name };
    std::ranges::replace(name, ' ', '_');
    return name;
}

/// Registers one [.hostile] case per SIMD tier above the baseline, in SimdTierTable's order; noexcept as
/// TEST_CASE's own registration is.
template <std::size_t... Index>
bool registerVectorTierCases(std::index_sequence<Index...> /*tiers*/) noexcept
{
    static auto const names =
        std::array { vectorTierCaseName(isoline::compiler::x86_64::SimdTierTable[Index + 1])... };
    (Catch::AutoReg { Catch::makeTestInvoker(&vectorTierCase<Index + 1>),
                      CATCH_INTERNAL_LINEINFO,
                      Catch::StringRef {},
                      Catch::NameAndTags { names[Index], "[.hostile]" } },
     ...);
    return true;
}

[[maybe_unused]] auto const vectorTierCasesRegistered =
    registerVectorTierCases(std::make_index_sequence<isoline::compiler::x86_64::SimdTierTable.size() - 1> {});
} // namespace

TEST_CASE("Arm64Hostile.brTableLabelsStayWithinTheirWeight")
{
    // wasm3's br_table.0.wasm function 15, sized: one br_table naming two blocks over and over. Its arm64
    // compile allocates from the function's arena alone, which is sized alike with every standard library, so
    // its labels cost what the weight column says on each: the labels the larger table adds take no more than
    // the label's weight each, and each function stays within its reservation. Over a std::pmr pool, libc++
    // took 2.9 times the reservation (16 blocks a chunk: 8 MiB for a 512 KiB list of the table's targets).
    using isoline::compiler::CompileWeightClass;
    constexpr auto Column = static_cast<std::size_t>(Architecture::Arm64);
    constexpr auto Counts = std::to_array({ 1'000, 16'384 });
    auto allocations = std::array<uint64_t, Counts.size()> {};
    for (auto const [index, count]: core::views::enumerate(Counts))
    {
        auto const piece = wideSwitch(count);
        auto const module = moduleOf(WeightProbe { .weightClass = CompileWeightClass::SwitchLabel,
                                                   .name = "one wide br_table",
                                                   .piece = piece,
                                                   .repetitions = 1 });
        auto arena = MeasuringArena { LargeBudget };
        auto const compiled =
            compileOn(*module,
                      uncapped(hostileConfigFor(Architecture::Arm64, ExecutionMode::Production, {})),
                      arena,
                      CompileCancellation {});
        REQUIRE(compiled.has_value());
        auto const& window = arena.windows().front();
        allocations[static_cast<std::size_t>(index)] = window.peak - window.baseline;
        auto const reservation =
            compileReservationOf(module->module(), module->module().code.front(), Architecture::Arm64, {});
        INFO(count << " labels: " << allocations[static_cast<std::size_t>(index)] << " bytes allocated, "
                   << reservation << " reserved");
        CHECK(allocations[static_cast<std::size_t>(index)] <= reservation);
    }
    auto const added = static_cast<uint64_t>(Counts[1] - Counts[0]);
    auto const perLabel = (allocations[1] > allocations[0] ? allocations[1] - allocations[0] : 0) / added;
    auto const weight =
        isoline::compiler::CompileWeights[static_cast<std::size_t>(CompileWeightClass::SwitchLabel)];
    // Printed, so that each standard library's figure is on record (docs/compiler.md).
    std::println("arm64 wide br_table: {} and {} bytes for {} and {} labels, {} per added label (weight {})",
                 allocations[0],
                 allocations[1],
                 Counts[0],
                 Counts[1],
                 perLabel,
                 weight.bytesPerUnit[Column]);
    CHECK(perLabel <= weight.bytesPerUnit[Column]);
}

TEST_CASE("X86_64Hostile.bulkMemorySectionsStayWithinTheReservation")
{
    // wasm3's memory_copy.4217.wasm function 0, sized: a run of memory.fill and memory.copy of constants,
    // each of which defers three out-of-line sections (#541's L7), so that the encoder's list of deferred
    // paths grows to tens of KiB. Its x86-64 compile allocates from the function's arena alone, as arm64's
    // does (Arm64Hostile.brTableLabelsStayWithinTheirWeight): over a std::pmr pool, libc++ took 1.5 times the
    // reservation (16 blocks a chunk: 1 MiB for a 64 KiB list).
    using isoline::compiler::CompileWeightClass;
    constexpr auto Counts = std::to_array<std::size_t>({ 100, 200, 400 });
    for (auto const count: Counts)
    {
        auto const module =
            moduleOf(WeightProbe { .weightClass = CompileWeightClass::StubCall,
                                   .name = "memory.fill and memory.copy of constants",
                                   .piece = "i32.const 0 i32.const 255 i32.const 64 memory.fill "
                                            "i32.const 64 i32.const 0 i32.const 64 memory.copy",
                                   .repetitions = count });
        auto arena = MeasuringArena { LargeBudget };
        auto const compiled =
            compileOn(*module,
                      uncapped(hostileConfigFor(Architecture::X64, ExecutionMode::Production, {})),
                      arena,
                      CompileCancellation {});
        REQUIRE(compiled.has_value());
        auto const& window = arena.windows().front();
        auto const allocated = window.peak - window.baseline;
        auto const reservation =
            compileReservationOf(module->module(), module->module().code.front(), Architecture::X64, {});
        INFO(count << " pairs: " << allocated << " bytes allocated, " << reservation << " reserved");
        CHECK(allocated <= reservation);
    }
}

TEST_CASE("Hostile.compilesLargeOrdinaryFunctionsUnderTheDefaultBudget", "[.hostile]")
{
    // Task 18's acceptance under the default LoadLimits::maxCompileBytes and CompileLimits: a function of
    // 200'000 plain units (arithmetic, branches, ifs, selects and global accesses) and one of 50'000 units of
    // calls of two arguments (a call every fourth unit) compile, each reserving no more than the budget and
    // allocating no more than it reserved. Not every large function does: the budget refuses a function of
    // more than about 75'000 loads and stores (3'585 bytes each), 8'300 call_indirects (32'391 bytes each),
    // 23'800 checked arithmetic units (11'274 bytes each) or 31'000 float roundings (8'712 bytes each),
    // BudgetExceeded before its work (docs/compiler.md); a module that needs more raises maxCompileBytes.
    using isoline::compiler::CompileWeightClass;
    auto const plain =
        std::string { "local.get 0 local.get 1 i32.add local.get 1 i32.mul local.set 0 "
                      "block local.get 0 br_if 0 local.get 1 local.set 0 end "
                      "local.get 0 if local.get 1 local.set 0 else local.get 0 local.set 1 end "
                      "local.get 0 local.get 1 local.get 0 select local.set 0 "
                      "global.get $global i32.const 1 i32.add global.set $global" };
    auto const calls = std::string { "local.get 0 local.get 1 call $callee local.set 0" };
    struct Ordinary
    {
        std::string_view name;
        WeightProbe probe;
        uint64_t units;
    };
    auto const budget = isoline::api::LoadLimits {}.maxCompileBytes;
    for (auto const& [name, probe, units]:
         { Ordinary { "200'000 plain units", { CompileWeightClass::Plain, "plain", plain, 6'897 }, 200'000 },
           Ordinary {
               "50'000 units of calls", { CompileWeightClass::Call, "calls", calls, 12'500 }, 50'000 } })
    {
        auto const module = moduleOf(probe);
        auto const& function = module->module().code.front();
        auto arena = MeasuringArena { budget };
        auto const compiled =
            compileOn(*module, hostileConfig(ExecutionMode::Production, {}), arena, CompileCancellation {});
        INFO(name << ": " << describe(compiled, arena, *module, function));
        CHECK(isoline::binary::bodyUnits(function) >= units);
        CHECK(compileReservationOf(module->module(), function, P5Architecture, {}) <= budget);
        CHECK(compiled.has_value());
        CHECK(arena.windows().front().peak - arena.windows().front().baseline
              <= arena.windows().front().reservation);
        std::println("{}: {} units, reservation {} of a {}-byte budget, arena peak {}",
                     name,
                     isoline::binary::bodyUnits(function),
                     compileReservationOf(module->module(), function, P5Architecture, {}),
                     budget,
                     arena.peak());
    }
}

namespace
{

/// The i64 parameters of tailCallChains()' wide functions, past the i32 countdown: a thousand arguments in
/// all.
constexpr auto ChainWords = uint32_t { 999 };

/// The function indices of tailCallChains().
enum class ChainFunction : uint8_t
{
    Rotate,    ///< (countdown, p1..p999): p1 + p999 at 0; else itself, p rotated left by one, alternately by
               ///< return_call_ref and by return_call.
    Wide,      ///< (countdown, p1..p999): p1 + p999 at 0; else Narrow with p1 + p999.
    Narrow,    ///< (countdown, acc): acc at 0; else Wide with acc + 1 .. acc + 999.
    RotateRun, ///< (countdown): Rotate with p_j = 7j.
    NarrowRun, ///< (countdown): Narrow with acc 5.
};

/// The index of @p function.
[[nodiscard]] constexpr uint8_t indexOf(ChainFunction function) noexcept
{
    return std::to_underlying(function);
}

/// Tail-call chains of a thousand arguments: Rotate keeps its stack-argument area as it calls itself, Wide
/// and Narrow shrink it to nothing and grow it back at every hop. Exported: RotateRun as "rotate", NarrowRun
/// as "alternate".
[[nodiscard]] std::shared_ptr<ValidatedModule const> tailCallChains()
{
    using isoline::binary::testing::code;
    using isoline::binary::testing::i32Const;
    using isoline::binary::testing::i64Const;
    using isoline::binary::testing::localGet;
    constexpr auto IfI64 = std::array<uint8_t, 2> { 0x04, 0x7E };
    auto const countdownLess = code({ localGet(0), i32Const(1), { 0x6B } });
    auto const sumOfEnds = code({ localGet(1), localGet(ChainWords), { 0x7C } });
    auto const returnCall = [](ChainFunction callee) {
        return Bytes { 0x12, indexOf(callee) };
    };

    auto rotated = countdownLess;
    for (auto const word: std::views::iota(uint32_t { 2 }, ChainWords + 1))
        append(rotated, localGet(word));
    append(rotated, localGet(1));
    auto rotate = code({ localGet(0), { 0x45 }, { IfI64.begin(), IfI64.end() }, sumOfEnds, { 0x05 } });
    append(rotate, code({ localGet(0), i32Const(1), { 0x71 }, { IfI64.begin(), IfI64.end() }, rotated }));
    append(rotate, { 0xD2, indexOf(ChainFunction::Rotate), 0x15, 0x00, 0x05 });
    append(rotate, code({ rotated, returnCall(ChainFunction::Rotate), { 0x0B, 0x0B } }));

    auto const wide = code({ localGet(0),
                             { 0x45 },
                             { IfI64.begin(), IfI64.end() },
                             sumOfEnds,
                             { 0x05 },
                             countdownLess,
                             sumOfEnds,
                             returnCall(ChainFunction::Narrow),
                             { 0x0B } });

    auto narrow = code({ localGet(0), { 0x45 }, { IfI64.begin(), IfI64.end() }, localGet(1), { 0x05 } });
    append(narrow, countdownLess);
    for (auto const word: std::views::iota(uint32_t { 1 }, ChainWords + 1))
        append(narrow, code({ localGet(1), i64Const(word), { 0x7C } }));
    append(narrow, code({ returnCall(ChainFunction::Wide), { 0x0B } }));

    auto rotateRun = localGet(0);
    for (auto const word: std::views::iota(uint32_t { 1 }, ChainWords + 1))
        append(rotateRun, i64Const(7 * int64_t { word }));
    append(rotateRun, returnCall(ChainFunction::Rotate));

    auto wideParams = std::vector<ValueType> { I32 };
    wideParams.insert(wideParams.end(), ChainWords, I64);
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = wideParams, .results = { I64 } })
        .type(FuncType { .params = { I32, I64 }, .results = { I64 } })
        .type(FuncType { .params = { I32 }, .results = { I64 } })
        .function(0, {}, std::move(rotate))
        .function(0, {}, wide)
        .function(1, {}, std::move(narrow))
        .function(2, {}, std::move(rotateRun))
        .function(2, {}, code({ localGet(0), i64Const(5), returnCall(ChainFunction::Narrow) }))
        .exportFunction("rotate", indexOf(ChainFunction::RotateRun))
        .exportFunction("alternate", indexOf(ChainFunction::NarrowRun))
        // A declarative segment of Rotate, for ref.func.
        .element({ 0x03, 0x00, 0x01, indexOf(ChainFunction::Rotate) });
    return validated(builder);
}

/// What "rotate" returns for @p countdown: p1 + p999 of p_j = 7j rotated left @p countdown times.
[[nodiscard]] uint64_t rotateResult(uint32_t countdown)
{
    auto const word = [](uint64_t position) {
        return 7 * ((position % ChainWords) + 1);
    };
    return word(countdown) + word(uint64_t { countdown } + ChainWords - 1);
}

/// What "alternate" returns for @p countdown: Narrow and Wide in turn, from Narrow with acc 5.
[[nodiscard]] uint64_t alternateResult(uint32_t countdown)
{
    auto accumulator = uint64_t { 5 };
    auto narrow = true;
    for (; countdown != 0; --countdown)
    {
        // Narrow passes acc + 1 .. acc + 999 on; Wide passes their ends' sum back.
        if (!narrow)
            accumulator = (accumulator + 1) + (accumulator + ChainWords);
        narrow = !narrow;
    }
    return narrow ? accumulator : (accumulator + 1) + (accumulator + ChainWords);
}

/// 50'000 reference locals, the most a function declares (DecodeLimits::maxLocals): 25'000 of (ref $0) and
/// 25'000 of (ref null $0), each set from the parameter, live across a loop that calls through one by
/// call_ref and swaps two, and each read after it (ref.is_null, summed). Function 0 is $0's callee, 1 the
/// hostile one ((ref $0), i32 countdown) -> i32, 2 exported "run": countdown -> function 1 of a reference to
/// function 0.
[[nodiscard]] std::shared_ptr<ValidatedModule const> fiftyThousandReferenceLocals()
{
    constexpr auto Half = uint32_t { 25'000 };
    constexpr auto First = uint32_t { 2 }; // past the parameters
    using isoline::binary::testing::code;
    using isoline::binary::testing::encodeU32;
    using isoline::binary::testing::i32Const;
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    auto const localTee = [](uint32_t index) {
        return code({ { 0x22 }, encodeU32(index) });
    };
    auto body = localGet(0);
    for (auto const local: std::views::iota(First, First + (2 * Half)))
        append(body, localTee(local));
    append(body, { 0x1A, 0x03, 0x40 }); // drop, loop
    append(body, code({ localGet(First + Half), { 0x14, 0x00 } }));
    append(body, code({ localGet(First), localGet(First + 1), localSet(First), localSet(First + 1) }));
    append(body, code({ localGet(1), i32Const(1), { 0x6B }, localTee(1), { 0x0D, 0x00, 0x0B } }));
    append(body, i32Const(0));
    for (auto const local: std::views::iota(First, First + (2 * Half)))
        append(body, code({ localGet(local), { 0xD1, 0x6A } }));
    auto locals =
        std::vector<ValueType>(Half, isoline::binary::concreteRef(0, isoline::binary::Nullable::No));
    locals.insert(locals.end(), Half, isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes));
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = { isoline::binary::concreteRef(0, isoline::binary::Nullable::No), I32 },
                         .results = { I32 } })
        .type(FuncType { .params = { I32 }, .results = { I32 } })
        .function(0, {}, {})
        .function(1, std::move(locals), std::move(body))
        .function(2, {}, code({ { 0xD2, 0x00 }, localGet(0), { 0x10, 0x01 } }))
        .exportFunction("run", 2)
        .element({ 0x03, 0x00, 0x01, 0x00 });
    return validated(builder);
}

/// Compiles @p module for each architecture in each mode, on every host, under the default
/// LoadLimits::maxCompileBytes and CompileLimits: it compiles (never FrameTooLarge, nor past the budget), its
/// functions' reservations are within the budget, and each allocates no more than it reserved.
void requireCompilesUnderTheDefaultBudget(ValidatedModule const& module)
{
    auto const budget = isoline::api::LoadLimits {}.maxCompileBytes;
    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            auto arena = MeasuringArena { budget };
            auto const compiled =
                compileOn(module, hostileConfigFor(architecture, mode, {}), arena, CompileCancellation {});
            INFO(isoline::compiler::CompileArchitectureNames[static_cast<std::size_t>(architecture)]
                 << (mode == ExecutionMode::Production ? " (Production): " : " (Deterministic): ")
                 << (compiled ? std::string { "compiled" } : isoline::compiler::describe(compiled.error())));
            REQUIRE(compiled.has_value());
            for (auto const& function: module.module().code)
                CHECK(compileReservationOf(module.module(), function, architecture, {}) <= budget);
            for (auto const& window: arena.windows())
                CHECK(window.peak - window.baseline <= window.reservation);
        }
}

/// The function @p name exports from @p instance's module, the first instance of its store.
[[nodiscard]] isoline::runtime::FuncAddr exportedFunction(
    isoline::execution::testing::CompiledInstance& instance, std::string_view name)
{
    for (auto const& [exported, value]: instance.store().moduleInstance(0).exports)
        if (exported == name)
            return value.address;
    FAIL("no export " << name);
    return {};
}

/// What @p instance's @p function returns for @p arguments, invoked on a thread whose stack holds the native
/// stack its store's limits grant an invocation of its code (requiredNativeStack(), at its code's rate), and
/// the host frames above the entry besides (SmallStackBytes): Deterministic mode refuses an entry with less
/// than its grant left below it (CallStackExhausted, before any guest code runs), so that the store's static
/// limits always fire before the native one (P5 Decision "Native stack limit"). For a store whose limits
/// raise the grant past what the test thread's own stack holds: Windows reserves its main thread 1 MiB, which
/// HarnessLimits is sized for. Catch2 asserts nothing on the thread: the caller checks the result.
[[nodiscard]] std::expected<std::vector<isoline::runtime::Value>, isoline::runtime::Abrupt>
invokeOnGrantedStack(isoline::execution::testing::CompiledInstance& instance,
                     isoline::runtime::FuncAddr function,
                     std::vector<isoline::runtime::Value> const& arguments)
{
    auto const grant = isoline::execution::requiredNativeStack(*isoline::execution::hostFrameRule(),
                                                               instance.store().limits(),
                                                               instance.code().compiled().wideValues);
    auto result = std::expected<std::vector<isoline::runtime::Value>, isoline::runtime::Abrupt> {};
    auto const ran = isoline::runtime::testing::runOnSmallStack(
        static_cast<std::size_t>(grant) + isoline::runtime::testing::SmallStackBytes,
        [&] { result = instance.invoke(function, arguments); });
    REQUIRE(ran.has_value());
    return result;
}

} // namespace

TEST_CASE("Hostile.tailCallChainsWithThousandArguments", "[.hostile]")
{
    // Tail-call chains of a thousand arguments (P5b Decision D7), most of them on the stack on either target:
    // one that keeps its stack-argument area hop after hop, through return_call_ref and return_call in turn,
    // and one whose area shrinks to nothing and grows back at every hop. Each compiles on both targets in
    // both modes under the default budget, x86-64's ret imm16 well within its 65'535 bytes; and where the
    // host runs compiled code, a thousand hops of each return what the chain computes, in constant native
    // stack.
    using isoline::runtime::I32;
    using isoline::runtime::I64;
    using isoline::runtime::Value;
    auto const module = tailCallChains();
    requireCompilesUnderTheDefaultBudget(*module);
    if (!isoline::execution::testing::hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        auto instance = isoline::execution::testing::CompiledInstance::create(
            module, isoline::execution::testing::hostConfig(mode, {}));
        REQUIRE(instance.has_value());
        for (auto const countdown: { 0U, 1U, 2U, 998U, 999U, 1'000U, 2'001U })
        {
            CAPTURE(mode, countdown);
            auto const arguments = std::vector<Value> { I32 { countdown } };
            CHECK((*instance)->invoke(exportedFunction(**instance, "rotate"), arguments)
                  == std::vector<Value> { I64 { rotateResult(countdown) } });
            CHECK((*instance)->invoke(exportedFunction(**instance, "alternate"), arguments)
                  == std::vector<Value> { I64 { alternateResult(countdown) } });
        }
    }
}

TEST_CASE("Hostile.fiftyThousandReferenceLocals", "[.hostile]")
{
    // The most reference locals a function declares, typed and non-defaultable or nullable (P5b Decision
    // D8: a reference is one word, its placeholder a bottom null never read), all live across a loop that
    // calls by call_ref: compiled on both targets in both modes under the default budget, never
    // FrameTooLarge; and run where the host runs compiled code, none of them null.
    using isoline::runtime::I32;
    using isoline::runtime::Value;
    auto const module = fiftyThousandReferenceLocals();
    requireCompilesUnderTheDefaultBudget(*module);
    if (!isoline::execution::testing::hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        // A store whose stack values hold the function's 50'002 locals, its operands besides.
        auto limits = isoline::execution::testing::HarnessLimits;
        limits.maxStackValues = 60'000;
        auto instance = isoline::execution::testing::CompiledInstance::create(
            module,
            isoline::execution::testing::hostConfig(mode, {}),
            isoline::execution::testing::InstanceOptions { .limits = limits });
        REQUIRE(instance.has_value());
        auto const ran = invokeOnGrantedStack(
            **instance, exportedFunction(**instance, "run"), std::vector<Value> { I32 { 3U } });
        CHECK(ran == std::vector<Value> { I32 { 0U } });
    }
}

TEST_CASE("Hostile.manyTinyFunctionsStayWithinTheArtifactCap", "[.hostile]")
{
    // Task 16's carry: the functions of a module that adds almost nothing per function, and whose entry
    // adapters move the most a signature can, compile under the default caps: each function's cap is its
    // own, and its parameters' allowance pays for its adapter (E5).
    auto const config = hostileConfig(ExecutionMode::Production, {});
    struct Shape
    {
        std::string_view name;
        uint32_t functions;
        std::vector<ValueType> params;
    };
    for (auto const& [name, functions, params]:
         { Shape { "20'000 empty functions", 20'000, {} },
           Shape { "2'000 empty functions of 1'000 parameters", 2'000, std::vector(1'000, I64) } })
    {
        auto const module = manyTinyFunctions(functions, params);
        auto arena = MeasuringArena { LargeBudget };
        auto const compiled = compileOn(*module, config, arena, CompileCancellation {});
        INFO(name << ": "
                  << (compiled ? std::format("{} bytes of code", compiled->code.size())
                               : isoline::compiler::describe(compiled.error())));
        CHECK(compiled.has_value());
        CHECK(arena.charged() == 0);
    }
}

TEST_CASE("Arm64Hostile.compileTimeIsLinearInTheFunctions")
{
    // arm64's encode() cross-checks each function's tail branches against the module's entries by the b's
    // label (directTailBranchesOf()), so that a module of four times the functions compiles in about four to
    // six times the processor time. Its earlier check gathered and sorted every entry's offset for each
    // function, quadratic in the functions: 16 to 28 times. Processor time, not wall time, so that a loaded
    // machine's preemption does not count; each size's least of three compiles.
    constexpr auto Smaller = uint32_t { 1'500 };
    constexpr auto Larger = Smaller * 4;
    constexpr auto Runs = 3;
    constexpr auto MostRatio = 10.0;
    auto const config = hostileConfigFor(Architecture::Arm64, ExecutionMode::Production, {});
    auto const least = [&](uint32_t functions) {
        auto const module = manyTinyFunctions(functions, {});
        auto best = std::numeric_limits<std::clock_t>::max();
        for ([[maybe_unused]] auto const run: std::views::iota(0, Runs))
        {
            auto arena = MeasuringArena { LargeBudget };
            auto const began = std::clock();
            auto const compiled = compileOn(*module, config, arena, CompileCancellation {});
            auto const took = std::clock() - began;
            REQUIRE(compiled.has_value());
            best = std::min(best, took);
        }
        return static_cast<double>(best) / CLOCKS_PER_SEC;
    };
    auto const smaller = least(Smaller);
    auto const larger = least(Larger);
    INFO(Smaller << " functions: " << smaller << " s, " << Larger << " functions: " << larger << " s");
    REQUIRE(smaller > 0);
    CHECK(larger < MostRatio * smaller);
}

TEST_CASE("Hostile.refusesPastTheMemoryBudget", "[.hostile]")
{
    // maxCompileBytes of 1 MiB and 50'000 locals live across a loop: refused BudgetExceeded in that function,
    // the arena never past its budget, and nothing left charged (ASan's leak check sees nothing either).
    auto const budget = uint64_t { 1 } << 20;
    auto const module = localsAcrossALoop();
    auto arena = MeasuringArena { budget };
    auto const compiled =
        compileOn(*module, hostileConfig(ExecutionMode::Production, {}), arena, CompileCancellation {});
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::BudgetExceeded);
    CHECK(compiled.error().function == 0);
    CHECK(compiled.error().limit == budget);
    CHECK(arena.peak() <= budget);
    CHECK(arena.charged() == 0);
}

TEST_CASE("Hostile.refusesPastTheArtifactCap")
{
    // A function whose code and adapter outgrow its cap is refused ArtifactTooLarge at that function, before
    // the next one is compiled, and the cap it names is its own: here the ceiling, under what its shape
    // derives, and under what an adapter moving 1'000 parameters takes.
    auto config = hostileConfig(ExecutionMode::Production, {});
    config.limits.artifactBytesFloor = 0;
    config.limits.artifactBytesCeiling = 4'096;
    auto const module = manyTinyFunctions(2'000, std::vector(1'000, I64));
    auto const cap = isoline::compiler::artifactCapOf(
        config.limits, config.target.architecture, isoline::compiler::artifactShapeOf(module->module(), 0));
    REQUIRE(cap == config.limits.artifactBytesCeiling);
    auto arena = MeasuringArena { LargeBudget };
    auto const compiled = compileOn(*module, config, arena, CompileCancellation {});
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::ArtifactTooLarge);
    CHECK(compiled.error().function == 0);
    CHECK(compiled.error().limit == cap);
    CHECK(compiled.error().requested > cap);
    CHECK(arena.charged() == 0);
}

TEST_CASE("Hostile.refusesAnOversizedBody")
{
    // maxFunctionBodyUnits of 1'000: the second function's 1'001 units are refused FunctionTooLarge, naming
    // it, before its bound is reserved.
    auto config = hostileConfig(ExecutionMode::Production, {});
    config.limits.maxFunctionBodyUnits = 1'000;
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .function(0, {}, repeated({ 0x01 }, 999))
        .function(0, {}, repeated({ 0x01 }, 1'000));
    auto const module = validated(builder);
    auto arena = MeasuringArena { LargeBudget };
    auto const compiled = compileOn(*module, config, arena, CompileCancellation {});
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::FunctionTooLarge);
    CHECK(compiled.error().function == 1);
    CHECK(compiled.error().requested == 1'001);
    CHECK(compiled.error().limit == 1'000);
    CHECK(arena.windows().size() == 1);
    CHECK(arena.charged() == 0);
}

TEST_CASE("Hostile.refusesTheLargestBodyPastTheDefaultBudget", "[.hostile]")
{
    // A body of the decoder's largest size (7'654'321 bytes, the JS API's limit): within
    // maxFunctionBodyUnits, its bound is past the default maxCompileBytes, so it is refused BudgetExceeded
    // before any of its work.
    constexpr auto BodyBytes = std::size_t { 7'654'321 };
    auto builder = ModuleBuilder {};
    // The body's size counts its locals' vector (one byte) and its end (one byte) too.
    builder.type(FuncType {}).function(0, {}, repeated({ 0x01 }, BodyBytes - 2));
    auto const module = validated(builder);
    auto const budget = isoline::api::LoadLimits {}.maxCompileBytes;
    auto arena = MeasuringArena { budget };
    auto const compiled =
        compileOn(*module, hostileConfig(ExecutionMode::Production, {}), arena, CompileCancellation {});
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::BudgetExceeded);
    CHECK(compiled.error().requested
          == compileReservationOf(module->module(), module->module().code.front(), P5Architecture, {}));
    CHECK(arena.allocationPeak() < uint64_t { 1 } << 20);
    CHECK(arena.charged() == 0);
}

namespace
{

/// A function of @p additions i32.adds chained onto its parameter: two IR instructions each, all in one
/// block.
[[nodiscard]] std::shared_ptr<ValidatedModule const> additionChain(std::size_t additions)
{
    auto body = Bytes { 0x20, 0x00 };
    append(body, repeated({ 0x41, 0x01, 0x6A }, additions));
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I32 } }).function(0, {}, std::move(body));
    return validated(builder);
}

/// What a compile cancelled from another thread came to.
struct CancelledCompile
{
    std::expected<CompiledCode, CompileError> outcome; ///< Cancelled, or the code when it was done first.
    /// From the cancellation to the first poll that saw it, from when on the compile only unwinds, whether
    /// its work allocated or not (CompileCancellation::hasStopped()); none when no poll saw it.
    std::optional<std::chrono::nanoseconds> stopped;
    std::chrono::nanoseconds returned; ///< From the cancellation to its return.
    uint64_t charged;                  ///< What its arena still charged after it.
    uint64_t held;                     ///< The bytes it had allocated at the moment it was cancelled.
    /// Of returned, the time the frees passed upstream took (MeasuringArena::released()): the heap's and
    /// the system's share of the unwinding, not the compiler's.
    std::chrono::nanoseconds released;
    uint64_t releasedCpuTicks;     ///< The CPU time of those frees (MeasuringArena::releasedCpuTicks()).
    std::vector<FreedPiece> freed; ///< Those frees' shapes, for releaseOf().
};

/// Compiles @p module on this thread while another one waits for @p due, then cancels it, and watches for the
/// first poll that sees the cancellation; the two meet only through the arena's atomic counts and the
/// cancellation's flags.
/// @param due Returns true once the cancellation is due: polled by the other thread, so it reads atomics
/// only.
[[nodiscard]] CancelledCompile cancelWhen(ValidatedModule const& module,
                                          CompileConfig const& config,
                                          MeasuringArena& arena,
                                          std::function<bool()> const& due)
{
    auto cancellation = CompileCancellation {};
    auto isReturned = std::atomic<bool> { false };
    auto cancelledAt = std::chrono::steady_clock::time_point {};
    auto stoppedAt = std::optional<std::chrono::steady_clock::time_point> {};
    auto held = uint64_t { 0 };
    auto canceller = std::thread { [&] {
        while (!due())
            std::this_thread::yield();
        cancelledAt = std::chrono::steady_clock::now();
        held = arena.allocated();
        arena.timeFreesFromNow();
        cancellation.cancel();
        while (!cancellation.hasStopped() && !isReturned.load(std::memory_order_acquire))
            std::this_thread::yield();
        if (cancellation.hasStopped())
            stoppedAt = std::chrono::steady_clock::now();
    } };
    auto outcome = compileOn(module, config, arena, cancellation);
    auto const returnedAt = std::chrono::steady_clock::now();
    isReturned.store(true, std::memory_order_release);
    canceller.join();
    return CancelledCompile { .outcome = std::move(outcome),
                              .stopped = stoppedAt.transform([&](auto at) { return at - cancelledAt; }),
                              .returned = returnedAt - cancelledAt,
                              .charged = arena.charged(),
                              .held = held,
                              .released = arena.released(),
                              .releasedCpuTicks = arena.releasedCpuTicks(),
                              .freed = std::vector(arena.freed().begin(), arena.freed().end()) };
}

/// The allocations a whole compile of @p module makes.
[[nodiscard]] uint64_t allocationsOf(ValidatedModule const& module, CompileConfig const& config)
{
    auto whole = MeasuringArena { LargeBudget };
    auto const compiled = compileOn(module, config, whole, CompileCancellation {});
    INFO((compiled ? std::string {} : isoline::compiler::describe(compiled.error())));
    REQUIRE(compiled.has_value());
    return whole.allocations();
}

/// Compiles @p module on this thread while another one cancels it once the compile has made @p at
/// allocations; the two meet only through the arena's atomic count and the cancellation flag.
[[nodiscard]] CancelledCompile cancelFromAnotherThread(ValidatedModule const& module,
                                                       CompileConfig const& config,
                                                       uint64_t at)
{
    auto arena = MeasuringArena { LargeBudget };
    return cancelWhen(module, config, arena, [&] { return arena.allocations() >= at; });
}

} // namespace

TEST_CASE("Hostile.cancelsFromAnotherThread", "[threading]")
{
    // A function of 200'000 IR instructions, cancelled from another thread at a quarter, half and three
    // quarters of its compile's allocations: each fails Cancelled with nothing left charged.
    auto const module = additionChain(100'000);
    auto const config = hostileConfig(ExecutionMode::Production, {});
    auto const allocations = allocationsOf(*module, config);
    auto cancelledRuns = 0;
    for (auto const quarter: std::views::iota(uint64_t { 1 }, uint64_t { 4 }))
    {
        auto const cancelled = cancelFromAnotherThread(*module, config, allocations * quarter / 4);
        INFO("cancelled at allocation " << allocations * quarter / 4 << " of " << allocations);
        CHECK(cancelled.charged == 0);
        if (cancelled.outcome)
            continue; // Past the last poll: nothing left to stop.
        CHECK(cancelled.outcome.error().code == CompileErrorCode::Cancelled);
        ++cancelledRuns;
    }
    CHECK(cancelledRuns >= 2);
}

namespace
{

/// A function of @p pieces blocks in a row, each a br_if out of it around a local.set: two blocks of a few
/// instructions per piece, so that every block-proportional walk of the compile (dominators, loop nesting,
/// layout, liveness, the allocator's tails, the encoder) is long, and so are the ones that allocate nothing.
[[nodiscard]] std::shared_ptr<ValidatedModule const> blockChain(std::size_t pieces)
{
    // block, local.get 0, br_if 0, local.get 1, local.set 0, end
    auto body = repeated({ 0x02, 0x40, 0x20, 0x00, 0x0D, 0x00, 0x20, 0x01, 0x21, 0x00, 0x0B }, pieces);
    append(body, { 0x20, 0x00 });
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32, I32 }, .results = { I32 } }).function(0, {}, std::move(body));
    return validated(builder);
}

/// A function of @p loads i32.loads in a row, each from the address the one before it loaded: two IR
/// instructions a load, and eight besides, so that the most IR instructions translation may produce
/// (CompileLimits::maxFunctionInstructions) fit a body within the decoder's limit.
[[nodiscard]] std::shared_ptr<ValidatedModule const> loadChain(std::size_t loads)
{
    auto body = Bytes { 0x20, 0x00 };                    // local.get 0
    append(body, repeated({ 0x28, 0x02, 0x00 }, loads)); // i32.load align=2 offset=0
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I32 } })
        .function(0, {}, std::move(body))
        .memory(isoline::binary::Limits { .min = 1, .max = std::nullopt });
    return validated(builder);
}

/// The loads of the loadChain() at CompileLimits::maxFunctionInstructions under @p limits.
[[nodiscard]] std::size_t loadsAtTheCap(isoline::compiler::CompileLimits const& limits)
{
    return static_cast<std::size_t>((limits.maxFunctionInstructions - 8) / 2);
}

/// What freeing some pieces took: wall-clock time, and the freeing thread's CPU time.
struct Releasing
{
    std::chrono::nanoseconds wall; ///< From the first free to the last one's return.
    uint64_t cpuTicks;             ///< The freeing thread's CPU time, in runtime::testing::threadCpuTicks().
};

/// How long freeing @p pieces again takes: each allocated from a counting arena over the heap, as a
/// MeasuringArena's are, every page of it touched, then all freed in order, the frees alone timed. What a
/// cancelled compile's release is measured against: the same shapes, on the same machine, by the thread's
/// CPU time, which the time it waits for a CPU on a loaded machine does not enter.
[[nodiscard]] Releasing releaseOf(std::span<FreedPiece const> pieces)
{
    constexpr auto PageBytes = std::size_t { 4'096 };
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto pointers = std::vector<std::byte*> {};
    pointers.reserve(pieces.size());
    for (auto const& piece: pieces)
    {
        auto* const pointer = static_cast<std::byte*>(arena.allocate(piece.bytes, piece.alignment));
        for (auto const page: std::views::iota(std::size_t { 0 }, (piece.bytes + PageBytes - 1) / PageBytes))
            pointer[page * PageBytes] = std::byte { 1 };
        pointers.push_back(pointer);
    }
    auto const started = std::chrono::steady_clock::now();
    auto const startedCpu = isoline::runtime::testing::threadCpuTicks();
    for (auto const [index, piece]: core::views::enumerate(pieces))
        arena.deallocate(pointers[static_cast<std::size_t>(index)], piece.bytes, piece.alignment);
    auto const cpuTicks = isoline::runtime::testing::threadCpuTicks() - startedCpu;
    return Releasing { .wall = std::chrono::steady_clock::now() - started, .cpuTicks = cpuTicks };
}

/// Compiles @p module on this thread while another one cancels it @p after the compile started.
[[nodiscard]] CancelledCompile cancelAfter(ValidatedModule const& module,
                                           CompileConfig const& config,
                                           std::chrono::nanoseconds after)
{
    auto arena = MeasuringArena { LargeBudget };
    auto const dueAt = std::chrono::steady_clock::now() + after;
    return cancelWhen(module, config, arena, [&] { return std::chrono::steady_clock::now() >= dueAt; });
}

} // namespace

TEST_CASE("Hostile.cancelsALargeFunctionPromptly", "[.perf]")
{
    // A function of 600'000 blocks, one of loads at CompileLimits::maxFunctionInstructions, and one of 12.6 M
    // live-in entries (2'048 values across the 6'146 blocks of 2'048 ifs: liveness's walks and the gap moves'
    // table), each cancelled from another thread at each eighth of the time an uncancelled compile of it
    // takes (the quicker of two), so that the cancellation lands in every phase, the walks that allocate
    // nothing included: each stops working within 100 ms of the cancellation (its first poll that sees it,
    // whether the work before it allocated or not), returns Cancelled, its function's memory given back chunk
    // by chunk, and leaves nothing charged. The 600'000 blocks and the live-ins (a tenth of a GiB held at
    // most) also return within 100 ms. The function at the cap holds 4 to 5 GB when it is cancelled, which
    // the heap and the system take back at their own pace, one that the machine's load scales and the
    // compiler does not own: so its return is bounded in two parts (docs/compiler.md). The frees passed
    // upstream after the cancellation are timed ("released"); the rest of the return, the compiler's own
    // unwinding, is within 100 ms, and released is within twice what freeing the same pieces again takes,
    // each of its pages touched, measured right after the case on the same machine (releaseOf()), both by
    // the thread's CPU time: what the frees cost, less the waits for a CPU that a loaded machine adds to
    // either side and that a wall clock would count (runtime::testing::threadCpuTicks()). A compile
    // that completes in spite of its cancellation fails, and so does a load past the cap that is not refused.
    // A wall-clock bound, so release builds only (ctest -L perf), as the interrupt latency's.
    auto const config = uncappedConfig();
    {
        auto arena = MeasuringArena { LargeBudget };
        auto const past =
            compileOn(*loadChain(loadsAtTheCap(config.limits) + 1), config, arena, CompileCancellation {});
        REQUIRE_FALSE(past.has_value());
        REQUIRE(past.error().code == CompileErrorCode::TooManyInstructions);
    }
    /// How a case's return is bounded.
    enum class ReturnBound : uint8_t
    {
        Whole,         ///< The whole return within 100 ms.
        LessReleasing, ///< The return less its frees upstream within 100 ms, those within twice releaseOf().
    };
    struct Large
    {
        std::string_view name;
        std::shared_ptr<ValidatedModule const> module;
        ReturnBound bound;
    };
    for (auto const& [name, module, returnBound]:
         { Large { "600'000 blocks", blockChain(300'000), ReturnBound::Whole },
           Large { "loads at maxFunctionInstructions",
                   loadChain(loadsAtTheCap(config.limits)),
                   ReturnBound::LessReleasing },
           Large { "2'048 values across 2'048 ifs", valuesAcrossBlocks(2'048, 2'048), ReturnBound::Whole } })
    {
        INFO(name);
        auto whole = std::chrono::nanoseconds::max();
        for ([[maybe_unused]] auto const run: std::views::iota(0, 2))
        {
            auto arena = MeasuringArena { LargeBudget };
            auto const started = std::chrono::steady_clock::now();
            auto const compiled = compileOn(*module, config, arena, CompileCancellation {});
            whole = std::min(whole, std::chrono::steady_clock::now() - started);
            INFO((compiled ? std::string {} : isoline::compiler::describe(compiled.error())));
            REQUIRE(compiled.has_value());
        }
        std::println("{}: an uncancelled compile takes {} ms",
                     name,
                     std::chrono::duration_cast<std::chrono::milliseconds>(whole).count());
        constexpr auto Promptly = std::chrono::milliseconds { 100 };
        for (auto const eighth: std::views::iota(1, 8))
        {
            // A compile that ran quicker than the one measured, on a machine whose load fell, may be done
            // before its cancellation is due: that one cancelled nothing, so it is compiled again, twice at
            // most, each time against the quicker compile's own time (its cancellation's delay less how long
            // before it the compile returned), so that a falling load does not outrun the retries.
            auto cancelled = cancelAfter(*module, config, whole * eighth / 8);
            for ([[maybe_unused]] auto const retry: std::views::iota(0, 2))
                if (cancelled.outcome.has_value() && cancelled.returned < std::chrono::nanoseconds::zero())
                {
                    whole = std::min(whole, (whole * eighth / 8) + cancelled.returned);
                    cancelled = cancelAfter(*module, config, whole * eighth / 8);
                }
            auto const returned = std::chrono::duration_cast<std::chrono::milliseconds>(cancelled.returned);
            INFO("cancelled at " << eighth << "/8 of the compile, returned " << returned.count()
                                 << " ms after");
            REQUIRE_FALSE(cancelled.outcome.has_value());
            CHECK(cancelled.outcome.error().code == CompileErrorCode::Cancelled);
            REQUIRE(cancelled.stopped.has_value());
            auto const stopped = std::chrono::duration_cast<std::chrono::milliseconds>(*cancelled.stopped);
            auto const held =
                static_cast<double>(cancelled.held) / static_cast<double>(uint64_t { 1 } << 30U);
            auto const released = std::chrono::duration_cast<std::chrono::milliseconds>(cancelled.released);
            // The same pieces freed again, right after the case: what releasing them takes now.
            auto const releasingAgain = releaseOf(cancelled.freed);
            auto const again = std::chrono::duration_cast<std::chrono::milliseconds>(releasingAgain.wall);
            INFO("stopped " << stopped.count() << " ms after, held " << held << " GiB, released in "
                            << released.count() << " ms (" << cancelled.freed.size() << " frees, again "
                            << again.count() << " ms; CPU " << cancelled.releasedCpuTicks << " ticks, again "
                            << releasingAgain.cpuTicks << ")");
            CHECK(*cancelled.stopped <= Promptly);
            switch (returnBound)
            {
                case ReturnBound::Whole: CHECK(cancelled.returned <= Promptly); break;
                case ReturnBound::LessReleasing:
                    CHECK(cancelled.returned - cancelled.released <= Promptly);
                    CHECK(cancelled.releasedCpuTicks <= 2 * releasingAgain.cpuTicks);
                    break;
            }
            CHECK(cancelled.charged == 0);
            std::println(
                "{}, cancelled at {}/8 holding {:.2f} GiB: stopped working {} ms after, returned {} ms "
                "after, of which {} ms releasing {} pieces upstream (again: {} ms; CPU {} ticks, again {})",
                name,
                eighth,
                held,
                stopped.count(),
                returned.count(),
                released.count(),
                cancelled.freed.size(),
                again.count(),
                cancelled.releasedCpuTicks,
                releasingAgain.cpuTicks);
        }
    }
}

TEST_CASE("Hostile.cancelsAfterTheScanPromptly", "[.perf]")
{
    // The function of loads at CompileLimits::maxFunctionInstructions, selected, then allocated and cancelled
    // halfway through each phase after the scan (its placements, its gap moves, their sequentialization and
    // the rewrite), where the scan's per-register trees of held ranges are complete: the allocation returns
    // Cancelled, and its return less the frees passed upstream is within 100 ms, as the cap row's of
    // Hostile.cancelsALargeFunctionPromptly. Every exit of the allocation abandons those trees to
    // the function arena (LinearScanAllocator::allocate()); destroying them node by node takes about 115 ms
    // there.
    using isoline::compiler::registerallocation::AllocationPhase;
    using isoline::compiler::registerallocation::LinearScanAllocator;
    using isoline::compiler::registerallocation::ScanWork;
    auto const config = uncappedConfig();
    auto const module = loadChain(loadsAtTheCap(config.limits));
    auto const target = isoline::compiler::x86_64::X64Target::create(config.target);
    REQUIRE(target.has_value());

    /// Asks a compile's cancellation, counting the questions each phase asks, and cancels the compile at the
    /// question @p at of @p phase, the frees upstream timed from then on.
    class CancelInside final: public isoline::compiler::intermediate::IInterruption
    {
      public:
        CancelInside(CompileCancellation& cancellation,
                     ScanWork const& work,
                     MeasuringArena& arena,
                     std::optional<std::pair<AllocationPhase, uint64_t>> at) noexcept:
            _cancellation { &cancellation }, _work { &work }, _arena { &arena }, _at { std::move(at) }
        {
        }

        [[nodiscard]] isoline::compiler::intermediate::WalkControl control() const noexcept override
        {
            auto const phase = _work->phase;
            auto const asked = ++_questions[static_cast<std::size_t>(phase)];
            if (_at && _at->first == phase && _at->second == asked && !_cancelledAt)
            {
                _cancelledAt = std::chrono::steady_clock::now();
                _arena->timeFreesFromNow();
                _cancellation->cancel();
            }
            return isoline::compiler::CancellationInterruption { *_cancellation }.control();
        }

        /// The questions @p phase asked.
        [[nodiscard]] uint64_t questionsOf(AllocationPhase phase) const noexcept
        {
            return _questions[static_cast<std::size_t>(phase)];
        }

        /// When it cancelled the compile, if it did.
        [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> cancelledAt() const noexcept
        {
            return _cancelledAt;
        }

      private:
        CompileCancellation* _cancellation;
        ScanWork const* _work;
        MeasuringArena* _arena;
        std::optional<std::pair<AllocationPhase, uint64_t>> _at;
        mutable std::array<uint64_t, std::to_underlying(AllocationPhase::Rewrite) + 1> _questions {};
        mutable std::optional<std::chrono::steady_clock::time_point> _cancelledAt;
    };

    struct Allocated
    {
        std::expected<isoline::compiler::machine::FrameLayout, CompileError> outcome;
        std::array<uint64_t, std::to_underlying(AllocationPhase::Rewrite) + 1> questions {};
        std::optional<std::chrono::nanoseconds> returned;
        std::chrono::nanoseconds released {};
    };
    // Selects the function into a fresh function arena, then allocates it, cancelled at @p at.
    auto const allocateOnce = [&](std::optional<std::pair<AllocationPhase, uint64_t>> at) {
        auto arena = MeasuringArena { LargeBudget };
        auto cancellation = CompileCancellation {};
        auto memory = isoline::compiler::FunctionArena { arena, cancellation };
        auto const index = isoline::compiler::translation::ModuleIndex { module->module(), memory };
        auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*module, memory);
        auto const input =
            isoline::compiler::FunctionInput { .module = *module,
                                               .index = index,
                                               .config = config,
                                               .target = *target,
                                               .cancellation = cancellation,
                                               .memoryMinimumBytes = minimums,
                                               .memoryPageSizeLog2s = {},
                                               .verification =
                                                   isoline::compiler::optimization::Verification::AtEnd,
                                               .importedFunctions = 0,
                                               .codeIndex = 0 };
        auto selected = isoline::compiler::selectFunction(input, memory);
        REQUIRE(selected.has_value());
        auto work = ScanWork {};
        auto const interruption = CancelInside { cancellation, work, arena, at };
        auto outcome = LinearScanAllocator { config.limits, work }.allocate(
            selected->function, *target, module->frameCost(0), interruption, memory);
        auto const returnedAt = std::chrono::steady_clock::now();
        auto result = Allocated { .outcome = outcome,
                                  .returned = interruption.cancelledAt().transform(
                                      [&](auto cancelledAt) { return returnedAt - cancelledAt; }),
                                  .released = arena.released() };
        for (auto const phase: { AllocationPhase::BeforeScan,
                                 AllocationPhase::Scan,
                                 AllocationPhase::Placement,
                                 AllocationPhase::GapMoves,
                                 AllocationPhase::Sequentialization,
                                 AllocationPhase::Rewrite })
            result.questions[static_cast<std::size_t>(phase)] = interruption.questionsOf(phase);
        return result;
    };

    auto const whole = allocateOnce(std::nullopt);
    REQUIRE(whole.outcome.has_value());
    constexpr auto Promptly = std::chrono::milliseconds { 100 };
    for (auto const phase: { AllocationPhase::Placement,
                             AllocationPhase::GapMoves,
                             AllocationPhase::Sequentialization,
                             AllocationPhase::Rewrite })
    {
        auto const asked = whole.questions[static_cast<std::size_t>(phase)];
        INFO("phase " << static_cast<int>(phase) << ", which asks " << asked << " questions");
        REQUIRE(asked > 0);
        auto const cancelled = allocateOnce(std::pair { phase, (asked + 1) / 2 });
        REQUIRE_FALSE(cancelled.outcome.has_value());
        CHECK(cancelled.outcome.error().code == CompileErrorCode::Cancelled);
        REQUIRE(cancelled.returned.has_value());
        auto const ms = [](std::chrono::nanoseconds duration) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
        };
        INFO("returned " << ms(*cancelled.returned) << " ms after, of which " << ms(cancelled.released)
                         << " ms releasing upstream");
        CHECK(*cancelled.returned - cancelled.released <= Promptly);
        std::println(
            "cancelled halfway through phase {}: returned {} ms after, of which {} ms releasing upstream",
            static_cast<int>(phase),
            ms(*cancelled.returned),
            ms(cancelled.released));
    }
}

namespace
{

/// Hostile.specFunctionsStayWithinTheirReservation's checks, for @p architecture's columns.
void checkSpecFunctions(Architecture architecture)
{
    // Every function of every committed spec binary the compiler compiles: what it allocates from its
    // reservation on stays within the bound it reserved, besides the artifact built so far (the Decision's
    // "one function's temporaries plus the artifact"): the code buffer, which doubles, may hold twice the
    // code built through the function at the moment it grows.
    auto const config = hostileConfigFor(architecture, ExecutionMode::Production, {});
    auto binaries = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator {
             std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "spec" })
    {
        if (entry.is_regular_file() && entry.path().extension() == ".wasm")
            binaries.push_back(entry.path());
    }
    std::ranges::sort(binaries);
    auto functions = std::size_t { 0 };
    auto worstPerUnit = uint64_t { 0 };
    auto worstTemporaries = uint64_t { 0 };
    auto worstPastWeights = uint64_t { 0 };
    auto worstCodePerUnit = uint64_t { 0 };
    for (auto const& path: binaries)
    {
        auto const bytes = core::platform::NativeFileSystem::instance().readFile(path);
        REQUIRE(bytes.has_value());
        auto const loaded = ValidatedModule::load(std::as_bytes(std::span { *bytes }),
                                                  isoline::FeatureSet::all(),
                                                  isoline::binary::DecodeLimits {});
        if (!loaded)
            continue;
        auto arena = MeasuringArena { LargeBudget, AllocationTracking::EachAllocation };
        auto const compiled = compileOn(**loaded, config, arena, CompileCancellation {});
        if (!compiled)
            continue;
        auto const& offsets = compiled->functionOffsets;
        auto const windows = arena.windows();
        REQUIRE(windows.size() == offsets.size());
        for (auto const [function, window]: core::views::enumerate(windows))
        {
            auto const next = static_cast<std::size_t>(function) + 1;
            auto const allocated = window.peak - window.baseline;
            // What the artifact's containers took: measured where the next window closes this one; for the
            // last, at most a doubling of everything the module held when it opened and of the code it adds
            // (the trampoline and the adapters too).
            auto const codeAdded = compiled->code.size() - offsets[static_cast<std::size_t>(function)];
            auto const artifact = next < windows.size() ? window.kept : 2 * (window.baseline + codeAdded);
            INFO(path.string() << ": function " << function << ", reservation " << window.reservation
                               << ", allocated " << allocated << ", artifact " << artifact);
            CHECK(allocated <= window.reservation + artifact);
            auto const& source = (*loaded)->module().code[static_cast<std::size_t>(function)];
            auto const temporaries = allocated > artifact ? allocated - artifact : 0;
            auto const overhead =
                isoline::compiler::CompileFunctionOverheadBytes[std::to_underlying(architecture)];
            if (next < windows.size() && temporaries > overhead)
                worstPerUnit = std::max(worstPerUnit,
                                        (temporaries - overhead)
                                            / std::max(isoline::binary::bodyUnits(source), uint64_t { 1 }));
            worstTemporaries = std::max(worstTemporaries, next < windows.size() ? temporaries : 0);
            // Its code per body unit (functions but the module's last, whose code the adapters follow): what
            // the per-architecture artifact expansion is measured by.
            if (next < windows.size())
                worstCodePerUnit =
                    std::max(worstCodePerUnit,
                             (offsets[next] - offsets[static_cast<std::size_t>(function)])
                                 / std::max(isoline::binary::bodyUnits(source), uint64_t { 1 }));
            // What it took past its units' weights: the overhead's measure (docs/compiler.md).
            auto const weights = window.reservation - overhead;
            if (next < windows.size() && temporaries > weights)
                worstPastWeights = std::max(worstPastWeights, temporaries - weights);
            ++functions;
        }
    }
    std::println(
        "{}: {} functions; the most any took per body unit past the overhead: {} bytes; the most "
        "temporaries of any: {}; the most past its units' weights: {}; the most code per body unit: {}",
        isoline::compiler::CompileArchitectureNames[std::to_underlying(architecture)],
        functions,
        worstPerUnit,
        worstTemporaries,
        worstPastWeights,
        worstCodePerUnit);
    CHECK(functions > 5'000);
}

} // namespace

TEST_CASE("Hostile.specFunctionsStayWithinTheirReservation", "[.hostile]")
{
    checkSpecFunctions(P5Architecture);
}

TEST_CASE("Arm64Hostile.specFunctionsStayWithinTheirReservation", "[.hostile]")
{
    // The same for arm64, whose overhead column is measured here as x86-64's is.
    checkSpecFunctions(Architecture::Arm64);
}

TEST_CASE("Hostile.compileTimeOf16MiBModule", "[.perf]")
{
    // Spec §10: the pinned 16 MiB smith module (scripts/make-compile-time-module.py) compiles in under 10 s
    // on a release build. docs/compiler.md records the time and the arena's peak this prints.
    auto const path =
        std::filesystem::path { ISOLINE_SOURCE_DIR } / "out" / "corpus" / "compile-time" / "smith-16mib.wasm";
    // Never skipped: a perf run that cannot measure fails (ctest's compile-time-module fixture makes it).
    if (!std::filesystem::is_regular_file(path))
        FAIL(std::format("no module at {}: run scripts/make-compile-time-module.py", path.string()));
    auto const bytes = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(bytes.has_value());
    REQUIRE(bytes->size() >= std::size_t { 16 } << 20);
    auto limits = isoline::binary::DecodeLimits {};
    auto const loaded =
        ValidatedModule::load(std::as_bytes(std::span { *bytes }), isoline::FeatureSet::all(), limits);
    REQUIRE(loaded.has_value());
    auto const budget = isoline::api::LoadLimits {}.maxCompileBytes;
    auto arena = MeasuringArena { budget };
    auto const started = std::chrono::steady_clock::now();
    auto const compiled =
        compileOn(**loaded, hostileConfig(ExecutionMode::Production, {}), arena, CompileCancellation {});
    auto const elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    INFO((compiled ? std::string {} : isoline::compiler::describe(compiled.error())));
    REQUIRE(compiled.has_value());
    std::println("{} bytes, {} functions: compiled in {} ms to {} bytes of code; arena peak {} bytes, "
                 "allocation peak {} bytes",
                 bytes->size(),
                 (*loaded)->module().code.size(),
                 elapsed.count(),
                 compiled->code.size(),
                 arena.peak(),
                 arena.allocationPeak());
    CHECK(elapsed < std::chrono::seconds { 10 });
}

namespace
{

/// The architectures whose compiler lowers exception handling (CompilerFeatureTable's lowered column): the
/// exception shapes compile for each, on every host, and for a target as soon as its row lowers it.
[[nodiscard]] std::vector<Architecture> exceptionArchitectures()
{
    auto architectures = std::vector<Architecture> {};
    for (auto const& row: isoline::compiler::machine::ArchitectureTable)
        if (isoline::compiler::moduleFeatures(row.architecture).has(isoline::Feature::ExceptionHandling))
            architectures.push_back(row.architecture);
    return architectures;
}

/// The name of @p architecture, for a message.
[[nodiscard]] std::string_view nameOf(Architecture architecture) noexcept
{
    return isoline::compiler::CompileArchitectureNames[std::to_underlying(architecture)];
}

/// 1'000 try_tables nested, each of three catch clauses (a catch of the tag, a catch_all, the tag again, each
/// to the label around it), around 10'000 calls of an empty function: every call carries all 3'000 clauses as
/// exception edges, 3 × 10⁷ of them, the product of a body linear in both.
[[nodiscard]] std::shared_ptr<ValidatedModule const> callsInDeepHandlers()
{
    constexpr auto Handlers = std::size_t { 1'000 };
    constexpr auto Calls = std::size_t { 10'000 };
    // try_table (block type empty), 3 clauses: catch 0 0, catch_all 0, catch 0 0
    auto body = repeated({ 0x1F, 0x40, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00 }, Handlers);
    append(body, repeated({ 0x10, 0x00 }, Calls)); // call 0
    body.insert(body.end(), Handlers, 0x0B);
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).tag(0).function(0, {}, {}).function(0, {}, std::move(body));
    return validated(builder);
}

/// 50'000 exnref locals, each set from the parameter (so none is a constant null, which counts as opaque),
/// then 1'000 calls of an empty function: every call's safepoint lists every local as a root, dead or not
/// (P5b Decision D16), 5 × 10⁷ stack-map slots.
[[nodiscard]] std::shared_ptr<ValidatedModule const> exnrefLocalsAcrossCalls()
{
    constexpr auto Locals = uint32_t { 50'000 };
    constexpr auto Calls = std::size_t { 1'000 };
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    auto body = Bytes {};
    for (auto const local: std::views::iota(uint32_t { 1 }, Locals + 1))
    {
        append(body, localGet(0));
        append(body, localSet(local));
    }
    append(body, repeated({ 0x10, 0x00 }, Calls)); // call 0
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = { isoline::binary::ExnRef }, .results = {} })
        .function(0, {}, {})
        .function(1, std::vector(Locals, isoline::binary::ExnRef), std::move(body));
    return validated(builder);
}

/// An exception shape's cap: the refusal it is bounded by, the cap's value it is checked under (the
/// default's, or lower where another cap would trip first), and how far one safepoint may take it past the
/// cap.
struct ExceptionCap
{
    CompileErrorCode refusal;                                   ///< The named refusal (P5b Decision D22).
    void (*lower)(isoline::compiler::CompileLimits&);           ///< Sets the cap the shape is checked under.
    uint64_t (*limit)(isoline::compiler::CompileLimits const&); ///< The cap's value.
    uint64_t perSafepoint; ///< The most one safepoint of the shape adds: what the refusal may overshoot by.
};

/// What an exception shape's compiles must end in, in each mode, for each architecture that lowers exception
/// handling. Under the defaults (CompileLimits {}, LoadLimits::maxCompileBytes) it is refused within the
/// budget: by its cap, or BudgetExceeded where the work up to the cap does not fit the budget (at the
/// first reservation or allocation past it, never past the budget). On a budget no shape reaches, under its
/// cap, it is refused by that cap at the safepoint that passes it, before any more of the shape's work is
/// done: the cap, not the arena, bounds it. Nothing is left charged. Run capped (tests/CMakeLists.txt).
void checkExceptionShape(std::shared_ptr<ValidatedModule const> const& module, ExceptionCap const& cap)
{
    auto const architectures = exceptionArchitectures();
    REQUIRE_FALSE(architectures.empty());
    auto const defaultBudget = isoline::api::LoadLimits {}.maxCompileBytes;
    auto const& function = module->module().code.back();
    for (auto const architecture: architectures)
        for (auto const& [suffix, mode]: ShapeModes)
        {
            INFO(nameOf(architecture) << ", " << suffix);
            {
                auto arena = MeasuringArena { defaultBudget };
                auto const compiled = compileOn(
                    *module, hostileConfigFor(architecture, mode, {}), arena, CompileCancellation {});
                INFO("under the defaults: " << describe(compiled, arena, *module, function, architecture));
                std::println("{} ({}), under the defaults: {}; arena peak {} bytes, allocation peak {} bytes",
                             nameOf(architecture),
                             suffix,
                             compiled ? std::format("{} bytes of code", compiled->code.size())
                                      : isoline::compiler::describe(compiled.error()),
                             arena.peak(),
                             arena.allocationPeak());
                REQUIRE_FALSE(compiled.has_value());
                CHECK((compiled.error().code == cap.refusal
                       || compiled.error().code == CompileErrorCode::BudgetExceeded));
                CHECK(compiled.error().function == 1);
                CHECK(arena.peak() <= defaultBudget);
                CHECK(arena.allocationPeak() <= defaultBudget);
                CHECK(arena.charged() == 0);
            }
            auto config = uncapped(hostileConfigFor(architecture, mode, {}));
            cap.lower(config.limits);
            auto const limit = cap.limit(config.limits);
            auto arena = MeasuringArena { LargeBudget };
            auto const compiled = compileOn(*module, config, arena, CompileCancellation {});
            INFO(describe(compiled, arena, *module, function, architecture));
            std::println("{} ({}), at a cap of {}: {}; allocation peak {} bytes",
                         nameOf(architecture),
                         suffix,
                         limit,
                         compiled ? std::format("{} bytes of code", compiled->code.size())
                                  : isoline::compiler::describe(compiled.error()),
                         arena.allocationPeak());
            REQUIRE_FALSE(compiled.has_value());
            CHECK(compiled.error().code == cap.refusal);
            CHECK(compiled.error().function == 1);
            CHECK(compiled.error().limit == limit);
            CHECK(compiled.error().requested > limit);
            CHECK(compiled.error().requested <= limit + cap.perSafepoint);
            CHECK(arena.charged() == 0);
        }
}

} // namespace

TEST_CASE("Hostile.tenThousandCallsInDeepHandlers", "[.hostile]")
{
    // 3 × 10⁷ exception edges from 10'000 calls inside 1'000 nested handlers of 3 clauses: within the budget,
    // or refused TooManyExceptionEdges at the call whose 3'000 edges pass CompileLimits::maxExceptionEdges.
    // Checked under a cap of 500'000: each edge's landing pad is IR instructions of its own, so under the
    // default cap of 4'000'000 the shape meets maxFunctionInstructions (4'000'000) first.
    checkExceptionShape(
        callsInDeepHandlers(),
        ExceptionCap {
            .refusal = CompileErrorCode::TooManyExceptionEdges,
            .lower = [](isoline::compiler::CompileLimits& limits) { limits.maxExceptionEdges = 500'000; },
            .limit = [](isoline::compiler::CompileLimits const& limits) { return limits.maxExceptionEdges; },
            .perSafepoint = 3'000 });
}

TEST_CASE("Hostile.fiftyThousandExnrefLocalsAcrossCalls", "[.hostile]")
{
    // 5 × 10⁷ stack-map slots from 50'000 exnref locals (and the parameter) across 1'000 calls: within the
    // budget, or refused TooManyStackMapSlots at the call whose 50'001 roots pass
    // CompileLimits::maxStackMapSlots (16'000'000), as translation lists them.
    checkExceptionShape(
        exnrefLocalsAcrossCalls(),
        ExceptionCap {
            .refusal = CompileErrorCode::TooManyStackMapSlots,
            .lower = [](isoline::compiler::CompileLimits& /*limits*/) {},
            .limit = [](isoline::compiler::CompileLimits const& limits) { return limits.maxStackMapSlots; },
            .perSafepoint = 50'001 });
}

namespace
{

/// The architectures whose compiler lowers SIMD (CompilerFeatureTable's lowered column): the SIMD shapes
/// compile for each, on every host, and for a target as soon as its row lowers it (x86-64 with P5b Tasks 21
/// to 23d).
[[nodiscard]] std::vector<Architecture> simdArchitectures()
{
    auto architectures = std::vector<Architecture> {};
    for (auto const& row: isoline::compiler::machine::ArchitectureTable)
        if (isoline::compiler::moduleFeatures(row.architecture).has(isoline::Feature::Simd))
            architectures.push_back(row.architecture);
    return architectures;
}

/// Whether this host runs compiled SIMD code: it runs compiled code, and its target lowers SIMD.
[[nodiscard]] bool hostRunsSimd()
{
    return isoline::execution::testing::hostRunsCompiledCode() && isoline::HostArchitecture.has_value()
           && isoline::compiler::moduleFeatures(*isoline::HostArchitecture).has(isoline::Feature::Simd);
}

/// Compiles @p module for each SIMD architecture in each mode, on every host, under the default
/// LoadLimits::maxCompileBytes and CompileLimits: it compiles, and each function allocates no more than it
/// reserved.
void requireSimdCompilesUnderTheDefaultBudget(ValidatedModule const& module)
{
    auto const architectures = simdArchitectures();
    REQUIRE_FALSE(architectures.empty());
    auto const budget = isoline::api::LoadLimits {}.maxCompileBytes;
    for (auto const architecture: architectures)
        for (auto const& [suffix, mode]: ShapeModes)
        {
            auto arena = MeasuringArena { budget };
            auto const compiled =
                compileOn(module, hostileConfigFor(architecture, mode, {}), arena, CompileCancellation {});
            INFO(nameOf(architecture) << " (" << suffix << "): "
                                      << (compiled ? std::format("{} bytes of code", compiled->code.size())
                                                   : isoline::compiler::describe(compiled.error())));
            std::println("{} ({}): {}; arena peak {} bytes",
                         nameOf(architecture),
                         suffix,
                         compiled ? std::format("{} bytes of code", compiled->code.size())
                                  : isoline::compiler::describe(compiled.error()),
                         arena.peak());
            REQUIRE(compiled.has_value());
            CHECK(arena.peak() <= budget);
            for (auto const& window: arena.windows())
                CHECK(window.peak - window.baseline <= window.reservation);
            CHECK(arena.charged() == 0);
        }
}

/// The SIMD opcode @p opcode (the 0xFD prefix and its LEB128 number).
[[nodiscard]] Bytes simd(uint32_t opcode)
{
    return isoline::binary::testing::code({ { 0xFD }, isoline::binary::testing::encodeU32(opcode) });
}

constexpr auto V128Const = uint32_t { 12 };
constexpr auto I32x4Splat = uint32_t { 17 };
constexpr auto I32x4ExtractLane = uint32_t { 27 };
constexpr auto I32x4Add = uint32_t { 174 };
constexpr auto I8x16Shuffle = uint32_t { 13 };

/// How many v128 locals fiftyThousandVectorLocals() declares: the most a function declares
/// (DecodeLimits::maxLocals).
constexpr auto VectorLocals = uint32_t { 50'000 };

/// 50'000 v128 locals, each set from the vector parameter, all live across a loop that calls an empty
/// function and swaps two of them n times, then summed by i32x4.add, and the sum's four lanes added: as
/// fiftyThousandReferenceLocals(), three plain body units a local, which the default budget holds. (Each
/// local's own i32x4.extract_lane would reserve a vector sequence's weight a local, past the budget.)
/// Function 0 is the callee, 1 the hostile one (v128, countdown n > 0) -> i32, 2 exported "run": countdown ->
/// function 1 of (n, n + 1, n + 2, n + 3).
[[nodiscard]] std::shared_ptr<ValidatedModule const> fiftyThousandVectorLocals()
{
    constexpr auto First = uint32_t { 2 }; // past the parameters
    using isoline::binary::testing::code;
    using isoline::binary::testing::encodeU32;
    using isoline::binary::testing::i32Const;
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    auto const localTee = [](uint32_t index) {
        return code({ { 0x22 }, encodeU32(index) });
    };
    auto body = localGet(0);
    for (auto const local: std::views::iota(First, First + VectorLocals))
        append(body, localTee(local));
    append(body, { 0x1A, 0x03, 0x40, 0x10, 0x00 }); // drop, loop, call 0
    append(body, code({ localGet(First), localGet(First + 1), localSet(First), localSet(First + 1) }));
    append(body, code({ localGet(1), i32Const(1), { 0x6B }, localTee(1), { 0x0D, 0x00, 0x0B } }));
    append(body, localGet(First));
    for (auto const local: std::views::iota(First + 1, First + VectorLocals))
        append(body, code({ localGet(local), simd(I32x4Add) }));
    append(body, code({ localSet(First), localGet(First), simd(I32x4ExtractLane), { 0x00 } }));
    for (auto const lane: { uint8_t { 1 }, uint8_t { 2 }, uint8_t { 3 } })
        append(body, code({ localGet(First), simd(I32x4ExtractLane), { lane, 0x6A } }));
    // v128.const i32x4 0 1 2 3, i32x4.splat n, i32x4.add, n, call 1
    auto run = simd(V128Const);
    for (auto const lane: { 0U, 1U, 2U, 3U })
        append(run, { static_cast<uint8_t>(lane), 0x00, 0x00, 0x00 });
    append(run, code({ localGet(0), simd(I32x4Splat), simd(I32x4Add), localGet(0), { 0x10, 0x01 } }));
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = { isoline::binary::V128, I32 }, .results = { I32 } })
        .type(FuncType { .params = { I32 }, .results = { I32 } })
        .function(0, {}, {})
        .function(1, std::vector(VectorLocals, isoline::binary::V128), std::move(body))
        .function(2, {}, std::move(run))
        .exportFunction("run", 2);
    return validated(builder);
}

/// What fiftyThousandVectorLocals()' "run" returns for @p countdown: every lane of every local, n + 0 to
/// n + 3, summed (modulo 2³²); the swap of two locals of one value changes nothing.
[[nodiscard]] constexpr uint32_t vectorLocalsSum(uint32_t countdown) noexcept
{
    auto sum = uint32_t { 0 };
    for ([[maybe_unused]] auto const local: std::views::iota(uint32_t { 0 }, VectorLocals))
        for (auto const lane: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
            sum += countdown + lane;
    return sum;
}

/// How many distinct i8x16.shuffle immediates manyDistinctShuffles() chains in one function.
constexpr auto DistinctShuffles = uint32_t { 32'768 };

/// The @p index-th distinct shuffle immediate: its first four lanes are @p index's base-32 digits, so no two
/// are alike, and the rest a pseudo-random choice of the 32 lanes, each from one source or the other.
[[nodiscard]] constexpr std::array<uint8_t, 16> shuffleImmediate(uint32_t index) noexcept
{
    auto lanes = std::array<uint8_t, 16> {};
    auto state = (uint64_t { index } * 0x9E37'79B9'7F4A'7C15U) | 1U;
    for (auto const lane: std::views::iota(std::size_t { 0 }, lanes.size()))
    {
        state = (state * 6'364'136'223'846'793'005U) + 1'442'695'040'888'963'407U;
        lanes[lane] = lane < 4 ? static_cast<uint8_t>((index >> (5 * lane)) & 31U)
                               : static_cast<uint8_t>((state >> 59U) & 31U);
    }
    return lanes;
}

/// One function (param v128 v128) (result v128) of DistinctShuffles distinct shuffles: each of the
/// accumulator, the first parameter, and the second, exported "shuffle".
[[nodiscard]] std::shared_ptr<ValidatedModule const> manyDistinctShuffles()
{
    using isoline::binary::testing::localGet;
    auto body = localGet(0);
    for (auto const index: std::views::iota(uint32_t { 0 }, DistinctShuffles))
    {
        append(body, localGet(1));
        append(body, simd(I8x16Shuffle));
        auto const lanes = shuffleImmediate(index);
        body.insert(body.end(), lanes.begin(), lanes.end());
    }
    auto builder = ModuleBuilder {};
    builder
        .type(FuncType { .params = { isoline::binary::V128, isoline::binary::V128 },
                         .results = { isoline::binary::V128 } })
        .function(0, {}, std::move(body))
        .exportFunction("shuffle", 0);
    return validated(builder);
}

/// What manyDistinctShuffles()' "shuffle" returns for @p first and @p second, computed lane by lane.
[[nodiscard]] isoline::runtime::V128 distinctShufflesOf(isoline::runtime::V128 first,
                                                        isoline::runtime::V128 second) noexcept
{
    auto const bytesOf = [](isoline::runtime::V128 value) {
        auto bytes = std::array<uint8_t, 16> {};
        for (auto const lane: std::views::iota(std::size_t { 0 }, bytes.size()))
            bytes[lane] = static_cast<uint8_t>(value.lanes[lane / 8] >> (8 * (lane % 8)));
        return bytes;
    };
    auto accumulator = bytesOf(first);
    auto const other = bytesOf(second);
    for (auto const index: std::views::iota(uint32_t { 0 }, DistinctShuffles))
    {
        auto const lanes = shuffleImmediate(index);
        auto next = std::array<uint8_t, 16> {};
        for (auto const lane: std::views::iota(std::size_t { 0 }, next.size()))
            next[lane] = lanes[lane] < 16 ? accumulator[lanes[lane]] : other[lanes[lane] - 16U];
        accumulator = next;
    }
    auto result = isoline::runtime::V128 {};
    for (auto const lane: std::views::iota(std::size_t { 0 }, accumulator.size()))
        result.lanes[lane / 8] |= uint64_t { accumulator[lane] } << (8 * (lane % 8));
    return result;
}

/// Whether manyDistinctShuffles() fits the default compile budget at a tier.
enum class ShuffleBudget : uint8_t
{
    Exceeded, ///< Its reservation exceeds the budget: refused with BudgetExceeded before any of its work.
    Fits,     ///< It compiles within the budget, the artifact cap and its reservation.
};

/// One tier manyDistinctShuffles() is compiled at: an architecture, its CPU features, and what the budget
/// makes of it.
struct DistinctShuffleTier
{
    std::string_view name;                            ///< The tier, as a failure names it.
    Architecture architecture;                        ///< What it is compiled for.
    isoline::compiler::machine::CpuFeatures features; ///< The target's CPU features.
    ShuffleBudget budget;                             ///< What the default budget makes of it.
};

/// The tiers manyDistinctShuffles() is compiled at: every distinct lowering of its general shuffle. x86-64's
/// SSE2 fallback builds each word of the result with two pextrw and a pinsrw (StepRows.def's ShuffleWords),
/// up to 64 instructions a shuffle, which reserve 33'737 bytes each (CompileWeights' vector shuffle): 32'768
/// of them reserve 1.1 GB, past the 256 MiB budget. With SSSE3 a shuffle is two pshufb and a por (3'354
/// bytes, CompileWeightsWithFeature), with AVX2 their VEX forms, and on arm64 one tbl of two registers (486).
constexpr auto DistinctShuffleTiers = std::to_array<DistinctShuffleTier>({
    { .name = "x86-64 SSE2",
      .architecture = Architecture::X64,
      .features = isoline::compiler::x86_64::SimdTierTable[0].features,
      .budget = ShuffleBudget::Exceeded },
    { .name = "x86-64 SSSE3",
      .architecture = Architecture::X64,
      .features = isoline::compiler::x86_64::SimdTierTable[1].features,
      .budget = ShuffleBudget::Fits },
    { .name = "x86-64 AVX2",
      .architecture = Architecture::X64,
      .features = isoline::compiler::x86_64::SimdTierTable[4].features,
      .budget = ShuffleBudget::Fits },
    { .name = "arm64", .architecture = Architecture::Arm64, .features = {}, .budget = ShuffleBudget::Fits },
});

static_assert(isoline::compiler::x86_64::SimdTierTable[0].name == "SSE2"
                  && isoline::compiler::x86_64::SimdTierTable[1].name == "SSSE3"
                  && isoline::compiler::x86_64::SimdTierTable[4].name == "AVX2",
              "DistinctShuffleTiers names SimdTierTable's rows by index");

} // namespace

TEST_CASE("Hostile.fiftyThousandVectorsLiveAcrossALoop", "[.hostile]")
{
    // The most v128 locals a function declares, each a value of its own, all live across a loop that calls
    // a function (every one spilled, two slots' worth of the frame each, and reloaded): compiled for every
    // target that lowers SIMD in both modes under the default budget, never FrameTooLarge; and run where the
    // host runs compiled SIMD code, every lane read back.
    using isoline::runtime::I32;
    using isoline::runtime::Value;
    auto const module = fiftyThousandVectorLocals();
    requireSimdCompilesUnderTheDefaultBudget(*module);
    if (!hostRunsSimd())
        SKIP("this host runs no compiled SIMD code");
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        // A store whose stack values hold the function's 50'002 locals, its operands besides.
        auto limits = isoline::execution::testing::HarnessLimits;
        limits.maxStackValues = uint64_t { 2 } * (VectorLocals + 100);
        auto instance = isoline::execution::testing::CompiledInstance::create(
            module,
            isoline::execution::testing::hostConfig(mode, {}),
            isoline::execution::testing::InstanceOptions { .limits = limits });
        REQUIRE(instance.has_value());
        for (auto const countdown: { 1U, 2U, 7U, 1'000U })
        {
            CAPTURE(mode, countdown);
            CHECK(invokeOnGrantedStack(**instance,
                                       exportedFunction(**instance, "run"),
                                       std::vector<Value> { I32 { countdown } })
                  == std::vector<Value> { I32 { vectorLocalsSum(countdown) } });
        }
    }
}

TEST_CASE("Hostile.manyDistinctShufflesWithinTheArtifactCap", "[.hostile]")
{
    // 32'768 distinct i8x16.shuffle immediates in one function, each a constant of its own wherever a
    // lowering keeps its mask in a pool, compiled at each tier of DistinctShuffleTiers in both modes under
    // the default caps and budget. Where the general shuffle is a table lookup, it compiles, never
    // ArtifactTooLarge (the function's code and its constants within the cap its body units derive), and each
    // function allocates no more than it reserved; it runs where the host runs the tier, lane by lane as
    // computed here. x86-64 without SSSE3 builds each shuffle word by word (StepRows.def's ShuffleWords), and
    // its reservation (CompileWeights' vector shuffle) exceeds the budget: refused before any of its work,
    // never past its reservation.
    using isoline::compiler::CompileErrorCode;
    using isoline::runtime::V128;
    using isoline::runtime::Value;
    auto const module = manyDistinctShuffles();
    auto const& function = module->module().code.front();
    auto const budget = isoline::api::LoadLimits {}.maxCompileBytes;
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    auto ran = 0U;
    for (auto const& tier: DistinctShuffleTiers)
        for (auto const& [suffix, mode]: ShapeModes)
        {
            auto arena = MeasuringArena { budget };
            auto const compiled = compileOn(*module,
                                            hostileConfigFor(tier.architecture, mode, tier.features),
                                            arena,
                                            CompileCancellation {});
            auto const reservation =
                compileReservationOf(module->module(), function, tier.architecture, tier.features);
            INFO(tier.name << " (" << suffix << "): "
                           << (compiled ? std::format("{} bytes of code", compiled->code.size())
                                        : isoline::compiler::describe(compiled.error()))
                           << "; reservation " << reservation << ", arena peak " << arena.peak());
            CHECK(arena.peak() <= budget);
            CHECK(arena.charged() == 0);
            if (tier.budget == ShuffleBudget::Exceeded)
            {
                REQUIRE_FALSE(compiled.has_value());
                CHECK(compiled.error().code == CompileErrorCode::BudgetExceeded);
                CHECK(compiled.error().requested == reservation);
                continue;
            }
            REQUIRE(compiled.has_value());
            for (auto const& window: arena.windows())
                CHECK(window.peak - window.baseline <= window.reservation);
            if (!isoline::execution::testing::hostRuns(tier.architecture) || !host.containsAll(tier.features))
                continue;
            auto instance = isoline::execution::testing::CompiledInstance::create(
                module, isoline::execution::testing::configFor(tier.architecture, mode, tier.features));
            REQUIRE(instance.has_value());
            for (auto const& [first, second]:
                 { std::pair { V128 { .lanes = { 0x0706'0504'0302'0100U, 0x0F0E'0D0C'0B0A'0908U } },
                               V128 { .lanes = { 0x1716'1514'1312'1110U, 0x1F1E'1D1C'1B1A'1918U } } },
                   std::pair { V128 { .lanes = { 0xDEAD'BEEF'0123'4567U, 0x89AB'CDEF'FEDC'BA98U } },
                               V128 { .lanes = { 0x0U, ~uint64_t { 0 } } } } })
                CHECK((*instance)->invoke(exportedFunction(**instance, "shuffle"),
                                          std::vector<Value> { first, second })
                      == std::vector<Value> { distinctShufflesOf(first, second) });
            ++ran;
        }
    if (ran == 0)
        SKIP("this host runs no tier of the distinct shuffles that compiles");
}

namespace
{

/// How deep deepBitwiseChain() nests its xors.
constexpr auto BitwiseChainDepth = uint32_t { 100'000 };

/// v128.xor's opcode number.
constexpr auto V128Xor = uint32_t { 81 };

/// One function (param v128 v128 v128) (result v128) of a BitwiseChainDepth-deep v128.xor chain: the first
/// parameter xor'd with the second and the third in turn, each xor's result the next one's first operand.
[[nodiscard]] std::shared_ptr<ValidatedModule const> deepBitwiseChain()
{
    using isoline::binary::testing::localGet;
    auto body = localGet(0);
    for (auto const index: std::views::iota(uint32_t { 0 }, BitwiseChainDepth))
    {
        append(body, localGet(1 + (index % 2)));
        append(body, simd(V128Xor));
    }
    auto builder = ModuleBuilder {};
    builder
        .type(FuncType { .params = { isoline::binary::V128, isoline::binary::V128, isoline::binary::V128 },
                         .results = { isoline::binary::V128 } })
        .function(0, {}, std::move(body));
    return validated(builder);
}

} // namespace

TEST_CASE("Hostile.deepBitwiseChainsMatchIteratively")
{
    // A 100'000-deep xor chain at the AVX-512 tier, where every four xors over their three leaves are one
    // vpternlogd (P5b Decision D23): the tree match is iterative and bounded per root, so the chain compiles
    // without recursing (ASan's stack would catch it), in both modes, to less than three quarters of the AVX2
    // tier's code (a vpternlogd of 7 bytes and the copy of its destroyed first leaf, 4, per four vpxor of 4
    // or 5).
    auto const module = deepBitwiseChain();
    auto const tierFeatures = [](std::string_view name) {
        auto const tier = std::ranges::find(
            isoline::compiler::x86_64::SimdTierTable, name, &isoline::compiler::x86_64::SimdTierRow::name);
        REQUIRE(tier != isoline::compiler::x86_64::SimdTierTable.end());
        return tier->features;
    };
    for (auto const& [suffix, mode]: ShapeModes)
    {
        INFO(suffix);
        auto const compiledAt = [&](std::string_view tier) {
            auto arena = MeasuringArena { isoline::api::LoadLimits {}.maxCompileBytes };
            auto const compiled = compileOn(*module,
                                            hostileConfigFor(Architecture::X64, mode, tierFeatures(tier)),
                                            arena,
                                            CompileCancellation {});
            if (!compiled)
                UNSCOPED_INFO(isoline::compiler::describe(compiled.error()));
            REQUIRE(compiled.has_value());
            return compiled->code.size();
        };
        auto const fused = compiledAt("AVX-512");
        auto const unfused = compiledAt("AVX2");
        INFO("AVX-512: " << fused << " bytes, AVX2: " << unfused << " bytes");
        CHECK(fused * 4 < unfused * 3);
    }
}

TEST_CASE("Hostile.compileTimeOfSimdSmithModule", "[.perf]")
{
    // Spec §10 with SIMD (P5b Task 27): the pinned 16 MiB smith module of SIMD and relaxed SIMD
    // (scripts/make-compile-time-module.py --variant simd) compiles in under 10 s on a release build, for
    // every target that lowers SIMD. docs/compiler.md records the time and the arena's peak this prints.
    auto const path = std::filesystem::path { ISOLINE_SOURCE_DIR } / "out" / "corpus" / "compile-time"
                      / "smith-simd-16mib.wasm";
    // Never skipped: a perf run that cannot measure fails (ctest's compile-time-module-simd fixture makes
    // it).
    if (!std::filesystem::is_regular_file(path))
        FAIL(std::format("no module at {}: run scripts/make-compile-time-module.py --variant simd",
                         path.string()));
    auto const bytes = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(bytes.has_value());
    REQUIRE(bytes->size() >= std::size_t { 16 } << 20);
    auto const loaded = ValidatedModule::load(
        std::as_bytes(std::span { *bytes }), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(loaded.has_value());
    auto const architectures = simdArchitectures();
    REQUIRE_FALSE(architectures.empty());
    auto const budget = isoline::api::LoadLimits {}.maxCompileBytes;
    for (auto const architecture: architectures)
    {
        auto arena = MeasuringArena { budget };
        auto const started = std::chrono::steady_clock::now();
        auto const compiled = compileOn(**loaded,
                                        hostileConfigFor(architecture, ExecutionMode::Production, {}),
                                        arena,
                                        CompileCancellation {});
        auto const elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        INFO(nameOf(architecture) << ": "
                                  << (compiled ? std::string {}
                                               : isoline::compiler::describe(compiled.error())));
        REQUIRE(compiled.has_value());
        std::println(
            "{}: {} bytes, {} functions: compiled in {} ms to {} bytes of code; arena peak {} bytes, "
            "allocation peak {} bytes",
            nameOf(architecture),
            bytes->size(),
            (*loaded)->module().code.size(),
            elapsed.count(),
            compiled->code.size(),
            arena.peak(),
            arena.allocationPeak());
        CHECK(elapsed < std::chrono::seconds { 10 });
    }
}
