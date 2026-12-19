// SPDX-License-Identifier: Apache-2.0
// Every question a phase of a function's compile asks its cancellation, answered Stop in turn: the phase ends
// Cancelled at whichever of its polls the Stop lands on, and finishes once no answer stops it. A sweep per
// phase (the optimization passes, the IR verifier, selection, allocation, encoding) over shapes that put the
// work, and with it the questions, in each of their walks.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <initializer_list>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::Limits;
using isoline::binary::testing::Bytes;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompileError;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::CompileLimits;
using isoline::compiler::intermediate::DefaultInterruptionInterval;
using isoline::compiler::intermediate::IInterruption;
using isoline::compiler::intermediate::WalkControl;
using isoline::compiler::intermediate::testing::StoppingInterruption;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::CodeLabel;
using isoline::compiler::machine::ModuleLabels;
using isoline::compiler::machine::SelectionContext;
using isoline::compiler::optimization::PassContext;
using isoline::compiler::optimization::PassTable;
using isoline::compiler::optimization::runPasses;
using isoline::compiler::optimization::Verification;
using isoline::compiler::registerallocation::LinearScanAllocator;
using isoline::compiler::translation::testing::ModuleBuilder;
using isoline::compiler::translation::testing::translateOf;
using isoline::compiler::x86_64::testing::descriptionOf;
using isoline::compiler::x86_64::testing::importedFunctionsOf;
using isoline::compiler::x86_64::testing::neverInterrupted;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::runtime::ExecutionMode;

namespace
{

/// How a phase run under a StoppingInterruption ended.
enum class Outcome : uint8_t
{
    Finished,  ///< It ran to its end.
    Cancelled, ///< A Stop ended it.
    Refused,   ///< It failed otherwise: a test or compiler bug.
};

/// @p result's outcome: Cancelled for CompileErrorCode::Cancelled.
template <typename Value>
[[nodiscard]] Outcome outcomeOf(std::expected<Value, CompileError> const& result) noexcept
{
    if (result.has_value())
        return Outcome::Finished;
    return result.error().code == CompileErrorCode::Cancelled ? Outcome::Cancelled : Outcome::Refused;
}

/// The most questions a sweep answers before it gives up on a phase that never finishes.
constexpr auto MaximumQuestions = uint64_t { 4'096 };

/// Every how many questions a sweep stops at: 1, every question, but where the build's flavour makes the
/// full sweep too slow for its bound (src/isoline/CMakeLists.txt's isolineSweepStrideRows, by flavour).
constexpr auto SweepStride = uint64_t { ISOLINE_CANCELLATION_SWEEP_STRIDE };
static_assert(SweepStride >= 1);

/// Runs @p phase under a StoppingInterruption that answers Stop at @p continues questions in, its polls
/// asking every @p interval steps.
/// @return How it ended, and the questions it asked.
[[nodiscard]] std::pair<Outcome, uint64_t> stoppedAt(
    std::function<Outcome(IInterruption const&)> const& phase,
    uint64_t continues,
    uint64_t interval = DefaultInterruptionInterval)
{
    auto const interruption = StoppingInterruption { continues, interval };
    auto const outcome = phase(interruption);
    return { outcome, interruption.questions() };
}

/// Which end of a phase's questions a sweep stops at.
enum class SweptEnd : uint8_t
{
    First, ///< The first ones, from the phase's start.
    Last,  ///< The last ones, before the phase's end: for walks that come last in a long phase.
};

/// The modes the passes and the IR verifier sweep a shape in by default: Deterministic adds the fuel
/// countdown and its walks. The phases after them walk the same machine code in either mode, a countdown
/// being instructions like any other, and sweep Production only.
constexpr auto Modes =
    std::to_array<ExecutionMode>({ ExecutionMode::Production, ExecutionMode::Deterministic });

/// Production alone, for a sweep whose Deterministic walks another sweeps already.
constexpr auto ProductionOnly = std::to_array<ExecutionMode>({ ExecutionMode::Production });

/// The questions a sweep stops at: so many of them, from one end.
struct Swept
{
    SweptEnd end = SweptEnd::First;        ///< Which end.
    uint64_t questions = MaximumQuestions; ///< How many; MaximumQuestions from the first sweeps them all.
    uint64_t stride = SweepStride;         ///< Every how many questions it stops at, from the first.
    /// The steps the phase's polls take between two questions: 1 asks at every step, so that a small shape
    /// puts a question, and with it a Stop, on every poll of its walks.
    uint64_t interval = DefaultInterruptionInterval;
    /// The modes the passes and the IR verifier sweep it in; the phases after them sweep Production only.
    std::span<ExecutionMode const> modes = Modes;
    /// What the shape and the interval are divided by: the shape built at 1/divisor its size, its polls
    /// asking every interval/divisor steps. A walk's steps grow with the shape, so it asks as many questions,
    /// at the same points of its walks, as the shape at full size does at the full interval, and each run
    /// costs 1/divisor as much; walks of a fixed length ask more, never fewer.
    uint32_t divisor = 1;

    /// The steps between two questions at the divisor.
    [[nodiscard]] uint64_t pollInterval() const noexcept { return interval / divisor; }
};

/// Runs @p phase once uncancelled, then once per one of its last questions (@p swept's) answered Stop: each
/// ends Cancelled at that question.
/// @return The questions the uncancelled run asked.
uint64_t sweepLast(std::function<Outcome(IInterruption const&)> const& phase, Swept const& swept)
{
    auto const questions = swept.questions;
    auto const [outcome, asked] = stoppedAt(phase, MaximumQuestions, swept.pollInterval());
    REQUIRE(outcome == Outcome::Finished);
    for (auto const continues: std::views::iota(asked - std::min(asked, questions), asked))
    {
        auto const [stopped, stoppedAsked] = stoppedAt(phase, continues, swept.pollInterval());
        INFO("stopped at question " << continues + 1 << " of " << asked);
        CHECK(stopped == Outcome::Cancelled);
        CHECK(stoppedAsked == continues + 1);
    }
    return asked;
}

/// Runs @p phase once per stride-th question it asks (@p swept's stride, SweepStride by default), the first
/// run's first question answered Stop, the next run's (1 + stride)th, and so on, and once more at the last of
/// @p swept's questions, until a run finishes or the runs reach @p swept's questions: every stopped run ends
/// Cancelled, a finishing run was answered Continue throughout. Once one finishes, its
/// last question is answered Stop too, if the stride passed it over. Its last questions instead, every one,
/// when @p swept says so (sweepLast()).
/// @param phase One run of the phase, asking the interruption it is given.
/// @param swept The questions stopped at; by default all of them.
/// @return The questions the finishing run asked; the questions swept when the sweep ended before it.
uint64_t sweep(std::function<Outcome(IInterruption const&)> const& phase, Swept swept = {})
{
    REQUIRE(swept.interval % swept.divisor == 0);
    if (swept.end == SweptEnd::Last)
        return sweepLast(phase, swept);
    auto const questions = swept.questions;
    auto const stride = swept.stride;
    // The stride's runs, and the last one: a phase that asks fewer questions than the sweep's bound finishes
    // in it, whether the stride reaches its count or not.
    for (auto const continues:
         std::views::iota(uint64_t { 0 }, questions)
             | std::views::filter([&](uint64_t at) { return at % stride == 0 || at + 1 == questions; }))
    {
        auto const [outcome, asked] = stoppedAt(phase, continues, swept.pollInterval());
        INFO("stopped at question " << continues + 1);
        REQUIRE(outcome != Outcome::Refused);
        if (outcome != Outcome::Finished)
            continue;
        CHECK(asked <= continues);
        if (asked != 0 && (asked - 1) % stride != 0)
        {
            auto const [last, lastAsked] = stoppedAt(phase, asked - 1, swept.pollInterval());
            INFO("stopped at its last question, " << asked);
            CHECK(last == Outcome::Cancelled);
            CHECK(lastAsked == asked);
        }
        return asked;
    }
    if (questions == MaximumQuestions)
        FAIL("the phase never finished");
    return questions;
}

/// The phases a sweep stops.
enum class Phase : uint8_t
{
    Optimization, ///< The optimization passes, with their verification and the compaction after them.
    Verification, ///< The IR verifier.
    Selection,    ///< Instruction selection.
    Allocation,   ///< Register allocation, with its machine verifier, layout and liveness.
    Encoding,     ///< The encoder, with its layout and out-of-line paths.
};

/// Every phase.
constexpr auto EveryPhase = std::to_array<Phase>(
    { Phase::Optimization, Phase::Verification, Phase::Selection, Phase::Allocation, Phase::Encoding });

/// A phase a shape is swept through, and the questions its sweep stops at.
struct PhaseSweep
{
    Phase phase;    ///< The phase.
    Swept swept {}; ///< The questions its sweep stops at.
};

/// Every phase, each swept as @p swept.
[[nodiscard]] std::vector<PhaseSweep> everyPhase(Swept swept = {})
{
    auto phases = std::vector<PhaseSweep> {};
    for (auto const phase: EveryPhase)
        phases.push_back({ .phase = phase, .swept = swept });
    return phases;
}

/// What an allocation sweep divides a large shape and its interval by (Swept::divisor). Each of its runs
/// selects the shape again and allocates it up to the Stop: at full size the sweep took 654 s under ASan
/// locally and timed out at 1'200 in CI (2026-12-02); divided by 32, it asks the same questions, in the same
/// walks, in 38 s.
constexpr auto AllocationDivisor = uint32_t { 32 };

/// An allocation sweep of a large shape: @p swept, divided by AllocationDivisor.
[[nodiscard]] PhaseSweep allocationOfALargeShape(Swept swept = {})
{
    swept.divisor = AllocationDivisor;
    return { .phase = Phase::Allocation, .swept = swept };
}

/// Every phase of a large shape: each swept as by default, the passes in Production only, allocation
/// divided (allocationOfALargeShape()). Each of the passes' runs translates and optimizes the shape whole
/// again, so that both modes took a large shape's passes past 160 s under ASan; the countdown's walks they
/// add are swept at every step, in both modes, by "every pass's work".
[[nodiscard]] std::vector<PhaseSweep> everyPhaseOfALargeShape()
{
    auto phases = everyPhase();
    std::ranges::find(phases, Phase::Optimization, &PhaseSweep::phase)->swept.modes = ProductionOnly;
    *std::ranges::find(phases, Phase::Allocation, &PhaseSweep::phase) = allocationOfALargeShape();
    return phases;
}

/// A function's shape, as a module whose function 0 is the one swept, and the phases it is swept through:
/// each run of a sweep compiles the function again up to the phase, so a large shape sweeps only the phases
/// whose walks it is there for, and the allocation of one whose walks come first only its first questions.
struct Shape
{
    std::string_view name; ///< What it is.
    /// Its module, at 1/divisor its size (Swept::divisor); a shape that cannot shrink takes 1 only.
    std::function<ModuleBuilder(uint32_t divisor)> make;
    std::vector<PhaseSweep> phases; ///< The phases it is swept through, each with its questions.
};

/// @p count repetitions of @p piece.
[[nodiscard]] Bytes repeated(Bytes const& piece, uint32_t count)
{
    auto bytes = Bytes {};
    bytes.reserve(piece.size() * count);
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        bytes.insert(bytes.end(), piece.begin(), piece.end());
    return bytes;
}

/// A module of one function of type (i32) -> () with @p locals extra i32 locals and @p body.
[[nodiscard]] ModuleBuilder oneFunction(uint32_t locals, Bytes body)
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} });
    builder.function(0, std::vector(locals, I32), std::move(body));
    return builder;
}

/// @p loops loops, each swapping 8 pairs of 16 live locals before its back-edge.
[[nodiscard]] ModuleBuilder loopsOfSwaps(uint32_t loops)
{
    // Appended byte by byte: Ubuntu's s390x GCC 14 reads an insert of an initializer list here as an 8-byte
    // write into 2 bytes (-Wstringop-overflow).
    auto swaps = Bytes { 0x03, 0x40 };
    auto const append = [&swaps](std::initializer_list<uint8_t> bytes) {
        for (auto const byte: bytes)
            swaps.push_back(byte);
    };
    for (auto const pair: std::views::iota(uint8_t { 0 }, uint8_t { 8 }))
    {
        auto const first = static_cast<uint8_t>(1 + (2 * pair));
        auto const second = static_cast<uint8_t>(first + 1);
        append({ 0x20, first, 0x20, second, 0x21, first, 0x21, second });
    }
    append({ 0x20, 0x00, 0x0D, 0x00, 0x0B });
    return oneFunction(16, repeated(swaps, loops));
}

/// @p values locals, each set from the parameter, then @p calls calls of a function of (i32) -> (i32), each
/// followed by a read of every one of them into the parameter: they live across every call.
[[nodiscard]] ModuleBuilder readsBetweenCalls(uint32_t values, uint32_t calls)
{
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    auto body = Bytes {};
    auto const append = [&](Bytes const& piece) {
        body.insert(body.end(), piece.begin(), piece.end());
    };
    for (auto const local: std::views::iota(uint32_t { 1 }, values + 1))
    {
        // local.get 0, i32.const local, i32.add: a value of its own each
        append({ 0x20, 0x00, 0x41, static_cast<uint8_t>(local), 0x6A });
        append(localSet(local));
    }
    for ([[maybe_unused]] auto const call: std::views::iota(uint32_t { 0 }, calls))
    {
        append({ 0x20, 0x00, 0x10, 0x01, 0x21, 0x00 }); // local.get 0, call 1, local.set 0
        for (auto const local: std::views::iota(uint32_t { 1 }, values + 1))
        {
            append(localGet(0));
            append(localGet(local));
            body.push_back(0x6A); // i32.add
            append(localSet(0));
        }
    }
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} });
    builder.type(FuncType { .params = { I32 }, .results = { I32 } });
    builder.function(0, std::vector(values, I32), std::move(body));
    builder.function(1, {}, { 0x20, 0x00 });
    return builder;
}

/// @p values locals, each set from the parameter before @p ifs ifs in a row and all of them summed after
/// them: each is live into every block of the run, values × blocks live-in entries from a body linear in the
/// two.
[[nodiscard]] ModuleBuilder valuesAcrossIfs(uint32_t values, uint32_t ifs)
{
    using isoline::binary::testing::localGet;
    using isoline::binary::testing::localSet;
    auto body = Bytes {};
    auto const append = [&](Bytes const& piece) {
        body.insert(body.end(), piece.begin(), piece.end());
    };
    for (auto const local: std::views::iota(uint32_t { 1 }, values + 1))
    {
        // local.get 0, i32.const (local % 64), i32.add: a value of its own each
        append({ 0x20, 0x00, 0x41, static_cast<uint8_t>(local % 64), 0x6A });
        append(localSet(local));
    }
    // local.get 0, if, local.get 0, i32.const 1, i32.add, local.set 0, end
    append(repeated({ 0x20, 0x00, 0x04, 0x40, 0x20, 0x00, 0x41, 0x01, 0x6A, 0x21, 0x00, 0x0B }, ifs));
    append(localGet(1));
    for (auto const local: std::views::iota(uint32_t { 2 }, values + 1))
    {
        append(localGet(local));
        body.push_back(0x6A); // i32.add
    }
    append(localSet(0));
    return oneFunction(values, std::move(body));
}

/// @p count at 1/@p divisor, rounded down: a shape's size at the divisor of its sweep (Swept::divisor).
[[nodiscard]] uint32_t divided(uint32_t count, uint32_t divisor)
{
    REQUIRE(count >= divisor);
    return count / divisor;
}

/// The shapes: each puts its work, and so its questions, in other walks of the phases. A walk that counts a
/// unit at a time is stopped in only once it takes an interval (65'536 units) on its own.
[[nodiscard]] std::vector<Shape> shapes()
{
    auto const every = everyPhaseOfALargeShape();
    return {
        // One block of 24'000 additions: the instruction walks.
        { "a long block",
          [](uint32_t divisor) {
              return oneFunction(
                  0, repeated({ 0x20, 0x00, 0x20, 0x00, 0x6A, 0x21, 0x00 }, divided(24'000, divisor)));
          },
          every },
        // One block of 70'000 additions: an interval of instructions in each of the allocator's walks over
        // them, the read of the facts included.
        { "a longer block",
          [](uint32_t divisor) {
              return oneFunction(
                  0, repeated({ 0x20, 0x00, 0x20, 0x00, 0x6A, 0x21, 0x00 }, divided(70'000, divisor)));
          },
          { allocationOfALargeShape() } },
        // 8'000 ifs in a row: blocks and edges.
        { "many ifs",
          [](uint32_t divisor) {
              return oneFunction(
                  0,
                  repeated({ 0x20, 0x00, 0x04, 0x40, 0x20, 0x00, 0x41, 0x01, 0x6A, 0x21, 0x00, 0x0B },
                           divided(8'000, divisor)));
          },
          every },
        // 35'000 loops in a row, each its own back-edge: the walks a block or a loop member at a time (the
        // dominator tree's, the loop nesting's, the layout's; Liveness.stopsAtEveryQuestion has liveness's).
        // They come first in an allocation, whose sweep stops at only its first 40 questions.
        { "many loops",
          [](uint32_t divisor) {
              return oneFunction(
                  0, repeated({ 0x03, 0x40, 0x20, 0x00, 0x0D, 0x00, 0x0B }, divided(35'000, divisor)));
          },
          { allocationOfALargeShape(Swept { .end = SweptEnd::First, .questions = 40 }),
            { .phase = Phase::Encoding } } },
        // One br_table of 65'000 labels to two targets in turn: a switch's targets and its jump table.
        { "a wide br_table",
          [](uint32_t divisor) {
              auto const pairs = divided(32'500, divisor);
              auto body = Bytes { 0x02, 0x40, 0x02, 0x40, 0x20, 0x00, 0x0E }; // br_table of 2 × pairs labels
              auto const count = isoline::binary::testing::encodeU32(2 * pairs);
              body.insert(body.end(), count.begin(), count.end());
              auto const labels = repeated({ 0x00, 0x01 }, pairs);
              body.insert(body.end(), labels.begin(), labels.end());
              body.insert(body.end(), { 0x00, 0x0B, 0x0B });
              return oneFunction(0, std::move(body));
          },
          every },
        // 8'000 calls of a function of (i32) -> (i32): the fixed copies and clobbers around each call.
        { "many calls",
          [](uint32_t divisor) {
              auto builder = ModuleBuilder {};
              builder.type(FuncType { .params = { I32 }, .results = {} });
              builder.type(FuncType { .params = { I32 }, .results = { I32 } });
              builder.function(
                  0, {}, repeated({ 0x20, 0x00, 0x10, 0x01, 0x21, 0x00 }, divided(8'000, divisor)));
              builder.function(1, {}, { 0x20, 0x00 });
              return builder;
          },
          every },
        // 2'000 loops, each swapping 8 pairs of 16 live locals before its back-edge: the edge moves and
        // their parallel moves. The allocator coalesces the moves between one loop and the next (partner
        // hints), so it takes 2'000 for the encoding's to pass a poll interval.
        { "many loops of swaps",
          [](uint32_t divisor) { return loopsOfSwaps(divided(2'000, divisor)); },
          every },
        // 6'000 such loops: their parallel moves' sequentialization, a move at a time, past an interval of
        // its own (96'000 moves), so that a question lands in it whatever the walks before it count. It comes
        // last in an allocation, whose sweep stops at only its last 8 questions.
        { "more loops of swaps",
          [](uint32_t divisor) { return loopsOfSwaps(divided(6'000, divisor)); },
          { allocationOfALargeShape(Swept { .end = SweptEnd::Last, .questions = 8 }) } },
        // 512 values live across 256 ifs: 262'144 live-in entries, each of liveness's walks over them and the
        // gap moves' count of them by block past an interval of its own.
        // Divided, it keeps its values and takes fewer ifs: its entries shrink with the divisor, as its
        // interval does.
        { "values across ifs",
          [](uint32_t divisor) { return valuesAcrossIfs(512, divided(256, divisor)); },
          { allocationOfALargeShape() } },
        // 4 values read after each of 2 calls: those waiting in their slots across the calls are reloaded
        // around each read, the gap moves' refill check of each reload. Its polls ask at every step.
        { "reads between calls",
          [](uint32_t divisor) { return readsBetweenCalls(divided(4, divisor), 2); },
          { { .phase = Phase::Allocation, .swept = Swept { .interval = 1 } } } },
        // 3'000 loads and stores: the memory walks.
        { "memory accesses",
          [](uint32_t divisor) {
              auto builder =
                  oneFunction(0,
                              repeated({ 0x20, 0x00, 0x20, 0x00, 0x28, 0x02, 0x00, 0x36, 0x02, 0x00 },
                                       divided(3'000, divisor)));
              builder.memory(Limits { .min = 1, .max = std::nullopt });
              return builder;
          },
          every },
        // Each pass's work in small, once (its allocation asks some 1'700 questions at every step, within
        // a sweep's bound): a constant sum dropped, a store and a load of its address, an if
        // on the loaded value, a loop counting the parameter down past locals it leaves alone (block
        // parameters every edge passes the same value), an if on a constant. Its polls ask at every step,
        // in every phase, so that every walk is stopped in, whichever unit of it a question lands on.
        { "every pass's work",
          [](uint32_t divisor) {
              auto builder = oneFunction(
                  2,
                  repeated({ 0x41, 0x02, 0x41, 0x03, 0x6A, 0x1A,                     // (2 + 3) dropped
                             0x20, 0x00, 0x20, 0x00, 0x36, 0x02, 0x00,               // i32.store [p] p
                             0x20, 0x00, 0x28, 0x02, 0x00, 0x21, 0x01,               // l1 = i32.load [p]
                             0x20, 0x01, 0x04, 0x40, 0x20, 0x00, 0x41, 0x01, 0x6A,   // if l1: p = p + 1
                             0x21, 0x00, 0x0B,                                       //
                             0x03, 0x40, 0x20, 0x00, 0x41, 0x01, 0x6B, 0x22, 0x00,   // loop: p = p - 1
                             0x0D, 0x00, 0x0B,                                       //   while p
                             0x41, 0x00, 0x04, 0x40, 0x20, 0x02, 0x21, 0x01, 0x0B }, // if 0: l1 = l2
                           divided(1, divisor)));
              builder.memory(Limits { .min = 1, .max = std::nullopt });
              return builder;
          },
          everyPhase(Swept { .interval = 1 }) },
        // 70'000 unsigned divisions: a trap path each, the encoder's out-of-line paths past an interval.
        { "many divisions",
          [](uint32_t divisor) {
              return oneFunction(
                  0, repeated({ 0x20, 0x00, 0x20, 0x00, 0x6E, 0x21, 0x00 }, divided(70'000, divisor)));
          },
          { { .phase = Phase::Encoding } } },
    };
}

/// The shapes of @p phase, each with the questions its sweep of it stops at.
[[nodiscard]] std::vector<std::pair<Shape, Swept>> shapesOf(Phase phase)
{
    auto selected = std::vector<std::pair<Shape, Swept>> {};
    for (auto& shape: shapes())
        if (auto const row = std::ranges::find(shape.phases, phase, &PhaseSweep::phase);
            row != shape.phases.end())
        {
            auto const swept = row->swept;
            selected.emplace_back(std::move(shape), swept);
        }
    return selected;
}

/// The selection options of a shape in @p mode.
[[nodiscard]] SelectionOptions optionsIn(ExecutionMode mode)
{
    auto options = SelectionOptions {};
    options.translation.mode = mode;
    return options;
}

} // namespace

/// What the swept passes' HoistLoopConstants may keep live in a loop: enough that it hoists, so that its own
/// questions are asked and stopped at too.
constexpr auto SweptLoopRegisterBudget = uint32_t { 8 };

TEST_CASE("CompileCancellation.stopsThePassesAtEveryQuestion")
{
    // Each run optimizes the function afresh, from its translation: passes stopped midway leave it half
    // rewritten. In the shape's modes, as the verifier: Deterministic adds the fuel countdown the passes
    // keep.
    for (auto const& [shape, swept]: shapesOf(Phase::Optimization))
        for (auto const mode: swept.modes)
        {
            INFO(shape.name << (mode == ExecutionMode::Deterministic ? ", deterministic" : ", production"));
            auto const options = optionsIn(mode);
            auto const config = CompileConfig { descriptionOf(options), mode, options.spectre };
            auto const questions = sweep(
                [&](IInterruption const& interruption) {
                    auto const translated = translateOf(shape.make(swept.divisor), options.translation);
                    REQUIRE(translated->function.has_value());
                    auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(
                        *translated->module, translated->memory);
                    auto context = PassContext { .module = *translated->module,
                                                 .config = config,
                                                 .interruption = interruption,
                                                 .memory = translated->memory,
                                                 .verification = Verification::AtEnd,
                                                 .codeIndex = 0,
                                                 .memoryMinimumBytes = minimums,
                                                 .loopRegisterBudget = SweptLoopRegisterBudget };
                    return outcomeOf(runPasses(*translated->function, context, PassTable));
                },
                swept);
            CHECK(questions > 0);
        }
}

TEST_CASE("CompileCancellation.stopsTheVerifierAtEveryQuestion")
{
    for (auto const& [shape, swept]: shapesOf(Phase::Verification))
        for (auto const mode: swept.modes)
        {
            INFO(shape.name << (mode == ExecutionMode::Deterministic ? ", deterministic" : ", production"));
            auto const translated = translateOf(shape.make(swept.divisor), optionsIn(mode).translation);
            REQUIRE(translated->function.has_value());
            auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*translated->module,
                                                                                        translated->memory);
            auto const questions = sweep(
                [&](IInterruption const& interruption) {
                    auto const verified = isoline::compiler::intermediate::verify(
                        *translated->function, minimums, interruption);
                    if (!verified)
                        return Outcome::Refused;
                    return *verified == WalkControl::Continue ? Outcome::Finished : Outcome::Cancelled;
                },
                swept);
            CHECK(questions > 0);
        }
}

TEST_CASE("CompileCancellation.stopsSelectionAtEveryQuestion")
{
    for (auto const& [shape, swept]: shapesOf(Phase::Selection))
    {
        INFO(shape.name);
        auto const options = SelectionOptions {};
        auto const translated = translateOf(shape.make(swept.divisor), options.translation);
        REQUIRE(translated->function.has_value());
        auto const target = isoline::compiler::x86_64::X64Target::create(descriptionOf(options));
        REQUIRE(target.has_value());
        auto const config =
            CompileConfig { descriptionOf(options), ExecutionMode::Production, options.spectre };
        auto const questions = sweep(
            [&](IInterruption const& interruption) {
                auto memory = std::pmr::monotonic_buffer_resource {};
                auto const context =
                    SelectionContext { .config = config,
                                       .module = *translated->module,
                                       .codeIndex = 0,
                                       .importedFunctions = importedFunctionsOf(translated->module->module()),
                                       .interruption = interruption,
                                       .memory = memory };
                return outcomeOf(target->select(*translated->function, context));
            },
            swept);
        CHECK(questions > 0);
    }
}

TEST_CASE("CompileCancellation.stopsAllocationAtEveryQuestion")
{
    // Each run allocates the function selected afresh, from its translation: an allocation stopped midway
    // leaves it half-rewritten.
    for (auto const& [shape, swept]: shapesOf(Phase::Allocation))
    {
        INFO(shape.name);
        auto const options = SelectionOptions {};
        auto const translated = translateOf(shape.make(swept.divisor), options.translation);
        REQUIRE(translated->function.has_value());
        auto const target = isoline::compiler::x86_64::X64Target::create(descriptionOf(options));
        REQUIRE(target.has_value());
        auto const config =
            CompileConfig { descriptionOf(options), ExecutionMode::Production, options.spectre };
        auto const allocator = LinearScanAllocator { CompileLimits {} };
        auto const questions = sweep(
            [&](IInterruption const& interruption) {
                auto memory = std::pmr::monotonic_buffer_resource {};
                auto const context =
                    SelectionContext { .config = config,
                                       .module = *translated->module,
                                       .codeIndex = 0,
                                       .importedFunctions = importedFunctionsOf(translated->module->module()),
                                       .interruption = neverInterrupted,
                                       .memory = memory };
                auto selected = target->select(*translated->function, context);
                REQUIRE(selected.has_value());
                auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
                return outcomeOf(allocator.allocate(
                    *selected, *target, translated->module->frameCost(0), interruption, *allocationArena));
            },
            swept);
        CHECK(questions > 0);
    }
}

TEST_CASE("CompileCancellation.stopsEncodingAtEveryQuestion")
{
    for (auto const& [shape, swept]: shapesOf(Phase::Encoding))
    {
        INFO(shape.name);
        auto const selected = selectOf(shape.make(swept.divisor), SelectionOptions {});
        auto& memory = selected->translated->memory;
        auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
        auto const frame =
            LinearScanAllocator { CompileLimits {} }.allocate(*selected->function,
                                                              *selected->target,
                                                              selected->translated->module->frameCost(0),
                                                              neverInterrupted,
                                                              *allocationArena);
        REQUIRE(frame.has_value());
        auto const questions = sweep(
            [&](IInterruption const& interruption) {
                auto buffer = CodeBuffer { memory };
                auto const functions = std::vector<CodeLabel> { buffer.createLabel(), buffer.createLabel() };
                auto const labels = ModuleLabels { .functions = functions, .trapExit = buffer.createLabel() };
                return outcomeOf(
                    selected->target->encode(*selected->function, *frame, labels, buffer, interruption));
            },
            swept);
        CHECK(questions > 0);
    }
}

TEST_CASE("CompileCancellation.sweepsAPhaseOfEveryQuestionCount")
{
    // A phase that asks a given number of questions, a Stop ending it: the sweep finishes it whatever the
    // count below its bound, at a stride of 1 and of 16 (the TSan build's), the counts a stride passes over
    // at the bound's end included (4'081 to 4'095 at 16, which a sweep of the stride's runs alone reported as
    // never finishing), and returns the count.
    for (auto const stride: { uint64_t { 1 }, uint64_t { 16 } })
        for (auto const count:
             { uint64_t { 1 }, uint64_t { 17 }, MaximumQuestions - 15, MaximumQuestions - 1 })
        {
            INFO(count << " questions at a stride of " << stride);
            auto const asked = sweep(
                [&](IInterruption const& interruption) {
                    for ([[maybe_unused]] auto const question: std::views::iota(uint64_t { 0 }, count))
                        if (interruption.control() == WalkControl::Stop)
                            return Outcome::Cancelled;
                    return Outcome::Finished;
                },
                Swept { .stride = stride });
            CHECK(asked == count);
        }
}
