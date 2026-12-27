// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_get_random_seed.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <print>
#include <random>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/testing/JoiningThread.hpp>
#include <isoline/text/TopLevel.hpp>

// The interrupt latency inside a collection (P20 D7, Task 19 Step 2b; spec §7): an interrupt raised at a
// random point of a collection over a large live heap pauses the collection, and the call returns Interrupted
// within CollectionPollItems units of work, whatever the heap's size. CollectionLatency.interruptP99 measures
// the time from the interrupt to the call's return, on both interpreters and the compiled engine, and holds
// the 99th percentile to 10 ms.
//
// It is wall-clock time, so a Release build measures it, alone on a quiet machine, as
// Wait.interruptLatencyP99 is (the [.perf] tag keeps it out of every other run; isoline_collection_latency is
// its CTest entry, Release builds only). Its size comes from the environment:
// ISOLINE_COLLECTION_LATENCY_LIVE_MIB (the live heap, 32 MiB by default) and
// ISOLINE_COLLECTION_LATENCY_INTERRUPTS (the interrupts per engine, 100 by default). The gate's run is 512
// MiB and 10,000 on the reference machine (docs/garbage-collection.md, "Interrupts inside a collection").

using isoline::api::CallError;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::I32;
using isoline::api::I64;
using isoline::api::Imports;
using isoline::api::Store;
using isoline::api::StoreOptions;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::Value;
using isoline::runtime::PollSite;

namespace
{

using Clock = std::chrono::steady_clock;

/// gc-large-retained-heap's shape (benchmarks/sources/gc/): retain(slots) keeps `slots` pairs of chunks live
/// from a global, a chunk being a struct of a 4 KiB i64 array and a link, the first of a pair linked to the
/// second; churn(count) then allocates `count` arrays of 8 KiB garbage, each read once, and replaces a pair
/// every 2,048th, so that the live heap stays the same and every collection copies all of it.
constexpr auto RetainedHeapText = std::string_view { R"(
(module
  (type $payload (array (mut i64)))
  (type $chunk (struct (field $data (ref $payload)) (field $previous (ref null $chunk))))
  (type $chunks (array (mut (ref null $chunk))))
  (global $retained (mut (ref null $chunks)) (ref.null $chunks))
  (func $chunk (param $value i64) (param $previous (ref null $chunk)) (result (ref $chunk))
    (struct.new $chunk (array.new $payload (local.get $value) (i32.const 512)) (local.get $previous)))
  (func $pair (param $value i64) (result (ref $chunk))
    (call $chunk (local.get $value) (call $chunk (local.get $value) (ref.null $chunk))))
  (func (export "retain") (param $slots i32)
    (local $retained (ref $chunks)) (local $index i32)
    (local.set $retained (array.new_default $chunks (local.get $slots)))
    (global.set $retained (local.get $retained))
    (loop $retain
      (array.set $chunks (local.get $retained) (local.get $index)
        (call $pair (i64.extend_i32_u (local.get $index))))
      (br_if $retain (i32.lt_u (local.tee $index (i32.add (local.get $index) (i32.const 1)))
                               (local.get $slots)))))
  (func (export "churn") (param $count i64) (result i64)
    (local $sum i64) (local $retained (ref $chunks)) (local $seed i32)
    (local.set $retained (ref.as_non_null (global.get $retained)))
    (local.set $seed (i32.const 1))
    (block $done
      (loop $churn
        (br_if $done (i64.eqz (local.get $count)))
        (local.set $count (i64.sub (local.get $count) (i64.const 1)))
        (local.set $sum (i64.add (local.get $sum)
          (array.get $payload (array.new $payload (local.get $count) (i32.const 1024)) (i32.const 7))))
        (if (i64.eqz (i64.and (local.get $count) (i64.const 2047)))
          (then
            (local.set $seed (i32.add (i32.mul (local.get $seed) (i32.const 1103515245)) (i32.const 12345)))
            (array.set $chunks (local.get $retained)
              (i32.rem_u (i32.shr_u (local.get $seed) (i32.const 8)) (array.len (local.get $retained)))
              (call $pair (local.get $sum)))))
        (br $churn)))
    (local.get $sum)))
)" };

/// The bytes one retained pair takes: two chunks, each a struct (header and two references) and its 4 KiB
/// array (a 16-byte header and 512 i64).
constexpr auto PairBytes = uint64_t { 2 } * ((8 + 8 + 8) + (16 + (512 * 8)));

/// The live heap's default size, in MiB: what a run on a development machine takes in seconds.
constexpr auto DefaultLiveMebibytes = uint64_t { 32 };

/// The interrupts per engine by default.
constexpr auto DefaultInterrupts = uint64_t { 100 };

/// The bound spec §7 sets: p99 interrupt-to-return within 10 ms.
constexpr auto InterruptLatencyBound = std::chrono::milliseconds { 10 };

/// How long a round waits for its churn to start a collection, or its call to return, before it fails.
constexpr auto RoundDeadline = std::chrono::seconds { 120 };

/// The missed rounds (an interrupt after its collection ended) tolerated per interrupt measured, before the
/// calibration is taken to be wrong.
constexpr auto MaxMissedPerInterrupt = uint64_t { 4 };

/// The collections the calibration times, to learn how long one takes.
constexpr auto CalibrationCollections = uint64_t { 4 };

/// An engine the latency is measured on.
struct EngineRow
{
    std::string_view name;           ///< How the report names it.
    ExecutionEngine engine;          ///< The engine.
    isoline::FeatureSet features {}; ///< The features it is constructed with: what it runs.
};

/// Both interpreters, the reference interpreter and the interpreter on its best dispatch, and the compiled
/// engine with the subset it compiles (P20b Task 27 repeats Task 19's measurement on it), where the host runs
/// compiled code.
constexpr auto LatencyEngines = std::to_array<EngineRow>({
    { .name = "reference", .engine = ExecutionEngine::Reference, .features = isoline::FeatureSet::wasm3() },
    { .name = "interpreter",
      .engine = ExecutionEngine::Interpreter,
      .features = isoline::FeatureSet::wasm3() },
    { .name = "compiled",
      .engine = ExecutionEngine::Compiled,
      .features = isoline::compiler::compiledFeatures() },
});

/// The configuration of @p row's engine: its engine and features, and the running CPU's features for compiled
/// code, which runs where it compiles.
EngineConfig configOf(EngineRow const& row)
{
    auto config = EngineConfig {};
    config.engine = row.engine;
    config.features = row.features;
    config.cpuFeatures = isoline::execution::HostCpuFeatureProbe {}.features();
    return config;
}

/// Whether this build and host run @p row's engine: the interpreters always, the compiled engine where a
/// backend generates code for the host.
bool runsHere(EngineRow const& row)
{
    return row.engine != ExecutionEngine::Compiled || isoline::execution::hostRunsCompiledCode();
}

/// Whether a poll observer's guest is inside a collection, as far as its polls tell.
enum class CollectionState : uint8_t
{
    Outside, ///< The latest poll was not a collection's.
    Inside,  ///< The latest poll was a collection's (PollSite::Collection).
};

/// Watches a store's polls on the guest's thread: whether it is inside a collection (a collection's poll came
/// last), and, while recording, how long each collection ran, from its first poll to the next poll elsewhere.
/// A collection polls only every CollectionPollItems units, so its first CollectionPollItems units are not
/// seen: a few dozen microseconds of a collection that copies megabytes.
class CollectionWatch final: public isoline::runtime::IPollObserver
{
  public:
    void onPoll(PollSite site) noexcept override
    {
        auto const inside = site == PollSite::Collection;
        auto const was = _state.load(std::memory_order_relaxed);
        if (inside && was == CollectionState::Outside)
        {
            _started = Clock::now();
            _state.store(CollectionState::Inside, std::memory_order_release);
        }
        else if (!inside && was == CollectionState::Inside)
        {
            _state.store(CollectionState::Outside, std::memory_order_release);
            if (_durations.size() < _durations.capacity())
                _durations.push_back(Clock::now() - _started);
        }
    }

    /// Starts over, outside a collection, recording the durations of up to @p collections collections.
    void reset(std::size_t collections)
    {
        _state.store(CollectionState::Outside, std::memory_order_release);
        _durations.clear();
        _durations.reserve(collections);
    }

    /// Whether the guest is inside a collection; any thread may ask.
    [[nodiscard]] CollectionState state() const noexcept { return _state.load(std::memory_order_acquire); }

    /// The durations recorded since reset(), read once the guest's call returned.
    [[nodiscard]] std::span<Clock::duration const> durations() const noexcept { return _durations; }

  private:
    std::atomic<CollectionState> _state { CollectionState::Outside };
    Clock::time_point _started {};
    std::vector<Clock::duration> _durations {};
};

/// The size of one measurement.
struct LatencyShape
{
    uint32_t slots = 0;      ///< The retained pairs: the live heap over PairBytes.
    uint64_t heapBytes = 0;  ///< StoreLimits::maxGcHeapBytes: four times the live heap, as 512 MiB in 2 GiB.
    uint64_t interrupts = 0; ///< The interrupts per engine.
};

/// The shape the environment asks for.
LatencyShape shapeFromEnvironment()
{
    using isoline::execution::testing::numberFromEnvironment;
    auto const liveMebibytes = std::max(
        uint64_t { 1 }, numberFromEnvironment("ISOLINE_COLLECTION_LATENCY_LIVE_MIB", DefaultLiveMebibytes));
    auto const liveBytes = liveMebibytes << 20;
    return LatencyShape {
        .slots = static_cast<uint32_t>(std::max(uint64_t { 1 }, liveBytes / PairBytes)),
        .heapBytes = std::min(4 * liveBytes, isoline::garbagecollection::MaxHeapBytes),
        .interrupts =
            std::max(uint64_t { 1 },
                     numberFromEnvironment("ISOLINE_COLLECTION_LATENCY_INTERRUPTS", DefaultInterrupts)),
    };
}

/// One store of the measured engine, its live heap retained.
class RetainedHeap
{
  public:
    /// A store of @p engine bounded by @p shape, watched by @p watch, with @p module instantiated and its
    /// heap retained.
    RetainedHeap(Engine& engine,
                 isoline::api::Module const& module,
                 LatencyShape const& shape,
                 CollectionWatch& watch):
        _allocator { engine.defaultMemoryAllocator() },
        _store { engine, *_allocator, StoreOptions { .limits = limitsOf(engine, shape), .observer = &watch } }
    {
        auto const instance = _store.instantiate(module, Imports {});
        REQUIRE(instance.has_value());
        auto const retain = instance->function("retain");
        auto const churn = instance->function("churn");
        REQUIRE(retain.has_value());
        REQUIRE(churn.has_value());
        _churn.emplace(*churn);
        auto const args = std::array<Value, 1> { I32 { shape.slots } };
        REQUIRE(_store.call(*retain, args, {}).has_value());
    }

    /// Runs churn(@p count) to its end or its trap.
    /// @return Its sum, or how it ended.
    [[nodiscard]] std::expected<void, CallError> churn(uint64_t count) noexcept
    {
        auto const args = std::array<Value, 1> { I64 { count } };
        auto results = std::array<Value, 1> {};
        return _store.call(*_churn, args, results);
    }

    [[nodiscard]] Store& store() noexcept { return _store; }

  private:
    /// The engine's limits with maxGcHeapBytes of @p shape.
    static isoline::api::StoreLimits limitsOf(Engine const& engine, LatencyShape const& shape)
    {
        auto limits = engine.config().store;
        limits.maxGcHeapBytes = shape.heapBytes;
        return limits;
    }

    std::unique_ptr<isoline::api::IMemoryAllocator> _allocator;
    Store _store;
    std::optional<isoline::api::Function> _churn;
};

/// How long a collection over @p shape's live heap takes on @p engine: the median of CalibrationCollections
/// collections a churn runs uninterrupted.
Clock::duration collectionDuration(Engine& engine,
                                   isoline::api::Module const& module,
                                   LatencyShape const& shape)
{
    auto watch = CollectionWatch {};
    auto heap = RetainedHeap { engine, module, shape, watch };
    watch.reset(CalibrationCollections);
    // A collection comes once about the live heap's bytes are allocated since the one before: a slot's worth
    // per churned array, so slots arrays a collection, and one more for the collections retain() left due.
    REQUIRE(heap.churn((CalibrationCollections + 1) * uint64_t { shape.slots }).has_value());
    auto durations = std::vector<Clock::duration>(watch.durations().begin(), watch.durations().end());
    REQUIRE(durations.size() >= CalibrationCollections / 2);
    std::ranges::sort(durations);
    return durations[durations.size() / 2];
}

/// What one engine measured.
struct Latencies
{
    std::vector<Clock::duration> sorted; ///< Each interrupt's time to the call's return, sorted.
    uint64_t missed = 0;                 ///< Rounds whose interrupt came after the collection ended.
    Clock::duration collection {};       ///< How long a collection takes (collectionDuration()).
};

/// The interrupt-to-return times of @p shape's interrupts on @p engine, each in a store of its own (an
/// interrupt is final), raised a random time into a collection: a time drawn from [0, 0.9 of a collection's
/// duration) after the collection's first poll. A round whose call did not end with its collection paused
/// (the collection ended before the interrupt was seen) is counted as missed and drawn again.
Latencies interruptLatencies(Engine& engine, isoline::api::Module const& module, LatencyShape const& shape)
{
    auto result =
        Latencies { .sorted = {}, .missed = 0, .collection = collectionDuration(engine, module, shape) };
    auto random = std::mt19937_64 { Catch::getSeed() };
    auto delay =
        std::uniform_int_distribution<int64_t> { 0,
                                                 std::max<int64_t>(1, (result.collection.count() * 9) / 10) };
    result.sorted.reserve(shape.interrupts);
    while (result.sorted.size() < shape.interrupts)
    {
        auto watch = CollectionWatch {};
        auto heap = RetainedHeap { engine, module, shape, watch };
        watch.reset(0);
        auto interruptedAt = std::atomic<Clock::time_point> { Clock::time_point {} };
        auto const wait = Clock::duration { delay(random) };
        auto watcher = isoline::testing::JoiningThread { [&] {
            auto const deadline = Clock::now() + RoundDeadline;
            while (watch.state() == CollectionState::Outside && Clock::now() < deadline)
                std::this_thread::yield();
            std::this_thread::sleep_for(wait);
            interruptedAt.store(Clock::now(), std::memory_order_release);
            heap.store().interrupter()->interrupt();
        } };
        auto const ended = heap.churn(UINT64_MAX);
        auto const returnedAt = Clock::now();
        watcher.join();
        REQUIRE_FALSE(ended.has_value());
        REQUIRE(ended.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
        if (!isoline::api::testing::runtimeOf(heap.store()).isCollectionPaused())
        {
            ++result.missed;
            REQUIRE(result.missed <= MaxMissedPerInterrupt * shape.interrupts);
            continue;
        }
        result.sorted.push_back(returnedAt - interruptedAt.load(std::memory_order_acquire));
    }
    std::ranges::sort(result.sorted);
    return result;
}

/// Prints @p latencies' p50, p99 and slowest for @p name, and checks the p99 against the bound.
void checkLatencies(std::string_view name, LatencyShape const& shape, Latencies const& latencies)
{
    auto const& sorted = latencies.sorted;
    auto const at = [&](std::size_t percent) {
        return sorted[(((percent * sorted.size()) + 99) / 100) - 1];
    };
    auto const microseconds = [](Clock::duration duration) {
        return std::chrono::duration<double, std::micro> { duration }.count();
    };
    std::print(
        "CollectionLatency.interruptP99 {}: {} MiB live, {} MiB heap limit, a collection {:.1f} ms; {} "
        "interrupts ({} missed): p50 {:.1f} us, p99 {:.1f} us, max {:.1f} us\n",
        name,
        (uint64_t { shape.slots } * PairBytes) >> 20,
        shape.heapBytes >> 20,
        microseconds(latencies.collection) / 1000.0,
        sorted.size(),
        latencies.missed,
        microseconds(at(50)),
        microseconds(at(99)),
        microseconds(sorted.back()));
    CHECK(at(99) <= InterruptLatencyBound);
}

} // namespace

TEST_CASE("CollectionLatency.interruptP99", "[.perf]")
{
    // D7: a collection that meets an interrupt pauses within CollectionPollItems units, so the interrupt's
    // call returns within 10 ms at the 99th percentile however large the live heap is (spec §7).
    auto const shape = shapeFromEnvironment();
    auto const bytes = isoline::text::compileText(RetainedHeapText, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    for (auto const& row: LatencyEngines)
    {
        if (!runsHere(row))
            continue;
        DYNAMIC_SECTION(row.name)
        {
            auto engine = Engine { configOf(row) };
            auto const module = engine.load(*bytes);
            REQUIRE(module.has_value());
            checkLatencies(row.name, shape, interruptLatencies(engine, *module, shape));
        }
    }
}
