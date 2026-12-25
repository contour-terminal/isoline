// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "Oracle.hpp"
#include "ReentrantGuest.hpp"
#include "ScriptRunner.hpp"
#include "SpecEngine.hpp"
#include "StateTrace.hpp"
#include "WastReader.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::binary::AbstractHeapType;
using isoline::runtime::DebugPosition;
using isoline::runtime::F32;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Store;
using isoline::runtime::V128;
using isoline::runtime::Value;
using isoline::spectest::ComparedStates;
using isoline::spectest::compareStates;
using isoline::spectest::describe;
using isoline::spectest::IStopObserver;
using isoline::spectest::LeadingStops;
using isoline::spectest::NewestFramesRead;
using isoline::spectest::optionsFor;
using isoline::spectest::ReadingBound;
using isoline::spectest::SparseStops;
using isoline::spectest::SpecEngine;
using isoline::spectest::StackReading;
using isoline::spectest::StackSweep;
using isoline::spectest::StateParts;
using isoline::spectest::StateTrace;
using isoline::spectest::StopsPerBlock;
using isoline::spectest::SweptFramesRead;
using isoline::spectest::TracedRun;
using isoline::spectest::TraceFocus;
using isoline::spectest::TraceOptions;
using isoline::spectest::Verdict;
using isoline::spectest::WholeStackFrames;
using isoline::spectest::testing::ReentrantGuest;
using isoline::spectest::testing::reentrantModules;

namespace
{

/// A frame of a guest that never ran.
struct FakeFrame
{
    DebugPosition position;
    std::vector<Value> locals;
    std::vector<Value> operands;
};

/// An invocation in a state a test makes up.
class FakeInvocation final: public isoline::runtime::IDebuggedInvocation
{
  public:
    /// @param frames Its frames, the newest first.
    explicit FakeInvocation(std::vector<FakeFrame> frames): frames { std::move(frames) } {}

    [[nodiscard]] uint32_t frameCount() const noexcept override
    {
        return static_cast<uint32_t>(frames.size());
    }
    [[nodiscard]] DebugPosition position(uint32_t frame) const override { return frames.at(frame).position; }
    [[nodiscard]] std::optional<isoline::runtime::TagAddr> thrownTag() const override { return std::nullopt; }
    void readLocals(uint32_t frame, std::vector<Value>& into) const override
    {
        into = frames.at(frame).locals;
    }
    [[nodiscard]] bool hasOperands(uint32_t frame) const override { return frame < frames.size(); }
    void readOperands(uint32_t frame, std::vector<Value>& into) const override
    {
        into = frames.at(frame).operands;
    }
    void writeLocal(uint32_t frame, uint32_t local, Value const& value) override
    {
        frames.at(frame).locals.at(local) = value;
    }

    std::vector<FakeFrame> frames;
};

/// A store that holds nothing, for states without objects.
struct EmptyStore
{
    isoline::runtime::HeapMemoryAllocator allocator;
    Store store { isoline::runtime::StoreLimits {},
                  isoline::runtime::StoreServices { .allocator = allocator } };
};

/// Two frames with a value of each number type.
[[nodiscard]] std::vector<FakeFrame> twoFrames()
{
    return { FakeFrame { .position = { .instance = 0, .codeIndex = 1, .instruction = 2 },
                         .locals = { I32 { 7 }, F32 { 0x7FC0'0000 } },
                         .operands = { I64 { 9 } } },
             FakeFrame { .position = { .instance = 0, .codeIndex = 0, .instruction = 5 },
                         .locals = { V128 { .lanes = { 1, 2 } } },
                         .operands = {} } };
}

/// The digest of one state.
[[nodiscard]] uint64_t digestOf(std::vector<FakeFrame> frames,
                                uint32_t depth = 2,
                                StateParts parts = StateParts::Values)
{
    auto empty = EmptyStore {};
    auto trace = StateTrace { TraceOptions { .parts = parts } };
    auto const invocation = FakeInvocation { std::move(frames) };
    trace.stopped(empty.store, invocation, depth);
    return trace.blocks().front();
}

/// The digest of a state whose one local is @p reference.
[[nodiscard]] uint64_t digestOfReference(Ref const& reference)
{
    return digestOf({ FakeFrame { .position = {}, .locals = { reference }, .operands = {} } }, 1);
}

/// A guest of @p stops stops whose one local counts them, but for what @p change makes of its state at each.
[[nodiscard]] TracedRun counting(uint64_t stops, std::function<void(uint64_t, FakeFrame&)> change = {})
{
    return [stops, change = std::move(change)](IStopObserver& observer) {
        auto empty = EmptyStore {};
        auto invocation = FakeInvocation { { FakeFrame {} } };
        for (auto const stop: std::views::iota(uint64_t { 0 }, stops))
        {
            auto& frame = invocation.frames.front();
            frame = FakeFrame { .position = { .instance = 0, .codeIndex = 3, .instruction = 4 },
                                .locals = { I64 { stop } },
                                .operands = { I32 { 0xAB } } };
            if (change)
                change(stop, frame);
            observer.stopped(empty.store, invocation, 1);
        }
    };
}

/// Runs @p script on @p engine, every command passing (REQUIRE), told to @p stops.
void runScript(std::string_view script, SpecEngine const& engine, IStopObserver& stops)
{
    auto const commands = isoline::spectest::parseWast(script, isoline::text::TextLimits {});
    REQUIRE(commands.has_value());
    auto oracle = isoline::spectest::Oracle {};
    oracle.commands = commands->size();
    auto output = std::ostringstream {};
    auto observer = isoline::spectest::NoAgentObserver {};
    auto const runner = isoline::spectest::ScriptRunner {
        isoline::spectest::ScriptOptions {
            .features = isoline::FeatureSet::all(), .engine = engine, .stops = &stops },
        output,
        observer
    };
    auto const verdicts = runner.run(*commands, oracle, "script.wast");
    INFO(output.str());
    REQUIRE(std::ranges::all_of(verdicts, [](Verdict verdict) { return verdict == Verdict::Passed; }));
}

/// A guest with every kind of control flow a stop's order can go wrong in, traps, exceptions, a start
/// function, a host function and references, objects among them.
constexpr auto Script = std::string_view { R"((module
  (import "spectest" "print_i32" (func $print (param i32)))
  (type $pair (struct (field (mut i32)) (field (ref null eq))))
  (type $list (array (mut i32)))
  (tag $e (param i32))
  (global $started (mut i32) (i32.const 0))
  (func $start (global.set $started (i32.const 1)))
  (start $start)
  (func $fac (export "fac") (param i64) (result i64)
    (if (result i64) (i64.eqz (local.get 0))
      (then (i64.const 1))
      (else (i64.mul (local.get 0) (call $fac (i64.sub (local.get 0) (i64.const 1)))))))
  (func (export "loop") (param i32) (result i32) (local $sum i32)
    (block $out
      (loop $again
        (br_if $out (i32.eqz (local.get 0)))
        (local.set $sum (i32.add (local.get $sum) (local.get 0)))
        (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
        (br $again)))
    (call $print (local.get $sum))
    (local.get $sum))
  (func $throws (param i32) (throw $e (local.get 0)))
  (func (export "catch") (param i32) (result i32)
    (i32.add (i32.const 100)
      (block $h (result i32)
        (try_table (catch $e $h) (call $throws (local.get 0)))
        (i32.const 0))))
  (func (export "catch_ref") (param i32) (result i32) (local $x exnref)
    (block $h (result i32 exnref)
      (try_table (catch_ref $e $h) (call $throws (local.get 0)))
      (unreachable))
    (local.set $x))
  (func $tail (export "tail") (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (return_call $tail (i32.sub (local.get 0) (i32.const 1))))
      (else (i32.const 42))))
  (func (export "objects") (param i32) (result i32) (local $p (ref null $pair)) (local $l (ref null $list))
    (local.set $l (array.new $list (i32.const 5) (local.get 0)))
    (local.set $p (struct.new $pair (i32.const 7) (ref.i31 (i32.const 3))))
    (drop (struct.new $pair (i32.const 8) (local.get $p)))
    (i32.add (struct.get $pair 0 (local.get $p)) (array.len (local.get $l))))
  (func (export "trap") (param i32) (result i32) (i32.div_u (i32.const 1) (local.get 0)))
)
(assert_return (invoke "fac" (i64.const 5)) (i64.const 120))
(assert_return (invoke "loop" (i32.const 4)) (i32.const 10))
(assert_return (invoke "catch" (i32.const 5)) (i32.const 105))
(assert_return (invoke "catch_ref" (i32.const 6)) (i32.const 6))
(assert_return (invoke "tail" (i32.const 3)) (i32.const 42))
(assert_return (invoke "objects" (i32.const 4)) (i32.const 11))
(assert_trap (invoke "trap" (i32.const 0)) "integer divide by zero")
)" };

/// Debug code of @p dispatch, with the collector @p collector.
[[nodiscard]] SpecEngine debugCodeOf(isoline::interpreter::Dispatch dispatch, std::string_view collector)
{
    return SpecEngine { .row = isoline::api::engines::rowOf(isoline::runtime::ExecutionEngine::Interpreter),
                        .dispatch = dispatch,
                        .debugCode = isoline::runtime::DebugCode::Emitted,
                        .collector = isoline::spectest::collectorNamed(collector)->factory };
}

/// The reference interpreter with the collector @p collector.
[[nodiscard]] SpecEngine referenceWith(std::string_view collector)
{
    return SpecEngine { .collector = isoline::spectest::collectorNamed(collector)->factory };
}

} // namespace

TEST_CASE("StateTrace.tellsStatesApart")
{
    auto const digest = digestOf(twoFrames());
    CHECK(digestOf(twoFrames()) == digest);

    auto const differs = [&](auto const& change) {
        auto frames = twoFrames();
        change(frames);
        return digestOf(std::move(frames)) != digest;
    };
    CHECK(differs([](auto& frames) { frames[0].locals[0] = I32 { 8 }; }));
    CHECK(differs([](auto& frames) { frames[0].locals[0] = I64 { 7 }; }));
    CHECK(differs([](auto& frames) { frames[0].locals[1] = F32 { 0x7FC0'0001 }; }));
    CHECK(differs([](auto& frames) { frames[1].locals[0] = V128 { .lanes = { 1, 3 } }; }));
    CHECK(differs([](auto& frames) { std::swap(frames[0].locals[0], frames[0].locals[1]); }));
    CHECK(differs([](auto& frames) { frames[0].operands[0] = I64 { 10 }; }));
    CHECK(differs([](auto& frames) { frames[0].operands.clear(); }));
    CHECK(differs([](auto& frames) { frames[1].operands.push_back(I32 { 0 }); }));
    // The last local become the first operand.
    CHECK(differs([](auto& frames) {
        frames[0].operands.insert(frames[0].operands.begin(), frames[0].locals.back());
        frames[0].locals.pop_back();
    }));
    CHECK(differs([](auto& frames) { ++frames[0].position.instruction; }));
    CHECK(differs([](auto& frames) { ++frames[1].position.codeIndex; }));
    CHECK(differs([](auto& frames) { ++frames[1].position.instance; }));
    CHECK(differs([](auto& frames) { frames.pop_back(); }));
    CHECK(digestOf(twoFrames(), 3) != digest);
}

TEST_CASE("StateTrace.readsPositionsAloneWhereAsked")
{
    auto changed = twoFrames();
    changed[0].locals[0] = I32 { 8 };
    CHECK(digestOf(changed, 2, StateParts::Positions) == digestOf(twoFrames(), 2, StateParts::Positions));
    ++changed[1].position.instruction;
    CHECK(digestOf(changed, 2, StateParts::Positions) != digestOf(twoFrames(), 2, StateParts::Positions));
}

TEST_CASE("StateTrace.tellsReferencesApart")
{
    auto const reference = [](RefKind kind, AbstractHeapType heap, uint32_t address) {
        return digestOfReference(Ref { .kind = kind, .heap = { .kind = heap }, .address = address });
    };
    auto const digests = std::vector {
        reference(RefKind::Null, AbstractHeapType::NoFunc, 0),
        reference(RefKind::Null, AbstractHeapType::None, 0),
        reference(RefKind::Null, AbstractHeapType::NoExtern, 0),
        reference(RefKind::Func, AbstractHeapType::Func, 0),
        reference(RefKind::Func, AbstractHeapType::Func, 1),
        reference(RefKind::Extern, AbstractHeapType::Extern, 1),
        reference(RefKind::Extern, AbstractHeapType::Any, 1),
        reference(RefKind::I31, AbstractHeapType::Any, 1),
        reference(RefKind::I31, AbstractHeapType::Any, 2),
        // Neither is one of the store's, which a digest says rather than ending the process.
        reference(RefKind::Exn, AbstractHeapType::Exn, 1),
        reference(RefKind::Struct, AbstractHeapType::Any, 8),
    };
    for (auto const index: std::views::iota(std::size_t { 0 }, digests.size()))
        CHECK(std::ranges::count(digests, digests[index]) == 1);
}

TEST_CASE("StateTrace.readsAnObjectByItsTypeNotItsPlace")
{
    // The stress collector moves every object at every safepoint, so its places are others.
    auto copying = StateTrace { TraceOptions {}, TraceFocus { .block = 0 } };
    runScript(Script, referenceWith("copying"), copying);
    auto stress = StateTrace { TraceOptions {}, TraceFocus { .block = 0 } };
    runScript(Script, referenceWith("stress"), stress);
    CHECK(copying.stops() > 100);
    CHECK(std::ranges::equal(copying.digests(), stress.digests()));
}

TEST_CASE("StateTrace.tellsWhatObjectsAndExceptionsAre")
{
    // The digest of the state before a nop, where one local holds what @p make makes and nothing else
    // differs.
    auto const digestWith = [](std::string_view type, std::string_view make) {
        auto const script = std::format(R"((module
            (type $short (array i16)) (type $byte (array i8)) (type $one (struct (field i32))) (type $none (struct))
            (type $two (struct (field i32) (field anyref)))
            (tag $a) (tag $b) (tag $c (param i32))
            (func (export "f") (local $x {}) (local.set $x {}) (nop)))
            (assert_return (invoke "f")))",
                                        type,
                                        make);
        auto trace = StateTrace { TraceOptions {}, TraceFocus { .block = 0 } };
        runScript(script, referenceWith("copying"), trace);
        auto const digests = trace.digests();
        REQUIRE(digests.size() >= 2);
        return digests[digests.size() - 2];
    };
    constexpr auto Object = std::string_view { "anyref" };
    auto const four = digestWith(Object, "(array.new_default $byte (i32.const 4))");
    CHECK(digestWith(Object, "(array.new_default $byte (i32.const 4))") == four);
    CHECK(digestWith(Object, "(array.new_default $byte (i32.const 5))") != four);
    CHECK(digestWith(Object, "(array.new_default $short (i32.const 4))") != four);
    CHECK(digestWith(Object, "(struct.new_default $one)")
          != digestWith(Object, "(struct.new_default $none)"));
    // Of one type and length, but another object.
    auto const holding = [&](std::string const& elements) {
        return digestWith(Object, std::format("(array.new_fixed $byte 20 {})", elements));
    };
    auto const zeros = [](std::size_t count) {
        auto text = std::string {};
        for ([[maybe_unused]] auto const element: std::views::iota(std::size_t { 0 }, count))
            text += "(i32.const 0)";
        return text;
    };
    CHECK(holding(zeros(20)) != holding("(i32.const 1)" + zeros(19)));
    CHECK(holding(zeros(20)) != holding(zeros(19) + "(i32.const 1)"));
    CHECK(digestWith(Object, "(struct.new $one (i32.const 1))")
          != digestWith(Object, "(struct.new $one (i32.const 2))"));
    CHECK(digestWith(Object, "(struct.new $two (i32.const 1) (ref.null none))")
          != digestWith(Object, "(struct.new $two (i32.const 1) (ref.i31 (i32.const 0)))"));
    auto const thrown = [&](std::string_view payload, std::string_view tag) {
        return digestWith("exnref",
                          std::format("(block $h (result exnref) (try_table (catch_all_ref $h) {} (throw {}))"
                                      " (unreachable))",
                                      payload,
                                      tag));
    };
    CHECK(thrown("", "$a") == thrown("", "$a"));
    CHECK(thrown("", "$a") != thrown("", "$b"));
    CHECK(thrown("(i32.const 1)", "$c") == thrown("(i32.const 1)", "$c"));
    CHECK(thrown("(i32.const 1)", "$c") != thrown("(i32.const 2)", "$c"));
}

TEST_CASE("StateTrace.printsWhatAnObjectHolds")
{
    auto const run = [](std::string_view make) {
        return [script = std::format(
                    R"((module (type $l (array (mut i8))) (type $s (struct (field i32) (field anyref)))
                   (func (export "f") (param i32) (local $x anyref) (local.set $x {}) (nop)))
                   (assert_return (invoke "f" (i32.const 5))))",
                    make)](IStopObserver& stops) {
            runScript(script, referenceWith("copying"), stops);
        };
    };
    auto const textAt = [&](std::string_view make, uint64_t stop) {
        auto trace = StateTrace { TraceOptions {}, TraceFocus { .stop = stop } };
        run(make)(trace);
        return trace.text();
    };
    CHECK(textAt("(array.new $l (i32.const 7) (i32.const 3))", 4)
              .contains("length 3 [i32:0x7 i32:0x7 i32:0x7]"));
    CHECK(textAt("(struct.new $s (local.get 0) (ref.null none))", 4).contains("[i32:0x5 ref.null]"));
}

TEST_CASE("StateTrace.reportsTheFirstDifference")
{
    // Far into the second block, and wrong again later.
    constexpr auto Wrong = StopsPerBlock + 77;
    auto const compared = compareStates(counting(3 * StopsPerBlock),
                                        counting(3 * StopsPerBlock,
                                                 [](uint64_t stop, FakeFrame& frame) {
                                                     if (stop == Wrong || stop == Wrong + 5000)
                                                         frame.operands[0] = I32 { 0xCD };
                                                 }),
                                        TraceOptions {});
    REQUIRE_FALSE(compared.has_value());
    CHECK(compared.error().stop == Wrong);
    CHECK(compared.error().expected
          == "depth 1\n"
             "  frame 0: instance 0, function 3 of its code, instruction 4 (no such instance)\n"
             "    locals: i64:0x104d\n"
             "    operands: i32:0xab\n");
    CHECK(compared.error().actual
          == "depth 1\n"
             "  frame 0: instance 0, function 3 of its code, instruction 4 (no such instance)\n"
             "    locals: i64:0x104d\n"
             "    operands: i32:0xcd\n");
}

TEST_CASE("StateTrace.countsWhatItCompared")
{
    CHECK(compareStates(counting(10'000), counting(10'000), TraceOptions {})
          == ComparedStates { .stops = 10'000, .read = 10'000 });
    CHECK(compareStates(counting(0), counting(0), TraceOptions {}) == ComparedStates {});
    // Stops 0, 64, ... 9984.
    CHECK(compareStates(counting(10'000), counting(10'000), TraceOptions { .sample = 64 })
          == ComparedStates { .stops = 10'000, .read = 157, .bound = ReadingBound::Stops });
    // The first thousand, then stops 1000, 1064, ... 9960.
    constexpr auto Mixed = TraceOptions { .sample = 64, .whole = 1000 };
    CHECK(compareStates(counting(10'000), counting(10'000), Mixed)
          == ComparedStates { .stops = 10'000, .read = 1141, .bound = ReadingBound::Stops });
    for (auto const wrong: { uint64_t { 999 }, uint64_t { 1064 }, uint64_t { 9960 } })
    {
        auto const compared = compareStates(counting(10'000),
                                            counting(10'000,
                                                     [&](uint64_t stop, FakeFrame& frame) {
                                                         frame.position.instance = stop == wrong ? 1 : 0;
                                                     }),
                                            Mixed);
        REQUIRE_FALSE(compared.has_value());
        CHECK(compared.error().stop == wrong);
    }
}

TEST_CASE("StateTrace.samplesSoonerWhereAStopHoldsMuch")
{
    // Two values a stop: 500 of them at the first 250 stops, then stops 250, 314, ... 9978.
    constexpr auto ByValues = TraceOptions { .sample = 64, .whole = 1000, .wholeValues = 500 };
    CHECK(compareStates(counting(10'000), counting(10'000), ByValues)
          == ComparedStates { .stops = 10'000, .read = 250 + 153, .bound = ReadingBound::Values });
    CHECK(describe(ByValues, ReadingBound::Values) == "; every 64th after 500 values read");
    CHECK(describe(ByValues, ReadingBound::Stops) == "; every 64th after 1000 stops");
    CHECK(describe(ByValues, ReadingBound::None).empty());
    auto const compared = compareStates(
        counting(10'000),
        counting(10'000,
                 [](uint64_t stop, FakeFrame& frame) { frame.position.instance = stop == 314 ? 1 : 0; }),
        ByValues);
    REQUIRE_FALSE(compared.has_value());
    CHECK(compared.error().stop == 314);
    static_assert(LeadingStops.whole == 1'000'000 && LeadingStops.sample == 64);
}

TEST_CASE("StateTrace.samplesOtherStopsOfAnotherScript")
{
    constexpr auto Fac = optionsFor(SparseStops, "fac");
    static_assert(Fac == optionsFor(SparseStops, "fac") && Fac.offset < Fac.sample);
    CHECK(Fac.offset != optionsFor(SparseStops, "call").offset);
    // The stop it reads past the first ones is its offset's.
    for (auto const& [stop, isFound]:
         { std::pair { 4096U + Fac.offset, true }, std::pair { 4097U + Fac.offset, false } })
    {
        auto const compared = compareStates(
            counting(10'000),
            counting(10'000,
                     [&](uint64_t at, FakeFrame& frame) { frame.position.instance = at == stop ? 1 : 0; }),
            Fac);
        CHECK(compared.has_value() != isFound);
    }
}

TEST_CASE("StateTrace.reportsAGuestThatEndsEarlier")
{
    // Within a block, at a block's end, and by stops a sample leaves out.
    for (auto const& [left, right, sample, stop]: { std::tuple { 100U, 90U, 1U, 90U },
                                                    std::tuple { 4097U, 4096U, 1U, 4096U },
                                                    std::tuple { 0U, 1U, 1U, 0U },
                                                    std::tuple { 100U, 99U, 64U, 99U } })
    {
        CAPTURE(left, right, sample);
        auto const compared =
            compareStates(counting(left), counting(right), TraceOptions { .sample = sample });
        REQUIRE_FALSE(compared.has_value());
        CHECK(compared.error().stop == stop);
        CHECK((left < right ? compared.error().expected : compared.error().actual).contains("ended"));
    }
}

TEST_CASE("StateTrace.reportsADifferenceThatDoesNotOccurAgain")
{
    // A run that is not the same each time is a difference still.
    auto runs = 0;
    auto const compared = compareStates(counting(10),
                                        counting(10,
                                                 [&](uint64_t stop, FakeFrame& frame) {
                                                     if (stop == 5 && ++runs == 1)
                                                         frame.locals.clear();
                                                 }),
                                        TraceOptions {});
    REQUIRE_FALSE(compared.has_value());
    CHECK(compared.error().stop == 0);
    CHECK(compared.error().expected.contains("not again"));
}

TEST_CASE("StateTrace.readsTheInvocationsBelow")
{
    auto empty = EmptyStore {};
    auto const digestOver = [&](std::vector<FakeFrame> outerFrames) {
        auto trace = StateTrace { TraceOptions {}, TraceFocus { .block = 0 } };
        auto const outer = FakeInvocation { std::move(outerFrames) };
        trace.stopped(empty.store, outer, 2);
        {
            // An invocation that ended is not read again.
            auto const ended = FakeInvocation { twoFrames() };
            trace.stopped(empty.store, ended, 4);
            trace.ended(ended);
        }
        auto const nested = FakeInvocation { { FakeFrame {} } };
        trace.stopped(empty.store, nested, 3);
        return trace.digests().back();
    };
    auto changed = twoFrames();
    changed[1].locals[0] = V128 {};
    CHECK(digestOver(twoFrames()) == digestOver(twoFrames()));
    CHECK(digestOver(twoFrames()) != digestOver(changed));
}

TEST_CASE("StateTrace.sweepsADeepStack")
{
    // A stack that grows by a frame every @p stops stops, then stays as it is for one sweep: every frame is
    // read at least once after the stack last grew, or while the sweep passed it.
    for (auto const stops: { 1U, 3U, 50U })
    {
        CAPTURE(stops);
        constexpr auto Deepest = std::size_t { 600 };
        auto sweep = StackSweep {};
        auto swept = std::vector<bool>(Deepest);
        auto const read = [&](std::size_t count) {
            sweep.advance(count);
            auto frames = std::size_t { 0 };
            for (auto const frame: std::views::iota(std::size_t { 0 }, count))
                if (sweep.reads(frame, count))
                {
                    ++frames;
                    if (frame >= NewestFramesRead)
                        swept[count - 1 - frame] = true;
                }
            CHECK(frames <= WholeStackFrames);
            auto visited = std::vector<std::size_t> {};
            sweep.forEach(count, [&](std::size_t frame) { visited.push_back(frame); });
            auto named = std::vector<std::size_t> {};
            for (auto const frame: std::views::iota(std::size_t { 0 }, count))
                if (sweep.reads(frame, count))
                    named.push_back(frame);
            CHECK(visited == named);
            CHECK(sweep.reads(0, count));
            CHECK(sweep.reads(count - 1, count));
        };
        for (auto const count: std::views::iota(std::size_t { 1 }, Deepest + 1))
            for ([[maybe_unused]] auto const stop: std::views::iota(0U, stops))
                read(count);
        for ([[maybe_unused]] auto const stop:
             std::views::iota(std::size_t { 0 }, 2 * Deepest / SweptFramesRead))
            read(Deepest);
        CHECK(std::cmp_equal(std::ranges::count(swept, false), NewestFramesRead));
    }
}

TEST_CASE("StateTrace.debugCodeShowsTheReferencesStates")
{
    for (auto const dispatch: isoline::interpreter::availableDispatches())
    {
        CAPTURE(static_cast<int>(dispatch));
        auto const debug =
            SpecEngine { .row = isoline::api::engines::rowOf(isoline::runtime::ExecutionEngine::Interpreter),
                         .dispatch = dispatch,
                         .debugCode = isoline::runtime::DebugCode::Emitted };
        auto const compared =
            compareStates([](IStopObserver& stops) { runScript(Script, SpecEngine {}, stops); },
                          [&](IStopObserver& stops) { runScript(Script, debug, stops); },
                          TraceOptions {});
        if (!compared)
            FAIL("stop " << compared.error().stop << "\n"
                         << compared.error().expected << compared.error().actual);
        CHECK(compared->read > 100);
    }
}

TEST_CASE("StateTrace.printsBothStatesOfEveryKindOfDifference")
{
    // A wrong value of each kind, planted at one stop: found there, and shown.
    struct Planted
    {
        std::string_view expected; ///< What the right state's text has, and the other's lacks.
        std::string_view actual;   ///< What the wrong one's has.
        std::function<void(std::vector<FakeFrame>&, uint32_t&)> change;
    };
    auto const reference = [](RefKind kind, AbstractHeapType heap, uint32_t address) {
        return Value { Ref { .kind = kind, .heap = { .kind = heap }, .address = address } };
    };
    // The second frame is one of an invocation below.
    auto const right =
        std::vector { FakeFrame { .position = { .instance = 11, .codeIndex = 12, .instruction = 13 },
                                  .locals = { I32 { 0x21 },
                                              I64 { 0x22 },
                                              F32 { 0x7FC0'0000 },
                                              Value { isoline::runtime::F64 { 0x24 } } },
                                  .operands = { V128 { .lanes = { 0x25, 0x26 } },
                                                reference(RefKind::Func, AbstractHeapType::Func, 27),
                                                reference(RefKind::Null, AbstractHeapType::None, 0),
                                                reference(RefKind::I31, AbstractHeapType::Any, 28) } },
                      FakeFrame { .position = { .instance = 31, .codeIndex = 32, .instruction = 33 },
                                  .locals = { I32 { 0x34 } },
                                  .operands = { I32 { 0x35 } } } };
    auto const table = std::vector<Planted> {
        { "depth 2", "depth 3", [](auto&, auto& depth) { ++depth; } },
        { "instance 11", "instance 9", [](auto& frames, auto&) { frames[0].position.instance = 9; } },
        { "function 12", "function 9", [](auto& frames, auto&) { frames[0].position.codeIndex = 9; } },
        { "instruction 13",
          "instruction 9",
          [](auto& frames, auto&) { frames[0].position.instruction = 9; } },
        { "i32:0x21", "i32:0x9", [](auto& frames, auto&) { frames[0].locals[0] = I32 { 9 }; } },
        { "i64:0x22", "i64:0x9", [](auto& frames, auto&) { frames[0].locals[1] = I64 { 9 }; } },
        { "f32:0x7fc00000",
          "f32:0x7fc00001",
          [](auto& frames, auto&) { frames[0].locals[2] = F32 { 0x7FC0'0001 }; } },
        { "f64:0x0000000000000024",
          "f64:0x0000000000000009",
          [](auto& frames, auto&) { frames[0].locals[3] = isoline::runtime::F64 { 9 }; } },
        { "v128:0x0000000000000026'0000000000000025",
          "v128:0x0000000000000009'0000000000000025",
          [](auto& frames, auto&) { frames[0].operands[0] = V128 { .lanes = { 0x25, 9 } }; } },
        { "ref.func 27",
          "ref.func 9",
          [&](auto& frames, auto&) {
              frames[0].operands[1] = reference(RefKind::Func, AbstractHeapType::Func, 9);
          } },
        { "ref.null",
          "ref.struct at 8, which is none of the store's",
          [&](auto& frames, auto&) {
              frames[0].operands[2] = reference(RefKind::Struct, AbstractHeapType::Any, 8);
          } },
        { "ref.i31 28",
          "ref.i31 9",
          [&](auto& frames, auto&) {
              frames[0].operands[3] = reference(RefKind::I31, AbstractHeapType::Any, 9);
          } },
        { "i32:0x35", "operands: none", [](auto& frames, auto&) { frames[1].operands.clear(); } },
        { "instruction 33",
          "instruction 9",
          [](auto& frames, auto&) { frames[1].position.instruction = 9; } },
        { "i32:0x34", "i32:0x9", [](auto& frames, auto&) { frames[1].locals[0] = I32 { 9 }; } },
        { "i32:0x35", "i32:0x9", [](auto& frames, auto&) { frames[1].operands[0] = I32 { 9 }; } },
    };
    constexpr auto Wrong = uint64_t { 5 };
    auto const running = [&](Planted const* planted) -> TracedRun {
        return [&, planted](IStopObserver& observer) {
            auto empty = EmptyStore {};
            for (auto const stop: std::views::iota(uint64_t { 0 }, uint64_t { 8 }))
            {
                auto frames = right;
                auto depth = uint32_t { 2 };
                if (planted != nullptr && stop == Wrong)
                    planted->change(frames, depth);
                auto const below = FakeInvocation { { frames[1] } };
                auto const newest = FakeInvocation { { frames[0] } };
                // Every invocation's first instruction is told of; the even stops are the outer one's.
                observer.stopped(empty.store, below, 1);
                observer.stopped(empty.store, newest, depth);
                observer.ended(newest);
                observer.ended(below);
            }
        };
    };
    for (auto const& planted: table)
    {
        CAPTURE(planted.expected, planted.actual);
        auto const compared = compareStates(running(nullptr), running(&planted), TraceOptions {});
        REQUIRE_FALSE(compared.has_value());
        // The outer frame shows first at the stop of its own.
        CHECK((compared.error().stop == (2 * Wrong) || compared.error().stop == (2 * Wrong) + 1));
        CHECK(compared.error().expected.contains(planted.expected));
        CHECK_FALSE(compared.error().actual.contains(planted.expected));
        CHECK(compared.error().actual.contains(planted.actual));
        CHECK_FALSE(compared.error().expected.contains(planted.actual));
    }
}

TEST_CASE("StateTrace.debugCodeShowsTheInvocationsBelow")
{
    // Every way the guest reaches a host function that calls it again, with the invocations that wait read at
    // each stop of the nested ones: as they are, and with every stop moving the objects they hold.
    for (auto const collector: { "copying", "stress" })
        for (auto const& module: reentrantModules())
        {
            auto const running = [&](SpecEngine const& engine,
                                     std::vector<std::string>& outcomes) -> TracedRun {
                return [&, engine](IStopObserver& stops) {
                    auto guest = ReentrantGuest { module, engine, &stops };
                    outcomes = guest.callEverything();
                };
            };
            for (auto const dispatch: isoline::interpreter::availableDispatches())
            {
                CAPTURE(collector, module, static_cast<int>(dispatch));
                auto expected = std::vector<std::string> {};
                auto actual = std::vector<std::string> {};
                auto const compared = compareStates(running(referenceWith(collector), expected),
                                                    running(debugCodeOf(dispatch, collector), actual),
                                                    TraceOptions {});
                if (!compared)
                    FAIL("stop " << compared.error().stop << "\n"
                                 << compared.error().expected << compared.error().actual);
                CHECK(compared->read > 300);
                CHECK(actual == expected);
                // A failure passes through the host function or is swallowed there.
                CHECK(std::ranges::contains(expected, std::string { "trap" })
                      != module.contains("(call $swallow"));
            }
        }
}

TEST_CASE("StateTrace.debugCodeShowsEveryFrameOfADeepStack")
{
    // What StackSweep leaves out of a deep stack is read here: every frame at every stop of a recursion that
    // goes deep and comes back.
    constexpr auto Deep = std::string_view { R"((module
        (func $sum (export "sum") (param i32) (result i64) (local $mine i64)
            (local.set $mine (i64.extend_i32_u (local.get 0)))
            (if (result i64) (local.get 0)
                (then (i64.add (local.get $mine) (call $sum (i32.sub (local.get 0) (i32.const 1)))))
                (else (i64.const 0)))))
        (assert_return (invoke "sum" (i32.const 300)) (i64.const 45150)))" };
    for (auto const dispatch: isoline::interpreter::availableDispatches())
    {
        CAPTURE(static_cast<int>(dispatch));
        auto const debug =
            SpecEngine { .row = isoline::api::engines::rowOf(isoline::runtime::ExecutionEngine::Interpreter),
                         .dispatch = dispatch,
                         .debugCode = isoline::runtime::DebugCode::Emitted };
        auto const compared =
            compareStates([&](IStopObserver& stops) { runScript(Deep, SpecEngine {}, stops); },
                          [&](IStopObserver& stops) { runScript(Deep, debug, stops); },
                          TraceOptions { .stack = StackReading::Whole });
        if (!compared)
            FAIL("stop " << compared.error().stop << "\n"
                         << compared.error().expected << compared.error().actual);
        CHECK(compared->read > 3000);
    }
}
