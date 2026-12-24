// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

using isoline::compiler::intermediate::BlockId;
using isoline::compiler::intermediate::BranchTo;
using isoline::compiler::intermediate::Builder;
using isoline::compiler::intermediate::ContextValue;
using isoline::compiler::intermediate::describe;
using isoline::compiler::intermediate::Extension;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Hotness;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationCount;
using isoline::compiler::intermediate::SafepointSite;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::ValueId;
using isoline::compiler::intermediate::VerifierError;
using isoline::compiler::intermediate::VerifierErrorCode;
using isoline::compiler::intermediate::VerifierErrorCodeCount;
using isoline::compiler::intermediate::VerifierErrorTable;
using isoline::compiler::intermediate::verify;
using isoline::compiler::intermediate::WalkControl;
using isoline::compiler::intermediate::testing::FixedInterruption;
using isoline::compiler::intermediate::testing::StoppingInterruption;
using isoline::runtime::PollSite;
using isoline::runtime::TrapCode;

namespace
{

constexpr auto I32Result = std::array { Type::I32 };

/// The immediates of a constant @p value.
std::array<uint64_t, 1> constant(uint64_t value)
{
    return { value };
}

/// A function under construction: an entry block that is the builder's current one.
struct Fixture
{
    std::pmr::monotonic_buffer_resource memory { std::pmr::new_delete_resource() };
    Function function { memory };
    Builder builder { function };
    BlockId entry = builder.createBlock();

    Fixture() { builder.switchTo(entry); }

    /// An I32 constant in the current block.
    ValueId i32(uint64_t value)
    {
        return builder.emit(Operation::I32Const, I32Result, {}, constant(value))[0];
    }

    /// The index of the last instruction appended.
    [[nodiscard]] uint32_t last() const { return function.instructionCount() - 1; }
};

/// poll(@p countdown, flag) at a loop's back edge, in the current block, after the flag's address.
ValueId poll(Fixture& fixture, ValueId countdown)
{
    auto const flag =
        fixture.builder.emit(Operation::InterruptFlagAddress, std::array { Type::Pointer }, {})[0];
    return fixture.builder.emit(Operation::Poll,
                                std::array { Type::I64 },
                                std::array { countdown, flag },
                                std::array { uint64_t { std::to_underlying(PollSite::LoopBackEdge) } })[0];
}

/// storeContext(@p countdown) of the step countdown, in the current block.
void storeCountdown(Fixture& fixture, ValueId countdown)
{
    std::ignore =
        fixture.builder.emit(Operation::StoreContext,
                             {},
                             std::array { countdown },
                             std::array { uint64_t { std::to_underlying(ContextValue::StepCountdown) } });
}

/// loadContext of the step countdown, in the current block.
ValueId reloadCountdown(Fixture& fixture)
{
    return fixture.builder.emit(Operation::LoadContext,
                                std::array { Type::I64 },
                                {},
                                std::array<uint64_t, 2> { std::to_underlying(ContextValue::StepCountdown),
                                                          std::to_underlying(Type::I64) })[0];
}

/// The immediates of a load of @p size bytes into @p type, extended as @p extension says.
std::array<uint64_t, 4> loadOf(uint64_t size, Extension extension, Type type)
{
    return { 0, size, std::to_underlying(extension), std::to_underlying(type) };
}

/// @p memory's base, in the current block: memory 0's context value, memoryBase of any other.
ValueId baseOf(Fixture& fixture, uint64_t memory)
{
    if (memory == 0)
        return fixture.builder.emit(Operation::LoadContext,
                                    std::array { Type::Pointer },
                                    {},
                                    std::array<uint64_t, 2> { std::to_underlying(ContextValue::Memory0Base),
                                                              std::to_underlying(Type::Pointer) })[0];
    return fixture.builder.emit(
        Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { memory })[0];
}

/// A guarded address: checkMemory [memory, offset 0, size] of an entry parameter, of the memory's base.
ValueId guardedAddress(Fixture& fixture, uint64_t memory = 0, uint64_t size = 8)
{
    auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
    auto const base = baseOf(fixture, memory);
    auto const bound = fixture.builder.addParameter(fixture.entry, Type::I64);
    return fixture.builder.emit(Operation::CheckMemory,
                                std::array { Type::Pointer },
                                std::array { index, base, bound },
                                std::array<uint64_t, 3> { memory, 0, size })[0];
}

/// verify()'s refusal of @p function; fails the test if it accepts.
VerifierError refusal(Function const& function)
{
    auto const verified = verify(function);
    REQUIRE_FALSE(verified.has_value());
    return verified.error();
}

/// One bad function and the code verify() must refuse it with.
struct Row
{
    VerifierErrorCode code;              ///< The refusal.
    std::function<void(Fixture&)> build; ///< Builds the function.
};

} // namespace

TEST_CASE("Verifier.acceptsAWellFormedFunction")
{
    auto fixture = Fixture {};
    auto& builder = fixture.builder;
    auto const loop = builder.createBlock();
    auto const exit = builder.createBlock();
    auto const counter = builder.addParameter(loop, Type::I32);
    auto const zero = fixture.i32(0);
    builder.jump(loop, std::array { zero });
    builder.switchTo(loop);
    auto const one = fixture.i32(1);
    auto const next = builder.emit(Operation::I32Sub, I32Result, std::array { counter, one })[0];
    builder.switchOn(next,
                     std::array { BranchTo { .block = loop, .arguments = std::array { next } } },
                     BranchTo { .block = exit });
    builder.switchTo(exit);
    builder.ret(std::array { counter });
    CHECK(verify(fixture.function).has_value());
}

TEST_CASE("Verifier.asksPerInstructionInEveryWalkOfABlock")
{
    // One block of 1'000 instructions, its interruption asked at every step: each of the verifier's seven
    // walks over the block (three of the structure's, the rows', two of the countdown's and one more) asks
    // once per instruction, and so does each of compact()'s two, so that one block of millions is no unpolled
    // stretch (P5 Task 19: they asked once per block).
    constexpr auto Count = 1'000U;
    auto fixture = Fixture {};
    auto last = fixture.i32(0);
    for ([[maybe_unused]] auto const index: std::views::iota(1U, Count))
        last = fixture.i32(index);
    fixture.builder.ret(std::array { last });
    auto const verifying = StoppingInterruption { std::numeric_limits<uint64_t>::max(), 1 };
    auto const verified = verify(fixture.function, {}, verifying);
    REQUIRE(verified.has_value());
    CHECK(*verified == WalkControl::Continue);
    CHECK(verifying.questions() >= 7 * uint64_t { Count });
    auto const compacting = StoppingInterruption { std::numeric_limits<uint64_t>::max(), 1 };
    CHECK(fixture.function.compact(compacting) == WalkControl::Continue);
    CHECK(compacting.questions() >= 2 * uint64_t { Count });
}

TEST_CASE("Function.releaseGivesEveryPoolBackPolled")
{
    // release() frees the function's six pools one at a time, asking after each (every step asked here):
    // six questions, the function empty after; and empty too when the first answer is Stop.
    for (auto const& [continues, answer]:
         { std::pair { std::numeric_limits<uint64_t>::max(), WalkControl::Continue },
           std::pair { uint64_t { 0 }, WalkControl::Stop } })
    {
        auto fixture = Fixture {};
        fixture.builder.ret(std::array { fixture.i32(7) });
        auto const interruption = StoppingInterruption { continues, 1 };
        auto poll = isoline::compiler::intermediate::InterruptionPoll { &interruption };
        CHECK(fixture.function.release(poll) == answer);
        CHECK(interruption.questions() == (answer == WalkControl::Continue ? 6U : 1U));
        CHECK(fixture.function.instructionCount() == 0);
        CHECK(fixture.function.blockCount() == 0);
    }
}

TEST_CASE("Verifier.stopsWhenInterrupted")
{
    // verify(function, minimums, interruption) asks every 65'536 units of work (an instruction, its operands
    // and its immediates) across its walks: a function of 70'000 constants (two units each) is stopped at the
    // first question, and verified when the answer is Continue, asked at least once per 65'536 units of its
    // row walk; one of 1'000 is never asked. A stopped verification found no fault up to where it stopped;
    // one with a fault in its first block still reports it.
    for (auto const count: { 70'000U, 1'000U })
        for (auto const answer: { WalkControl::Stop, WalkControl::Continue })
        {
            auto fixture = Fixture {};
            auto last = fixture.i32(0);
            for ([[maybe_unused]] auto const index: std::views::iota(1U, count))
                last = fixture.i32(index);
            fixture.builder.ret(std::array { last });
            auto const interruption = FixedInterruption { answer };
            auto const verified = verify(fixture.function, {}, interruption);
            INFO(count << " instructions");
            REQUIRE(verified.has_value());
            if (count < 65'536U / 2)
            {
                CHECK(*verified == WalkControl::Continue);
                CHECK(interruption.questions() == 0);
            }
            else if (answer == WalkControl::Stop)
            {
                CHECK(*verified == WalkControl::Stop);
                CHECK(interruption.questions() == 1);
            }
            else
            {
                CHECK(*verified == WalkControl::Continue);
                CHECK(interruption.questions() >= (2 * count) / 65'536U);
            }
        }
    auto fixture = Fixture {};
    std::ignore = fixture.i32(0); // no terminator
    auto const interruption = FixedInterruption { WalkControl::Stop };
    auto const faulty = verify(fixture.function, {}, interruption);
    REQUIRE_FALSE(faulty.has_value());
    CHECK(faulty.error().code == isoline::compiler::intermediate::VerifierErrorCode::MissingTerminator);
}

TEST_CASE("Verifier.stopsInEachOfItsWalks")
{
    // Let go on n times, verify() stops at its (n + 1)-th question: in the structure walk, the rows walk, or
    // between the later phases (dominance, the countdown, the guards' storage).
    auto fixture = Fixture {};
    auto last = fixture.i32(0);
    for ([[maybe_unused]] auto const index: std::views::iota(1U, 70'000U))
        last = fixture.i32(index);
    fixture.builder.ret(std::array { last });
    for (auto const continues: std::views::iota(uint64_t { 0 }, uint64_t { 5 }))
    {
        auto const interruption = StoppingInterruption { continues };
        auto const verified = verify(fixture.function, {}, interruption);
        INFO(continues << " questions answered Continue");
        REQUIRE(verified.has_value());
        CHECK(*verified == WalkControl::Stop);
        CHECK(interruption.questions() == continues + 1);
    }
}

TEST_CASE("Verifier.rejectsEachErrorCode")
{
    // One hand-built function per VerifierErrorCode, each faulty in that one way only.
    auto const rows = std::vector<Row> {
        { .code = VerifierErrorCode::NoBlocks,
          .build = [](Fixture& fixture) { fixture.function = Function { fixture.memory }; } },
        { .code = VerifierErrorCode::UnknownType,
          .build =
              [](Fixture& fixture) {
                  std::ignore = fixture.builder.addParameter(
                      fixture.entry,
                      static_cast<Type>(std::to_underlying(isoline::compiler::intermediate::LastType) + 1));
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::RangeOutOfBounds,
          .build =
              [](Fixture& fixture) {
                  fixture.builder.ret({});
                  fixture.function.block(fixture.entry).parameters = { .begin = 1, .count = 1 };
              } },
        { .code = VerifierErrorCode::UnknownHotness,
          .build =
              [](Fixture& fixture) {
                  fixture.builder.ret({});
                  fixture.function.block(fixture.entry).hotness = static_cast<Hotness>(2);
              } },
        { .code = VerifierErrorCode::InstructionOutOfBounds,
          .build =
              [](Fixture& fixture) {
                  fixture.builder.ret({});
                  fixture.function.block(fixture.entry).instructions.push_back(1);
              } },
        { .code = VerifierErrorCode::InstructionListedTwice,
          .build =
              [](Fixture& fixture) {
                  fixture.builder.ret({});
                  fixture.function.block(fixture.entry).instructions.push_back(0);
              } },
        { .code = VerifierErrorCode::UnknownOperation,
          .build =
              [](Fixture& fixture) {
                  std::ignore = fixture.builder.emit(static_cast<Operation>(OperationCount), {}, {});
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::UndefinedValue,
          .build = [](Fixture& fixture) { fixture.builder.ret(std::array { ValueId { 77 } }); } },
        { .code = VerifierErrorCode::RedefinedValue,
          .build =
              [](Fixture& fixture) {
                  auto const first = fixture.i32(1);
                  std::ignore = fixture.i32(2);
                  fixture.function.operands(fixture.function.instruction(fixture.last()).results)[0] = first;
                  fixture.builder.ret(std::array { first });
              } },
        { .code = VerifierErrorCode::MissingTerminator,
          .build = [](Fixture& fixture) { std::ignore = fixture.i32(1); } },
        { .code = VerifierErrorCode::TerminatorNotLast,
          .build =
              [](Fixture& fixture) {
                  fixture.builder.ret({});
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::ImmediateCount,
          .build =
              [](Fixture& fixture) {
                  std::ignore = fixture.builder.emit(Operation::I32Const, I32Result, {});
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) {
                  // A check of one byte past MaximumCheckSpan.
                  auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
                  auto const base = fixture.builder.addParameter(fixture.entry, Type::Pointer);
                  auto const bound = fixture.builder.addParameter(fixture.entry, Type::I64);
                  std::ignore =
                      fixture.builder.emit(Operation::CheckMemory,
                                           std::array { Type::Pointer },
                                           std::array { index, base, bound },
                                           std::array<uint64_t, 3> {
                                               0, 0, isoline::compiler::intermediate::MaximumCheckSpan + 1 });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::TargetOutOfBounds,
          .build = [](Fixture& fixture) { fixture.builder.jump(BlockId { 50 }, {}); } },
        { .code = VerifierErrorCode::TargetIsEntry,
          .build = [](Fixture& fixture) { fixture.builder.jump(fixture.entry, {}); } },
        { .code = VerifierErrorCode::OperandCount,
          .build =
              [](Fixture& fixture) {
                  auto const one = fixture.i32(1);
                  std::ignore = fixture.builder.emit(Operation::I32Add, I32Result, std::array { one });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::OperandType,
          .build =
              [](Fixture& fixture) {
                  auto const one = fixture.i32(1);
                  auto const wide =
                      fixture.builder.emit(Operation::I64Const, std::array { Type::I64 }, {}, constant(2))[0];
                  std::ignore = fixture.builder.emit(Operation::I32Add, I32Result, std::array { one, wide });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::ResultCount,
          .build =
              [](Fixture& fixture) {
                  auto const one = fixture.i32(1);
                  std::ignore = fixture.builder.emit(Operation::I32Add, {}, std::array { one, one });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::ResultType,
          .build =
              [](Fixture& fixture) {
                  auto const one = fixture.i32(1);
                  std::ignore = fixture.builder.emit(
                      Operation::I32Add, std::array { Type::F32 }, std::array { one, one });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::ArgumentCount,
          .build =
              [](Fixture& fixture) {
                  auto const target = fixture.builder.createBlock();
                  std::ignore = fixture.builder.addParameter(target, Type::I32);
                  fixture.builder.jump(target, {});
                  fixture.builder.switchTo(target);
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::ArgumentType,
          .build =
              [](Fixture& fixture) {
                  auto const target = fixture.builder.createBlock();
                  std::ignore = fixture.builder.addParameter(target, Type::I32);
                  auto const wide =
                      fixture.builder.emit(Operation::I64Const, std::array { Type::I64 }, {}, constant(2))[0];
                  fixture.builder.jump(target, std::array { wide });
                  fixture.builder.switchTo(target);
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::ReturnsDisagree,
          .build =
              [](Fixture& fixture) {
                  // One arm returns an i32, the other an i64.
                  auto& builder = fixture.builder;
                  auto const condition = builder.addParameter(fixture.entry, Type::I32);
                  auto const left = builder.createBlock();
                  auto const right = builder.createBlock();
                  builder.branch(condition, left, {}, right, {});
                  builder.switchTo(left);
                  builder.ret(std::array { fixture.i32(1) });
                  builder.switchTo(right);
                  builder.ret(std::array {
                      builder.emit(Operation::I64Const, std::array { Type::I64 }, {}, constant(1))[0] });
              } },
        { .code = VerifierErrorCode::UseNotDominated,
          .build =
              [](Fixture& fixture) {
                  // A diamond whose merge uses what only its left arm defines.
                  auto& builder = fixture.builder;
                  auto const condition = builder.addParameter(fixture.entry, Type::I32);
                  auto const left = builder.createBlock();
                  auto const right = builder.createBlock();
                  auto const merge = builder.createBlock();
                  builder.branch(condition, left, {}, right, {});
                  builder.switchTo(left);
                  auto const leftValue = fixture.i32(1);
                  builder.jump(merge, {});
                  builder.switchTo(right);
                  builder.jump(merge, {});
                  builder.switchTo(merge);
                  builder.ret(std::array { leftValue });
              } },
        { .code = VerifierErrorCode::UnguardedAddress,
          .build =
              [](Fixture& fixture) {
                  // A load of memory 0's base itself: an address no checkMemory guarded.
                  auto const base = fixture.builder.emit(
                      Operation::LoadContext,
                      std::array { Type::Pointer },
                      {},
                      std::array<uint64_t, 2> { std::to_underlying(ContextValue::Memory0Base),
                                                std::to_underlying(Type::Pointer) })[0];
                  std::ignore = fixture.builder.emit(Operation::Load,
                                                     std::array { Type::I32 },
                                                     std::array { base },
                                                     std::array<uint64_t, 4> { 0, 4, 0, 0 });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::CountdownNotStored,
          .build =
              [](Fixture& fixture) {
                  // A poll changes the countdown, and nothing stores it before the trap.
                  auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
                  std::ignore = poll(fixture, countdown);
                  fixture.builder.trap(TrapCode::Unreachable);
              } },
        { .code = VerifierErrorCode::AddressAcrossMemoryMotion,
          .build =
              [](Fixture& fixture) {
                  // A call between a check and its load: the memory may have moved.
                  auto const address = guardedAddress(fixture);
                  std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
                  std::ignore = fixture.builder.emit(Operation::Load,
                                                     std::array { Type::I64 },
                                                     std::array { address },
                                                     loadOf(8, Extension::Zero, Type::I64));
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::FrameNotReleased,
          .build =
              [](Fixture& fixture) {
                  // A tail call whose frame is still charged: no leaveFrame right before it.
                  std::ignore =
                      fixture.builder.emit(Operation::ReturnCall, {}, {}, std::array { uint64_t { 0 } });
              } },
        { .code = VerifierErrorCode::EdgesNotBeforeJump,
          .build =
              [](Fixture& fixture) {
                  // A call with an exception edge that a return follows, not its block's jump.
                  auto const pad = fixture.builder.createBlock();
                  fixture.builder.switchTo(pad);
                  fixture.builder.ret({});
                  fixture.builder.switchTo(fixture.entry);
                  auto const edges = std::array { BranchTo { .block = pad } };
                  std::ignore = fixture.builder.emitSafepoint(
                      Operation::Call, {}, {}, std::array { uint64_t { 0 } }, SafepointSite {}, {}, edges);
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::HandlerOutOfOrder,
          .build =
              [](Fixture& fixture) {
                  // A handler its own parent.
                  std::ignore = fixture.function.addHandler(
                      isoline::compiler::HandlerRecord { .labelDepth = 1, .parent = 0 });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::EdgeCountMismatch,
          .build =
              [](Fixture& fixture) {
                  // An exception edge around which no handler lies.
                  auto const pad = fixture.builder.createBlock();
                  auto const after = fixture.builder.createBlock();
                  fixture.builder.switchTo(pad);
                  fixture.builder.ret({});
                  fixture.builder.switchTo(after);
                  fixture.builder.ret({});
                  fixture.builder.switchTo(fixture.entry);
                  auto const edges = std::array { BranchTo { .block = pad } };
                  std::ignore = fixture.builder.emitSafepoint(
                      Operation::Call, {}, {}, std::array { uint64_t { 0 } }, SafepointSite {}, {}, edges);
                  fixture.builder.jump(after, {});
              } },
        { .code = VerifierErrorCode::CaughtValueOutsidePad,
          .build =
              [](Fixture& fixture) {
                  // A caught value in the entry, which no exception edge enters.
                  std::ignore = fixture.builder.emit(
                      Operation::CaughtValue,
                      I32Result,
                      {},
                      std::array { uint64_t { 0 }, uint64_t { std::to_underlying(Type::I32) } });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::PadNotAlone,
          .build =
              [](Fixture& fixture) {
                  // A landing pad the call's own jump enters too.
                  std::ignore = fixture.function.addHandler(isoline::compiler::HandlerRecord {
                      .labelDepth = 1, .clausesBegin = 0, .clausesCount = 1 });
                  fixture.function.addCatch(
                      isoline::compiler::CatchRecord { .kind = isoline::binary::CatchKind::CatchAll });
                  auto const pad = fixture.builder.createBlock();
                  auto const edges = std::array { BranchTo { .block = pad } };
                  std::ignore = fixture.builder.emitSafepoint(Operation::Call,
                                                              {},
                                                              {},
                                                              std::array { uint64_t { 0 } },
                                                              SafepointSite { .labelDepth = 1, .handler = 0 },
                                                              {},
                                                              edges);
                  fixture.builder.jump(pad, {});
                  fixture.builder.switchTo(pad);
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::HeapBaseAcrossSafepoint,
          .build =
              [](Fixture& fixture) {
                  // The heap base loaded before a call, used after it.
                  auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
                  auto const base =
                      fixture.builder.emit(Operation::HeapBase, std::array { Type::Pointer }, {})[0];
                  std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
                  std::ignore = fixture.builder.emit(Operation::ArrayLength,
                                                     I32Result,
                                                     std::array { base, object },
                                                     std::span<uint64_t const> {});
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::DerivedAddressAcrossSafepoint,
          .build =
              [](Fixture& fixture) {
                  // An element's address checked before a call, loaded through after it.
                  auto const array = fixture.builder.addParameter(fixture.entry, Type::Ref);
                  auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
                  auto const base =
                      fixture.builder.emit(Operation::HeapBase, std::array { Type::Pointer }, {})[0];
                  auto const address = fixture.builder.emit(
                      Operation::CheckArrayIndex,
                      std::array { Type::Pointer },
                      std::array { base, array, index },
                      std::array { uint64_t { 4 },
                                   uint64_t { std::to_underlying(TrapCode::ArrayOutOfBounds) } })[0];
                  std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
                  std::ignore = fixture.builder.emit(Operation::LoadField,
                                                     I32Result,
                                                     std::array { address, array },
                                                     loadOf(4, Extension::Zero, Type::I32));
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::StoreWithoutBarrier,
          .build =
              [](Fixture& fixture) {
                  // A reference stored into a field with no write barrier before it.
                  auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
                  auto const base =
                      fixture.builder.emit(Operation::HeapBase, std::array { Type::Pointer }, {})[0];
                  std::ignore = fixture.builder.emit(Operation::StoreField,
                                                     {},
                                                     std::array { base, object, object },
                                                     std::array<uint64_t, 2> { 8, 8 });
                  fixture.builder.ret({});
              } },
        { .code = VerifierErrorCode::ReferenceNotRooted,
          .build =
              [](Fixture& fixture) {
                  // A traced reference live past a call that does not list it among its roots.
                  auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
                  fixture.function.markTraced(object);
                  std::ignore = fixture.builder.emitSafepoint(
                      Operation::Call, {}, {}, std::array { uint64_t { 0 } }, SafepointSite {}, {}, {});
                  std::ignore = fixture.builder.emit(Operation::RefIsNull, I32Result, std::array { object });
                  fixture.builder.ret({});
              } },
    };
    REQUIRE(rows.size() == VerifierErrorCodeCount);
    auto covered = std::set<VerifierErrorCode> {};
    for (auto const& row: rows)
    {
        INFO(VerifierErrorTable[std::to_underlying(row.code)].text);
        CHECK(covered.insert(row.code).second);
        auto fixture = Fixture {};
        row.build(fixture);
        CHECK(refusal(fixture.function).code == row.code);
    }
}

TEST_CASE("Verifier.namesWhereTheFaultIs")
{
    auto fixture = Fixture {};
    auto const next = fixture.builder.createBlock();
    fixture.builder.jump(next, {});
    fixture.builder.switchTo(next);
    auto const one = fixture.i32(1);
    std::ignore = fixture.builder.emit(Operation::F32Neg, std::array { Type::F32 }, std::array { one });
    fixture.builder.ret({});
    CHECK(refusal(fixture.function)
          == VerifierError { .code = VerifierErrorCode::OperandType, .block = next, .instruction = 2 });
    CHECK(describe(refusal(fixture.function)) == "operand type mismatch in block 1 at instruction 2");
    CHECK(describe(VerifierError { .code = VerifierErrorCode::NoBlocks }) == "function has no blocks");
}

TEST_CASE("Verifier.hostileFunctionsAreRefusedNotRead")
{
    // Counts and indices at the edge of their types: each is refused, none read out of bounds (ASan).
    SECTION("a target that claims 2^32 - 1 arguments")
    {
        auto fixture = Fixture {};
        auto const next = fixture.builder.createBlock();
        fixture.builder.jump(next, {});
        fixture.builder.switchTo(next);
        fixture.builder.ret({});
        fixture.function.immediates(fixture.function.instruction(0).immediates)[1] =
            std::numeric_limits<uint32_t>::max();
        CHECK(refusal(fixture.function).code == VerifierErrorCode::OperandCount);
    }
    SECTION("a switch whose immediates end inside a target")
    {
        auto fixture = Fixture {};
        auto const index = fixture.i32(0);
        fixture.builder.switchOn(
            index, std::array { BranchTo { .block = fixture.entry } }, BranchTo { .block = fixture.entry });
        fixture.function.instruction(1).immediates.count = 3;
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ImmediateCount);
    }
    SECTION("a range whose end wraps around 2^32")
    {
        auto fixture = Fixture {};
        auto const one = fixture.i32(1);
        std::ignore = fixture.builder.emit(Operation::I32Add, I32Result, std::array { one, one });
        fixture.builder.ret({});
        fixture.function.instruction(1).operands = { .begin = std::numeric_limits<uint32_t>::max(),
                                                     .count = 2 };
        CHECK(refusal(fixture.function).code == VerifierErrorCode::RangeOutOfBounds);
    }
    SECTION("a target past 2^32")
    {
        auto fixture = Fixture {};
        fixture.builder.jump(fixture.entry, {});
        fixture.function.immediates(fixture.function.instruction(0).immediates)[0] = uint64_t { 1 } << 40;
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ImmediateValue);
    }
    SECTION("an empty block")
    {
        auto fixture = Fixture {};
        CHECK(refusal(fixture.function)
              == VerifierError { .code = VerifierErrorCode::MissingTerminator, .block = fixture.entry });
    }
    SECTION("an instruction that uses its own result")
    {
        auto fixture = Fixture {};
        auto const one = fixture.i32(1);
        auto const sum = fixture.builder.emit(Operation::I32Add, I32Result, std::array { one, one })[0];
        fixture.function.operands(fixture.function.instruction(1).operands)[1] = sum;
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::UseNotDominated);
    }
    SECTION("a use of a removed instruction's result")
    {
        auto fixture = Fixture {};
        auto const one = fixture.i32(1);
        fixture.builder.ret(std::array { one });
        fixture.function.remove(0);
        CHECK(refusal(fixture.function).code == VerifierErrorCode::UndefinedValue);
    }
    SECTION("a removed instruction after the terminator")
    {
        // The terminator is the last instruction not removed: the block keeps its successor, so the
        // next block stays reachable and its use of the entry's value stays dominated.
        auto fixture = Fixture {};
        auto const one = fixture.i32(1);
        auto const next = fixture.builder.createBlock();
        fixture.builder.jump(next, {});
        std::ignore = fixture.i32(2);
        fixture.function.remove(fixture.last());
        fixture.builder.switchTo(next);
        auto const sum = fixture.builder.emit(Operation::I32Add, I32Result, std::array { one, one })[0];
        fixture.builder.ret(std::array { sum });
        CHECK(verify(fixture.function).has_value());
        CHECK(fixture.function.successors(fixture.entry)
              == std::pmr::vector<BlockId> { { next }, &fixture.memory });
        CHECK(fixture.function.terminator(fixture.entry) == 1);
    }
    SECTION("an unreachable block may use what it likes of the reachable ones")
    {
        auto fixture = Fixture {};
        auto const one = fixture.i32(1);
        auto const two = fixture.i32(2);
        fixture.builder.ret(std::array { two });
        auto const orphan = fixture.builder.createBlock();
        fixture.builder.switchTo(orphan);
        fixture.builder.ret(std::array { one });
        CHECK(verify(fixture.function).has_value());
    }
}

TEST_CASE("Verifier.everyCodeHasItsExactText")
{
    struct Expected
    {
        VerifierErrorCode code;
        std::string_view text;
    };
    auto const expected = std::to_array<Expected>({
        { .code = VerifierErrorCode::NoBlocks, .text = "function has no blocks" },
        { .code = VerifierErrorCode::UnknownType, .text = "value of unknown type" },
        { .code = VerifierErrorCode::RangeOutOfBounds, .text = "range out of its pool" },
        { .code = VerifierErrorCode::UnknownHotness, .text = "block of unknown hotness" },
        { .code = VerifierErrorCode::InstructionOutOfBounds, .text = "instruction index out of bounds" },
        { .code = VerifierErrorCode::InstructionListedTwice, .text = "instruction listed twice" },
        { .code = VerifierErrorCode::UnknownOperation, .text = "unknown operation" },
        { .code = VerifierErrorCode::UndefinedValue, .text = "undefined value" },
        { .code = VerifierErrorCode::RedefinedValue, .text = "value defined twice" },
        { .code = VerifierErrorCode::MissingTerminator, .text = "block does not end with a terminator" },
        { .code = VerifierErrorCode::TerminatorNotLast, .text = "terminator before the end of its block" },
        { .code = VerifierErrorCode::ImmediateCount, .text = "immediate count mismatch" },
        { .code = VerifierErrorCode::ImmediateValue, .text = "immediate out of range" },
        { .code = VerifierErrorCode::TargetOutOfBounds, .text = "branch target out of bounds" },
        { .code = VerifierErrorCode::TargetIsEntry, .text = "branch to the entry block" },
        { .code = VerifierErrorCode::OperandCount, .text = "operand count mismatch" },
        { .code = VerifierErrorCode::OperandType, .text = "operand type mismatch" },
        { .code = VerifierErrorCode::ResultCount, .text = "result count mismatch" },
        { .code = VerifierErrorCode::ResultType, .text = "result type mismatch" },
        { .code = VerifierErrorCode::ArgumentCount, .text = "branch argument count mismatch" },
        { .code = VerifierErrorCode::ArgumentType, .text = "branch argument type mismatch" },
        { .code = VerifierErrorCode::ReturnsDisagree, .text = "returns disagree" },
        { .code = VerifierErrorCode::UseNotDominated, .text = "use not dominated by its definition" },
        { .code = VerifierErrorCode::UnguardedAddress, .text = "address not defined by its guard" },
        { .code = VerifierErrorCode::CountdownNotStored, .text = "trap site with the countdown not stored" },
        { .code = VerifierErrorCode::AddressAcrossMemoryMotion,
          .text = "guarded address used across memory motion" },
        { .code = VerifierErrorCode::FrameNotReleased, .text = "tail call not right after leave_frame" },
        { .code = VerifierErrorCode::EdgesNotBeforeJump,
          .text = "call with exception edges not followed only by its block's jump" },
        { .code = VerifierErrorCode::HandlerOutOfOrder,
          .text = "handler record out of order or out of bounds" },
        { .code = VerifierErrorCode::EdgeCountMismatch,
          .text = "exception edges do not match the clauses around the safepoint" },
        { .code = VerifierErrorCode::CaughtValueOutsidePad,
          .text = "caught value outside the start of a landing pad" },
        { .code = VerifierErrorCode::PadNotAlone, .text = "landing pad entered by another edge" },
        { .code = VerifierErrorCode::HeapBaseAcrossSafepoint, .text = "heap base used across a safepoint" },
        { .code = VerifierErrorCode::DerivedAddressAcrossSafepoint,
          .text = "derived heap address used across a safepoint" },
        { .code = VerifierErrorCode::StoreWithoutBarrier,
          .text = "reference store without its write barrier" },
        { .code = VerifierErrorCode::ReferenceNotRooted,
          .text = "traced reference live past a safepoint that does not root it" },
    });
    REQUIRE(expected.size() == VerifierErrorCodeCount);
    for (auto const index: std::views::iota(std::size_t { 0 }, VerifierErrorCodeCount))
    {
        auto const& [code, text] = expected[index];
        INFO(text);
        CHECK(std::to_underlying(code) == index);
        CHECK(describe(VerifierError { .code = code }) == text);
    }
}

namespace
{

/// One instruction whose immediates disagree with its types, and the code verify() refuses it with.
struct TypedRow
{
    std::string_view name;               ///< What is wrong with it.
    VerifierErrorCode code;              ///< The refusal.
    std::function<void(Fixture&)> build; ///< Emits it into the entry block, which it does not end.
};

/// A load from a guarded address with @p immediates, its result of @p type.
void emitLoad(Fixture& fixture, Type type, std::array<uint64_t, 4> const& immediates)
{
    auto const address = guardedAddress(fixture);
    std::ignore =
        fixture.builder.emit(Operation::Load, std::array { type }, std::array { address }, immediates);
}

/// A store of @p size bytes of a parameter of @p type.
void emitStore(Fixture& fixture, Type type, uint64_t size)
{
    auto const address = guardedAddress(fixture);
    auto const value = fixture.builder.addParameter(fixture.entry, type);
    std::ignore = fixture.builder.emit(
        Operation::Store, {}, std::array { address, value }, std::array<uint64_t, 2> { 0, size });
}

/// The immediates of a context value @p value of @p type.
std::array<uint64_t, 2> contextOf(ContextValue value, Type type)
{
    return { std::to_underlying(value), std::to_underlying(type) };
}

} // namespace

TEST_CASE("Verifier.typedImmediatesFitTheirTypes")
{
    // Each row breaks one rule between an instruction's immediates and its types, and nothing else; the
    // last section accepts the cases at the edges of those rules.
    auto const rows = std::vector<TypedRow> {
        { .name = "load_global of a pointer",
          .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) {
                  std::ignore = fixture.builder.emit(Operation::LoadGlobal,
                                                     std::array { Type::Pointer },
                                                     {},
                                                     std::array<uint64_t, 2> { 0, 5 });
              } },
        { .name = "an 8-byte load into an i32",
          .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) { emitLoad(fixture, Type::I32, loadOf(8, Extension::Zero, Type::I32)); } },
        { .name = "a 4-byte load into an f64",
          .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) { emitLoad(fixture, Type::F64, loadOf(4, Extension::Zero, Type::F64)); } },
        { .name = "a sign-extending 4-byte load into an f64",
          .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) { emitLoad(fixture, Type::F64, loadOf(4, Extension::Sign, Type::F64)); } },
        { .name = "a sign-extending load of an i32's full width",
          .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) { emitLoad(fixture, Type::I32, loadOf(4, Extension::Sign, Type::I32)); } },
        { .name = "a load into a ref",
          .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) { emitLoad(fixture, Type::Ref, loadOf(8, Extension::Zero, Type::Ref)); } },
        { .name = "a 2-byte store of an f64",
          .code = VerifierErrorCode::ImmediateValue,
          .build = [](Fixture& fixture) { emitStore(fixture, Type::F64, 2); } },
        { .name = "an 8-byte store of an i32",
          .code = VerifierErrorCode::ImmediateValue,
          .build = [](Fixture& fixture) { emitStore(fixture, Type::I32, 8); } },
        { .name = "a store of a ref",
          .code = VerifierErrorCode::OperandType,
          .build = [](Fixture& fixture) { emitStore(fixture, Type::Ref, 8); } },
        { .name = "store_global of a pointer",
          .code = VerifierErrorCode::OperandType,
          .build =
              [](Fixture& fixture) {
                  auto const address = fixture.builder.addParameter(fixture.entry, Type::Pointer);
                  std::ignore = fixture.builder.emit(
                      Operation::StoreGlobal, {}, std::array { address }, std::array<uint64_t, 1> { 0 });
              } },
        { .name = "load_context of the step countdown as a pointer",
          .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) {
                  std::ignore = fixture.builder.emit(Operation::LoadContext,
                                                     std::array { Type::Pointer },
                                                     {},
                                                     contextOf(ContextValue::StepCountdown, Type::Pointer));
              } },
        { .name = "store_context of memory 0's base",
          .code = VerifierErrorCode::ImmediateValue,
          .build =
              [](Fixture& fixture) {
                  auto const base = fixture.builder.addParameter(fixture.entry, Type::Pointer);
                  std::ignore = fixture.builder.emit(
                      Operation::StoreContext,
                      {},
                      std::array { base },
                      std::array<uint64_t, 1> { std::to_underlying(ContextValue::Memory0Base) });
              } },
        { .name = "store_context of an i32 countdown",
          .code = VerifierErrorCode::OperandType,
          .build =
              [](Fixture& fixture) {
                  std::ignore = fixture.builder.emit(
                      Operation::StoreContext,
                      {},
                      std::array { fixture.i32(1) },
                      std::array<uint64_t, 1> { std::to_underlying(ContextValue::StepCountdown) });
              } },
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto fixture = Fixture {};
        row.build(fixture);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == row.code);
    }
    SECTION("the edges of every rule are accepted")
    {
        auto fixture = Fixture {};
        emitLoad(fixture, Type::I32, loadOf(1, Extension::Sign, Type::I32));
        emitLoad(fixture, Type::I64, loadOf(8, Extension::Zero, Type::I64));
        emitLoad(fixture, Type::F32, loadOf(4, Extension::Zero, Type::F32));
        emitStore(fixture, Type::I64, 1);
        emitStore(fixture, Type::F64, 8);
        std::ignore = fixture.builder.emit(
            Operation::TableSize, std::array { Type::I64 }, {}, std::array<uint64_t, 1> { 0 });
        std::ignore = fixture.builder.emit(
            Operation::LoadGlobal, std::array { Type::Ref }, {}, std::array<uint64_t, 2> { 0, 4 });
        std::ignore = fixture.builder.emit(Operation::LoadContext,
                                           std::array { Type::Pointer },
                                           {},
                                           contextOf(ContextValue::Memory0Base, Type::Pointer));
        auto const countdown = fixture.builder.emit(Operation::LoadContext,
                                                    std::array { Type::I64 },
                                                    {},
                                                    contextOf(ContextValue::StepCountdown, Type::I64))[0];
        std::ignore =
            fixture.builder.emit(Operation::StoreContext,
                                 {},
                                 std::array { countdown },
                                 std::array<uint64_t, 1> { std::to_underlying(ContextValue::StepCountdown) });
        fixture.builder.ret({});
        auto const verified = verify(fixture.function);
        INFO((verified ? std::string {} : describe(verified.error())));
        CHECK(verified.has_value());
    }
}

TEST_CASE("Verifier.refusesTheRemainingShapes")
{
    SECTION("an access its guard does not cover")
    {
        // Each access through a checkMemory [memory 0, size 8], maybe moved by guardAddress: within the 8
        // bytes it is accepted; past them, of another memory, through an offset sum past 2^64, or from no
        // guard at all, refused.
        enum class Verdict : uint8_t
        {
            Refused,
            Accepted,
        };
        struct Case
        {
            std::string_view name;
            uint64_t checkedMemory;      ///< The checkMemory's memory.
            uint64_t checkedSize;        ///< Its size.
            std::vector<uint64_t> moves; ///< The guardAddress offsets on the way, in order.
            uint64_t memory;             ///< The load's memory.
            uint64_t size;               ///< Its width.
            Verdict verdict;             ///< Whether the verifier accepts it.
        };
        auto const cases = std::vector<Case> {
            { "the guard's own width", 0, 8, {}, 0, 8, Verdict::Accepted },
            { "4 bytes moved 4 bytes", 0, 8, { 4 }, 0, 4, Verdict::Accepted },
            { "two moves to the end", 0, 8, { 2, 2 }, 0, 4, Verdict::Accepted },
            { "a narrow guard, a wide load", 0, 1, {}, 0, 8, Verdict::Refused },
            { "another memory", 1, 8, {}, 0, 4, Verdict::Refused },
            { "a move past the guard", 0, 8, { uint64_t { 1 } << 40U }, 0, 1, Verdict::Refused },
            { "a move that leaves the load no room", 0, 8, { 4 }, 0, 8, Verdict::Refused },
            // 1 + (2^64 − 1) wraps to 0, which a sum unchecked for overflow would take for the guard's start:
            // the overflow guard of the move's own reach refuses it.
            { "a move whose reach wraps around 2^64", 0, 8, { 1, ~uint64_t { 0 } }, 0, 8, Verdict::Refused },
            { "moves that sum past 2^64",
              0,
              8,
              { uint64_t { 1 } << 63U, uint64_t { 1 } << 63U },
              0,
              1,
              Verdict::Refused },
        };
        for (auto const& entry: cases)
        {
            INFO(entry.name);
            auto fixture = Fixture {};
            auto address = guardedAddress(fixture, entry.checkedMemory, entry.checkedSize);
            for (auto const move: entry.moves)
                address = fixture.builder.emit(Operation::GuardAddress,
                                               std::array { Type::Pointer },
                                               std::array { address },
                                               constant(move))[0];
            std::ignore = fixture.builder.emit(Operation::Load,
                                               std::array { Type::I64 },
                                               std::array { address },
                                               std::array<uint64_t, 4> { entry.memory,
                                                                         entry.size,
                                                                         std::to_underlying(Extension::Zero),
                                                                         std::to_underlying(Type::I64) });
            fixture.builder.ret({});
            if (entry.verdict == Verdict::Accepted)
                CHECK(verify(fixture.function).has_value());
            else
                CHECK(refusal(fixture.function).code == VerifierErrorCode::UnguardedAddress);
        }
    }
    SECTION("an address that skipped its guard")
    {
        // A select of two guarded addresses is no guard's result.
        auto other = Fixture {};
        auto const guarded = guardedAddress(other);
        auto const condition = other.i32(1);
        auto const chosen = other.builder.emit(
            Operation::Select, std::array { Type::Pointer }, std::array { guarded, guarded, condition })[0];
        std::ignore = other.builder.emit(Operation::Load,
                                         std::array { Type::I32 },
                                         std::array { chosen },
                                         loadOf(4, Extension::Zero, Type::I32));
        other.builder.ret({});
        CHECK(refusal(other.function).code == VerifierErrorCode::UnguardedAddress);
    }
    SECTION("a table element of another table, or moved")
    {
        // checkTable of table 1 guards no element of table 0, and guardAddress moves no table element.
        auto const elementOf = [](Fixture& fixture, uint64_t guardedTable, uint64_t movedBy) {
            auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
            auto element = fixture.builder.emit(Operation::CheckTable,
                                                std::array { Type::Pointer },
                                                std::array { index },
                                                std::array<uint64_t, 2> { guardedTable, 0 })[0];
            if (movedBy != 0)
                element = fixture.builder.emit(Operation::GuardAddress,
                                               std::array { Type::Pointer },
                                               std::array { element },
                                               constant(movedBy))[0];
            std::ignore = fixture.builder.emit(Operation::LoadTableElement,
                                               std::array { Type::Ref },
                                               std::array { element },
                                               std::array<uint64_t, 3> { 0, 0, 8 });
            fixture.builder.ret({});
        };
        auto same = Fixture {};
        elementOf(same, 0, 0);
        CHECK(verify(same.function).has_value());
        auto other = Fixture {};
        elementOf(other, 1, 0);
        CHECK(refusal(other.function).code == VerifierErrorCode::UnguardedAddress);
        auto moved = Fixture {};
        elementOf(moved, 0, 4);
        CHECK(refusal(moved.function).code == VerifierErrorCode::UnguardedAddress);
    }
    SECTION("a dispatch row's type read through a table element")
    {
        // loadDispatchType takes a dispatch row (checkFunctionReference's, or the one loadTableRow reads): a
        // checkTable's element, the same shape of pointer, is refused.
        auto fixture = Fixture {};
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const element = fixture.builder.emit(Operation::CheckTable,
                                                  std::array { Type::Pointer },
                                                  std::array { index },
                                                  std::array<uint64_t, 2> { 0, 0 })[0];
        std::ignore = fixture.builder.emit(Operation::LoadDispatchType, I32Result, std::array { element });
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::UnguardedAddress);
    }
    SECTION("a guardAddress chain that loops")
    {
        // guardAddress of its own result: no guard at the root, refused rather than walked forever.
        auto fixture = Fixture {};
        auto const address = guardedAddress(fixture);
        auto const moved = fixture.builder.emit(
            Operation::GuardAddress, std::array { Type::Pointer }, std::array { address }, constant(0))[0];
        fixture.function.operands(fixture.function.instruction(fixture.last()).operands)[0] = moved;
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::UnguardedAddress);
    }
    SECTION("a block parameter that names no value")
    {
        auto fixture = Fixture {};
        std::ignore = fixture.builder.addParameter(fixture.entry, Type::I32);
        fixture.builder.ret({});
        auto const parameters = fixture.function.block(fixture.entry).parameters;
        fixture.function.operands(parameters)[0] = ValueId { 1'000 };
        CHECK(refusal(fixture.function).code == VerifierErrorCode::UndefinedValue);
    }
    SECTION("a select of two types")
    {
        auto fixture = Fixture {};
        auto const narrow = fixture.i32(1);
        auto const wide =
            fixture.builder.emit(Operation::I64Const, std::array { Type::I64 }, {}, constant(2))[0];
        std::ignore = fixture.builder.emit(Operation::Select, I32Result, std::array { narrow, wide, narrow });
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::OperandType);
    }
    SECTION("a fixed result of another type")
    {
        auto fixture = Fixture {};
        auto const one = fixture.i32(1);
        std::ignore =
            fixture.builder.emit(Operation::I32Add, std::array { Type::I64 }, std::array { one, one });
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ResultType);
    }
    SECTION("an instruction whose type is not its first result's")
    {
        auto fixture = Fixture {};
        auto const one = fixture.i32(1);
        std::ignore = fixture.builder.emit(Operation::I32Add, I32Result, std::array { one, one });
        fixture.function.instruction(fixture.last()).type = Type::I64;
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ResultType);
    }
    SECTION("a branch whose two targets both miss an argument")
    {
        auto fixture = Fixture {};
        auto const condition = fixture.i32(1);
        auto const taken = fixture.builder.createBlock();
        auto const fallthrough = fixture.builder.createBlock();
        std::ignore = fixture.builder.addParameter(taken, Type::I32);
        std::ignore = fixture.builder.addParameter(fallthrough, Type::I32);
        fixture.builder.branch(condition, taken, {}, fallthrough, {});
        for (auto const block: { taken, fallthrough })
        {
            fixture.builder.switchTo(block);
            fixture.builder.ret({});
        }
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ArgumentCount);
    }
    SECTION("a handler whose clauses run past the catches")
    {
        auto fixture = Fixture {};
        std::ignore = fixture.function.addHandler(
            isoline::compiler::HandlerRecord { .labelDepth = 1, .clausesBegin = 0, .clausesCount = 1 });
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::HandlerOutOfOrder);
    }
}

TEST_CASE("Verifier.countdownIsStoredAtEveryTrapSite")
{
    // Every trap site (a trap, a trapIf, a MayTrap operation, a call) sees the live countdown stored, on
    // every path: after a poll, a store of its result; a call leaves the callee's stored.
    auto const trapIf = [](Fixture& fixture) {
        std::ignore =
            fixture.builder.emit(Operation::TrapIf,
                                 {},
                                 std::array { fixture.i32(1) },
                                 std::array { uint64_t { std::to_underlying(TrapCode::Unreachable) } });
        fixture.builder.ret({});
    };
    SECTION("a poll, then its result stored: accepted; not stored, or the old one stored: refused")
    {
        for (auto const store: { 0, 1, 2 })
        {
            INFO("store " << store);
            auto fixture = Fixture {};
            auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
            auto const next = poll(fixture, countdown);
            if (store == 1)
                storeCountdown(fixture, next);
            if (store == 2)
                storeCountdown(fixture, countdown);
            trapIf(fixture);
            if (store == 1)
                CHECK(verify(fixture.function).has_value());
            else
                CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
        }
    }
    SECTION("trapCountdown names the live countdown to the trap sites after it; a stale one is refused")
    {
        for (auto const named: { 0, 1 })
        {
            INFO((named == 0 ? "the poll's result" : "the countdown it replaced"));
            auto fixture = Fixture {};
            auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
            auto const next = poll(fixture, countdown);
            std::ignore = fixture.builder.emit(
                Operation::TrapCountdown, {}, std::array { named == 0 ? next : countdown });
            trapIf(fixture);
            if (named == 0)
                CHECK(verify(fixture.function).has_value());
            else
                CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
        }
    }
    SECTION("pollStored reads the stored countdown: after a poll, only once its result is stored")
    {
        for (auto const stored: { false, true })
        {
            INFO("stored " << stored);
            auto fixture = Fixture {};
            auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
            auto const next = poll(fixture, countdown);
            if (stored)
                storeCountdown(fixture, next);
            std::ignore =
                fixture.builder.emit(Operation::PollStored,
                                     {},
                                     {},
                                     std::array { uint64_t { std::to_underlying(PollSite::FunctionEntry) } });
            fixture.builder.ret({});
            if (stored)
                CHECK(verify(fixture.function).has_value());
            else
                CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
        }
    }
    SECTION("a call leaves the callee's countdown stored; storing the one from before the call is refused")
    {
        for (auto const storeStale: { false, true })
        {
            INFO("store the stale countdown " << storeStale);
            auto fixture = Fixture {};
            auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
            auto const polled = poll(fixture, countdown);
            storeCountdown(fixture, polled);
            std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
            if (storeStale)
                storeCountdown(fixture, polled);
            auto const divisor = fixture.i32(0);
            std::ignore =
                fixture.builder.emit(Operation::I32DivS, I32Result, std::array { divisor, divisor });
            fixture.builder.ret({});
            if (storeStale)
                CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
            else
                CHECK(verify(fixture.function).has_value());
        }
    }
    SECTION("a reload of the countdown is the live one: storing it is accepted")
    {
        auto fixture = Fixture {};
        std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
        storeCountdown(fixture, reloadCountdown(fixture));
        fixture.builder.trap(TrapCode::Unreachable);
        CHECK(verify(fixture.function).has_value());
    }
    SECTION("countdownPastEntry after a call is the live countdown, stored; after a poll it is refused")
    {
        // #42: it names the countdown a call of a callee that charges only its entry left in the state.
        for (auto const afterCall: { true, false })
        {
            INFO("after a call " << afterCall);
            auto fixture = Fixture {};
            auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
            auto const polled = poll(fixture, countdown);
            if (afterCall)
            {
                storeCountdown(fixture, polled);
                std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
            }
            auto const past = fixture.builder.emit(
                Operation::CountdownPastEntry, std::array { Type::I64 }, std::array { polled });
            // Stored as it is, and a trap site after it, which needs no store.
            storeCountdown(fixture, past[0]);
            trapIf(fixture);
            if (afterCall)
                CHECK(verify(fixture.function).has_value());
            else
                CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
        }
    }
    SECTION(
        "a loop whose back edge polls: its header's trap sites need a store; a merge needs every edge stored")
    {
        // entry -> header(c); header: [store?] trapIf ...; branch -> latch | exit; latch: poll -> header.
        for (auto const store: { false, true })
        {
            INFO("store " << store);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const countdown = builder.addParameter(fixture.entry, Type::I64);
            auto const condition = builder.addParameter(fixture.entry, Type::I32);
            auto const header = builder.createBlock();
            auto const latch = builder.createBlock();
            auto const exit = builder.createBlock();
            auto const carried = builder.addParameter(header, Type::I64);
            builder.jump(header, std::array { countdown });
            builder.switchTo(header);
            if (store)
                storeCountdown(fixture, carried);
            std::ignore = builder.emit(Operation::TrapIf,
                                       {},
                                       std::array { condition },
                                       std::array { uint64_t { std::to_underlying(TrapCode::Unreachable) } });
            builder.branch(condition, latch, {}, exit, {});
            builder.switchTo(latch);
            auto const next = poll(fixture, carried);
            builder.jump(header, std::array { next });
            builder.switchTo(exit);
            builder.ret({});
            if (store)
                CHECK(verify(fixture.function).has_value());
            else
                CHECK(refusal(fixture.function)
                      == VerifierError {
                          .code = VerifierErrorCode::CountdownNotStored, .block = header, .instruction = 1 });
        }
    }
    SECTION("the entry's countdown is the stored one, and a block no unstored edge enters keeps it")
    {
        auto fixture = Fixture {};
        auto const next = fixture.builder.createBlock();
        fixture.builder.jump(next, {});
        fixture.builder.switchTo(next);
        trapIf(fixture);
        CHECK(verify(fixture.function).has_value());
    }
}

TEST_CASE("Verifier.staleCountdownAcrossBlocks")
{
    // The live countdown is followed across blocks, through block parameters: a store in a successor of the
    // countdown a call or a poll in its predecessor superseded is refused, as it is within one block.
    auto const callThenJump = [](Fixture& fixture, ValueId polled) {
        storeCountdown(fixture, polled);
        std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
        auto const next = fixture.builder.createBlock();
        fixture.builder.jump(next, {});
        fixture.builder.switchTo(next);
    };
    SECTION("a call in block A, the pre-call countdown stored in block B: refused; a reload stored: accepted")
    {
        for (auto const storeStale: { false, true })
        {
            INFO("store the stale countdown " << storeStale);
            auto fixture = Fixture {};
            auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
            auto const polled = poll(fixture, countdown);
            callThenJump(fixture, polled);
            storeCountdown(fixture, storeStale ? polled : reloadCountdown(fixture));
            fixture.builder.trap(TrapCode::Unreachable);
            if (storeStale)
                CHECK(refusal(fixture.function)
                      == VerifierError { .code = VerifierErrorCode::CountdownNotStored,
                                         .block = BlockId { 1 },
                                         .instruction = fixture.last() - 1 });
            else
                CHECK(verify(fixture.function).has_value());
        }
    }
    SECTION("a call in block A, the countdown A started with stored in block B: refused")
    {
        // Nothing in A polled or reloaded: the entry's countdown is as stale after the call as a polled one.
        auto fixture = Fixture {};
        auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
        std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
        auto const next = fixture.builder.createBlock();
        fixture.builder.jump(next, {});
        fixture.builder.switchTo(next);
        storeCountdown(fixture, countdown);
        fixture.builder.trap(TrapCode::Unreachable);
        CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
    }
    SECTION("a poll in block A, the countdown it replaced stored in block B: refused")
    {
        for (auto const storeStale: { false, true })
        {
            INFO("store the stale countdown " << storeStale);
            auto fixture = Fixture {};
            auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
            auto const polled = poll(fixture, countdown);
            auto const next = fixture.builder.createBlock();
            fixture.builder.jump(next, {});
            fixture.builder.switchTo(next);
            storeCountdown(fixture, storeStale ? countdown : polled);
            fixture.builder.trap(TrapCode::Unreachable);
            if (storeStale)
                CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
            else
                CHECK(verify(fixture.function).has_value());
        }
    }
    SECTION("a loop: its header parameter is the live countdown, the one the loop was entered with is stale")
    {
        // entry -> header(c); header: store ?; trapIf; branch -> latch | exit; latch: poll -> header(next).
        for (auto const storeEntered: { false, true })
        {
            INFO("store the countdown the loop was entered with " << storeEntered);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const countdown = builder.addParameter(fixture.entry, Type::I64);
            auto const condition = builder.addParameter(fixture.entry, Type::I32);
            auto const header = builder.createBlock();
            auto const latch = builder.createBlock();
            auto const exit = builder.createBlock();
            auto const carried = builder.addParameter(header, Type::I64);
            builder.jump(header, std::array { countdown });
            builder.switchTo(header);
            storeCountdown(fixture, storeEntered ? countdown : carried);
            std::ignore = builder.emit(Operation::TrapIf,
                                       {},
                                       std::array { condition },
                                       std::array { uint64_t { std::to_underlying(TrapCode::Unreachable) } });
            builder.branch(condition, latch, {}, exit, {});
            builder.switchTo(latch);
            builder.jump(header, std::array { poll(fixture, carried) });
            builder.switchTo(exit);
            builder.ret({});
            if (storeEntered)
            {
                auto const refused = refusal(fixture.function);
                INFO(describe(refused));
                CHECK(refused.code == VerifierErrorCode::CountdownNotStored);
                CHECK(refused.block == header);
            }
            else
                CHECK(verify(fixture.function).has_value());
        }
    }
    SECTION("a merge: the parameter both edges pass their live countdown to is live, neither edge's value is")
    {
        // entry: poll; branch -> left | right; left: poll -> merge(a); right: poll -> merge(b); merge(m):
        // store.
        for (auto const stored: { 0, 1, 2 })
        {
            INFO("store " << stored);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const countdown = builder.addParameter(fixture.entry, Type::I64);
            auto const condition = builder.addParameter(fixture.entry, Type::I32);
            auto const left = builder.createBlock();
            auto const right = builder.createBlock();
            auto const merge = builder.createBlock();
            auto const merged = builder.addParameter(merge, Type::I64);
            auto const entryPolled = poll(fixture, countdown);
            storeCountdown(fixture, entryPolled);
            builder.branch(condition, left, {}, right, {});
            builder.switchTo(left);
            auto const leftPolled = poll(fixture, entryPolled);
            storeCountdown(fixture, leftPolled);
            builder.jump(merge, std::array { leftPolled });
            builder.switchTo(right);
            auto const rightPolled = poll(fixture, entryPolled);
            storeCountdown(fixture, rightPolled);
            builder.jump(merge, std::array { rightPolled });
            builder.switchTo(merge);
            auto const candidates = std::array { merged, countdown, entryPolled };
            storeCountdown(fixture, candidates[static_cast<std::size_t>(stored)]);
            builder.trap(TrapCode::Unreachable);
            if (stored == 0)
                CHECK(verify(fixture.function).has_value());
            else
                CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
        }
    }
    SECTION("a merge of an edge that polled and one that did not: the value the second passes is stale")
    {
        // entry: poll p; branch -> left | right; left: poll -> merge(a); right: -> merge(p); merge(m): store.
        for (auto const storeParameter: { false, true })
        {
            INFO("store the parameter " << storeParameter);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const countdown = builder.addParameter(fixture.entry, Type::I64);
            auto const condition = builder.addParameter(fixture.entry, Type::I32);
            auto const left = builder.createBlock();
            auto const right = builder.createBlock();
            auto const merge = builder.createBlock();
            auto const merged = builder.addParameter(merge, Type::I64);
            auto const polled = poll(fixture, countdown);
            storeCountdown(fixture, polled);
            builder.branch(condition, left, {}, right, {});
            builder.switchTo(left);
            auto const leftPolled = poll(fixture, polled);
            storeCountdown(fixture, leftPolled);
            builder.jump(merge, std::array { leftPolled });
            builder.switchTo(right);
            builder.jump(merge, std::array { polled });
            builder.switchTo(merge);
            storeCountdown(fixture, storeParameter ? merged : polled);
            builder.trap(TrapCode::Unreachable);
            if (storeParameter)
                CHECK(verify(fixture.function).has_value());
            else
                CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
        }
    }
    SECTION("a countdown passed to more parameters than are followed leaves its target unconstrained")
    {
        // entry: poll p; jump -> next(p, p, p, p, p); next: store its last parameter. Following four values,
        // the verifier gives up on the fifth rather than refuse a store of it.
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const countdown = builder.addParameter(fixture.entry, Type::I64);
        auto const next = builder.createBlock();
        auto parameters = std::vector<ValueId> {};
        for ([[maybe_unused]] auto const position: std::views::iota(0, 5))
            parameters.push_back(builder.addParameter(next, Type::I64));
        auto const polled = poll(fixture, countdown);
        storeCountdown(fixture, polled);
        builder.jump(next, std::vector<ValueId>(parameters.size(), polled));
        builder.switchTo(next);
        storeCountdown(fixture, parameters.back());
        builder.trap(TrapCode::Unreachable);
        CHECK(verify(fixture.function).has_value());
    }
    SECTION("edges that agree: their value and the parameter it is passed to are both live")
    {
        // entry: poll; branch -> merge(p) | merge(p); merge(m): store p or m, both accepted.
        for (auto const storeParameter: { false, true })
        {
            INFO("store the parameter " << storeParameter);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const countdown = builder.addParameter(fixture.entry, Type::I64);
            auto const condition = builder.addParameter(fixture.entry, Type::I32);
            auto const merge = builder.createBlock();
            auto const merged = builder.addParameter(merge, Type::I64);
            auto const polled = poll(fixture, countdown);
            builder.branch(condition, merge, std::array { polled }, merge, std::array { polled });
            builder.switchTo(merge);
            storeCountdown(fixture, storeParameter ? merged : polled);
            builder.trap(TrapCode::Unreachable);
            CHECK(verify(fixture.function).has_value());
        }
    }
}

TEST_CASE("Verifier.guardedAddressesStayInTheirStretch")
{
    // A guarded pointer addresses the storage its guard saw: no operation that may grow or move a memory
    // (a call, a stub, a poll, whose observer is host code) may lie between the guard and a use of it, on any
    // path. storeContext moves nothing.
    auto const loadFrom = [](Fixture& fixture, ValueId address) {
        std::ignore = fixture.builder.emit(Operation::Load,
                                           std::array { Type::I64 },
                                           std::array { address },
                                           loadOf(8, Extension::Zero, Type::I64));
    };
    SECTION("an operation between the check and its load")
    {
        struct Between
        {
            std::string_view name;
            std::function<void(Fixture&)> emit;
            bool refused;
        };
        auto const cases = std::vector<Between> {
            { "nothing", [](Fixture&) {}, false },
            { "a call",
              [](Fixture& f) {
                  std::ignore = f.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
              },
              true },
            { "a stub",
              [](Fixture& f) {
                  std::ignore = f.builder.emit(Operation::CallStub, {}, {}, std::array { uint64_t { 0 } });
              },
              true },
            { "a poll",
              [](Fixture& f) {
                  auto const polled = poll(f, reloadCountdown(f));
                  storeCountdown(f, polled);
              },
              true },
            { "a stored countdown", [](Fixture& f) { storeCountdown(f, reloadCountdown(f)); }, false },
        };
        for (auto const& entry: cases)
        {
            INFO(entry.name);
            auto fixture = Fixture {};
            auto const address = guardedAddress(fixture);
            entry.emit(fixture);
            loadFrom(fixture, address);
            fixture.builder.ret({});
            if (entry.refused)
                CHECK(refusal(fixture.function).code == VerifierErrorCode::AddressAcrossMemoryMotion);
            else
                CHECK(verify(fixture.function).has_value());
        }
    }
    SECTION("across blocks: a merge where one edge called is a new stretch; a block only a quiet edge enters "
            "is not")
    {
        // entry: check; branch -> calls | quiet; calls: call -> merge; quiet: [load] -> merge; merge: [load].
        for (auto const loadAtMerge: { false, true })
        {
            INFO("load at the merge " << loadAtMerge);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const condition = builder.addParameter(fixture.entry, Type::I32);
            auto const address = guardedAddress(fixture);
            auto const calls = builder.createBlock();
            auto const quiet = builder.createBlock();
            auto const merge = builder.createBlock();
            builder.branch(condition, calls, {}, quiet, {});
            builder.switchTo(calls);
            std::ignore = builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
            builder.jump(merge, {});
            builder.switchTo(quiet);
            if (!loadAtMerge)
                loadFrom(fixture, address);
            builder.jump(merge, {});
            builder.switchTo(merge);
            if (loadAtMerge)
                loadFrom(fixture, address);
            builder.ret({});
            if (loadAtMerge)
                CHECK(refusal(fixture.function).code == VerifierErrorCode::AddressAcrossMemoryMotion);
            else
                CHECK(verify(fixture.function).has_value());
        }
    }
    SECTION("an in-bounds address used after a call")
    {
        auto fixture = Fixture {};
        auto const address = fixture.builder.emit(Operation::InBoundsAddress,
                                                  std::array { Type::Pointer },
                                                  std::array { baseOf(fixture, 0) },
                                                  std::array<uint64_t, 3> { 0, 0, 8 })[0];
        std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
        loadFrom(fixture, address);
        fixture.builder.ret({});
        auto const minimums = std::array { uint64_t { 65'536 } };
        auto const refused = verify(fixture.function, minimums);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == VerifierErrorCode::AddressAcrossMemoryMotion);
    }
}

TEST_CASE("Verifier.memoryGuardsTakeTheirMemorysBase")
{
    // checkMemory and inBoundsAddress add their offset to their memory's base: memory 0's context value or
    // memoryBase of the memory, directly or through block parameters every edge passes one to.
    auto const checkOf = [](Fixture& fixture, ValueId base, uint64_t memory) {
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const bound = fixture.builder.addParameter(fixture.entry, Type::I64);
        std::ignore = fixture.builder.emit(Operation::CheckMemory,
                                           std::array { Type::Pointer },
                                           std::array { index, base, bound },
                                           std::array<uint64_t, 3> { memory, 0, 4 });
    };
    SECTION("its own memory's base, memory 0's or another's: accepted")
    {
        for (auto const memory: { uint64_t { 0 }, uint64_t { 3 } })
        {
            auto fixture = Fixture {};
            checkOf(fixture, baseOf(fixture, memory), memory);
            fixture.builder.ret({});
            CHECK(verify(fixture.function).has_value());
        }
    }
    SECTION("a parameter of the entry, or another memory's base: refused")
    {
        auto parameter = Fixture {};
        checkOf(parameter, parameter.builder.addParameter(parameter.entry, Type::Pointer), 0);
        parameter.builder.ret({});
        CHECK(refusal(parameter.function).code == VerifierErrorCode::UnguardedAddress);
        auto other = Fixture {};
        checkOf(other, baseOf(other, 1), 0);
        other.builder.ret({});
        CHECK(refusal(other.function).code == VerifierErrorCode::UnguardedAddress);
    }
    SECTION(
        "through a merge: accepted when both edges pass memory 0's base, refused when one passes another's")
    {
        for (auto const mixed: { false, true })
        {
            INFO("mixed " << mixed);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const condition = builder.addParameter(fixture.entry, Type::I32);
            auto const left = builder.createBlock();
            auto const right = builder.createBlock();
            auto const merge = builder.createBlock();
            auto const merged = builder.addParameter(merge, Type::Pointer);
            builder.branch(condition, left, {}, right, {});
            builder.switchTo(left);
            builder.jump(merge, std::array { baseOf(fixture, 0) });
            builder.switchTo(right);
            builder.jump(merge, std::array { baseOf(fixture, mixed ? 1 : 0) });
            builder.switchTo(merge);
            checkOf(fixture, merged, 0);
            builder.ret({});
            if (mixed)
                CHECK(refusal(fixture.function).code == VerifierErrorCode::UnguardedAddress);
            else
                CHECK(verify(fixture.function).has_value());
        }
    }
    SECTION("an in-bounds address of another memory's base: refused")
    {
        auto fixture = Fixture {};
        std::ignore = fixture.builder.emit(Operation::InBoundsAddress,
                                           std::array { Type::Pointer },
                                           std::array { baseOf(fixture, 1) },
                                           std::array<uint64_t, 3> { 0, 0, 8 });
        fixture.builder.ret({});
        auto const minimums = std::array { uint64_t { 65'536 }, uint64_t { 65'536 } };
        auto const refused = verify(fixture.function, minimums);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == VerifierErrorCode::UnguardedAddress);
    }
}

TEST_CASE("Verifier.everyMemoryMotionRowIsPinned")
{
    // MemoryMotionTable as it must read, hard-coded: every call (direct, indirect, by reference, import,
    // stub) and every poll may run code that grows or moves a memory; nothing else does, storeContext,
    // trapCountdown, the frame's charge and release, an inline allocation's reserveObject and reserveArray,
    // and an inline array.copy's copyArrayInline included (they run no code, or only move GC heap bytes). A
    // wrong row in the shared table fails here, where the pass and the verifier, which both read it, would
    // agree with it.
    using isoline::compiler::intermediate::MemoryMotion;
    using isoline::compiler::intermediate::memoryMotionOf;
    // A call, a poll, and every Atomic instruction: another agent's grow becomes visible at it (D4). A GC
    // allocation and a bulk array operation are calls of a stub, which polls (P20b, D5).
    auto const moves = std::set<Operation> { Operation::Call,
                                             Operation::CallIndirect,
                                             Operation::CallReference,
                                             Operation::CallImport,
                                             Operation::CallStub,
                                             Operation::AllocateStruct,
                                             Operation::AllocateArray,
                                             Operation::BulkArray,
                                             Operation::Poll,
                                             Operation::PollCountdown,
                                             Operation::PollStored,
                                             Operation::AtomicLoad,
                                             Operation::AtomicStore,
                                             Operation::AtomicReadModifyWrite,
                                             Operation::AtomicCompareExchange,
                                             Operation::Fence,
                                             Operation::SharedMemorySize };
    for (auto const& row: isoline::compiler::intermediate::OperationTable)
    {
        INFO(isoline::compiler::intermediate::nameOf(row.operation));
        CHECK((memoryMotionOf(row.operation) == MemoryMotion::MayMove) == moves.contains(row.operation));
    }

    // And the verifier refuses a use across each one it can be given without a dispatch row.
    struct Between
    {
        Operation operation;
        std::vector<uint64_t> immediates;
    };
    for (auto const& between:
         { Between { Operation::CallImport, { 0 } },
           Between { Operation::PollStored, { std::to_underlying(PollSite::FunctionEntry) } } })
    {
        INFO(isoline::compiler::intermediate::nameOf(between.operation));
        auto fixture = Fixture {};
        auto const address = guardedAddress(fixture);
        std::ignore = fixture.builder.emit(between.operation, {}, {}, between.immediates);
        std::ignore = fixture.builder.emit(Operation::Load,
                                           std::array { Type::I64 },
                                           std::array { address },
                                           loadOf(8, Extension::Zero, Type::I64));
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::AddressAcrossMemoryMotion);
    }
}

TEST_CASE("Verifier.remainingCountdownAndStretchPaths")
{
    SECTION("a call after a poll whose countdown is not stored")
    {
        auto fixture = Fixture {};
        auto const countdown = fixture.builder.addParameter(fixture.entry, Type::I64);
        std::ignore = poll(fixture, countdown);
        std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::CountdownNotStored);
    }
    SECTION("a block no edge enters has no stretch: its loads are not held to one")
    {
        auto fixture = Fixture {};
        auto const address = guardedAddress(fixture);
        std::ignore = fixture.builder.emit(Operation::Load,
                                           std::array { Type::I64 },
                                           std::array { address },
                                           loadOf(8, Extension::Zero, Type::I64));
        fixture.builder.ret({});
        auto const unreached = fixture.builder.createBlock();
        fixture.builder.switchTo(unreached);
        fixture.builder.ret({});
        CHECK(verify(fixture.function).has_value());
    }
    SECTION("a use read before its guard's own row: a guard short of immediates, a guardAddress of nothing")
    {
        // The entry jumps to the guard's block (a later ID) through the use's block (an earlier ID), which
        // the verifier reads first: the guard's row is read before its own check refuses it.
        for (auto const shape: { 0, 1 })
        {
            INFO("shape " << shape);
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            auto const index = builder.addParameter(fixture.entry, Type::I32);
            auto const bound = builder.addParameter(fixture.entry, Type::I64);
            auto const base = baseOf(fixture, 0);
            auto const use = builder.createBlock();
            auto const guard = builder.createBlock();
            builder.jump(guard, {});
            builder.switchTo(guard);
            auto const checked = shape == 0 ? builder.emit(Operation::CheckMemory,
                                                           std::array { Type::Pointer },
                                                           std::array { index, base, bound },
                                                           {})[0]
                                            : builder.emit(Operation::GuardAddress,
                                                           std::array { Type::Pointer },
                                                           {},
                                                           std::array<uint64_t, 1> { 0 })[0];
            builder.jump(use, {});
            builder.switchTo(use);
            std::ignore = builder.emit(Operation::Load,
                                       std::array { Type::I64 },
                                       std::array { checked },
                                       loadOf(8, Extension::Zero, Type::I64));
            builder.ret({});
            CHECK_FALSE(verify(fixture.function).has_value());
        }
    }
}

TEST_CASE("Verifier.remainingRowAndCountdownBranches")
{
    SECTION("results and immediates past their pools")
    {
        for (auto const field: { 0, 1 })
        {
            INFO((field == 0 ? "results" : "immediates"));
            auto fixture = Fixture {};
            auto const one = fixture.i32(1);
            std::ignore = fixture.builder.emit(Operation::I32Add, I32Result, std::array { one, one });
            fixture.builder.ret({});
            if (field == 0)
                fixture.function.instruction(1).results = { .begin = std::numeric_limits<uint32_t>::max(),
                                                            .count = 1 };
            else
                fixture.function.instruction(0).immediates = { .begin = std::numeric_limits<uint32_t>::max(),
                                                               .count = 1 };
            CHECK(refusal(fixture.function).code == VerifierErrorCode::RangeOutOfBounds);
        }
    }
    SECTION("a safepoint naming a handler the function does not have")
    {
        // Its innermost try_table is one of the function's handler records, or none: a call naming handler 0
        // of a function with no handler record is refused.
        auto fixture = Fixture {};
        std::ignore = fixture.builder.emitSafepoint(Operation::Call,
                                                    {},
                                                    {},
                                                    std::array { uint64_t { 0 } },
                                                    SafepointSite { .labelDepth = 0, .handler = 0 },
                                                    {},
                                                    {});
        fixture.builder.ret({});
        REQUIRE(fixture.function.handlers().empty());
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ImmediateValue);
    }
    SECTION("an access size that is a power of two past its field's maximum")
    {
        auto fixture = Fixture {};
        auto const address = guardedAddress(fixture);
        std::ignore = fixture.builder.emit(Operation::Load,
                                           std::array { Type::I64 },
                                           std::array { address },
                                           loadOf(16, Extension::Zero, Type::I64));
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ImmediateValue);
    }
    SECTION("a loop that passes its countdown unchanged on the back edge keeps it live")
    {
        // entry: reload c0 -> header(c0); header(c): store c; trapIf; branch -> latch | exit; latch ->
        // header(c): the back edge passes the header's own parameter, which is already the live countdown
        // there.
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        auto const condition = builder.addParameter(fixture.entry, Type::I32);
        // A reload makes the live countdown known (the entry's own is unconstrained).
        auto const countdown = reloadCountdown(fixture);
        auto const header = builder.createBlock();
        auto const latch = builder.createBlock();
        auto const exit = builder.createBlock();
        auto const carried = builder.addParameter(header, Type::I64);
        builder.jump(header, std::array { countdown });
        builder.switchTo(header);
        storeCountdown(fixture, carried);
        std::ignore = builder.emit(Operation::TrapIf,
                                   {},
                                   std::array { condition },
                                   std::array { uint64_t { std::to_underlying(TrapCode::Unreachable) } });
        builder.branch(condition, latch, {}, exit, {});
        builder.switchTo(latch);
        builder.jump(header, std::array { carried });
        builder.switchTo(exit);
        storeCountdown(fixture, carried);
        builder.ret({});
        CHECK(verify(fixture.function).has_value());
    }
}

TEST_CASE("Verifier.guardPageGuardsServeAccessesOnly")
{
    // A guard-page guard (checkMemoryIndex, clampAddress, unguardedAddress) guards a 32-bit memory of 64 KiB
    // pages by its I32 index, with an offset + size within the largest guard; a load or store takes its
    // pointer, guardAddress never: its 0 + offset would be a guest-chosen address. Each refusal below is
    // checked with memory 0's page size given, so that it is refused for its own reason.
    auto const refusedWith = [](Function const& function, uint8_t pageSizeLog2) {
        auto const pageSizes = std::array { pageSizeLog2 };
        auto const verified = verify(function, {}, pageSizes);
        return verified ? std::optional<VerifierErrorCode> {} : std::optional { verified.error().code };
    };
    auto const unguarded = std::optional { VerifierErrorCode::UnguardedAddress };
    auto const guardOf = [](Fixture& fixture, Operation operation, Type indexType, uint64_t offset) {
        auto const index = fixture.builder.addParameter(fixture.entry, indexType);
        auto const base = baseOf(fixture, 0);
        auto const bound = fixture.builder.addParameter(fixture.entry, Type::I64);
        auto operands = operation == Operation::UnguardedAddress ? std::vector { index, base }
                                                                 : std::vector { index, base, bound };
        // clampAddress takes the selected index of a dominating checkMemoryIndex of its memory and index.
        if (operation == Operation::ClampAddress)
            operands[2] = fixture.builder.emit(Operation::CheckMemoryIndex,
                                               std::array { Type::Pointer },
                                               std::array { index, base, bound },
                                               std::array<uint64_t, 3> { 0, 0, 4 })[0];
        return fixture.builder.emit(
            operation, std::array { Type::Pointer }, operands, std::array<uint64_t, 3> { 0, offset, 4 })[0];
    };
    auto const largest = isoline::runtime::MaximumGuardBytes - 4;
    for (auto const operation:
         { Operation::CheckMemoryIndex, Operation::ClampAddress, Operation::UnguardedAddress })
    {
        INFO(isoline::compiler::intermediate::nameOf(operation));
        SECTION("loaded and stored through: accepted")
        {
            auto fixture = Fixture {};
            auto const address = guardOf(fixture, operation, Type::I32, largest);
            auto const value = fixture.builder.emit(Operation::Load,
                                                    std::array { Type::I32 },
                                                    std::array { address },
                                                    loadOf(4, Extension::Zero, Type::I32))[0];
            std::ignore = fixture.builder.emit(
                Operation::Store, {}, std::array { address, value }, std::array<uint64_t, 2> { 0, 4 });
            fixture.builder.ret({});
            CHECK_FALSE(refusedWith(fixture.function, isoline::binary::DefaultPageSizeLog2).has_value());
            // A memory of 1-byte pages is checked explicitly (spec §7), and a verifier that was given no page
            // size admits no guard-page guard at all.
            CHECK(refusedWith(fixture.function, 0) == unguarded);
            CHECK(refusal(fixture.function).code == VerifierErrorCode::UnguardedAddress);
        }
        SECTION("moved by guardAddress: refused")
        {
            auto fixture = Fixture {};
            auto const address = guardOf(fixture, operation, Type::I32, 0);
            auto const moved = fixture.builder.emit(Operation::GuardAddress,
                                                    std::array { Type::Pointer },
                                                    std::array { address },
                                                    std::array<uint64_t, 1> { 0 })[0];
            std::ignore = fixture.builder.emit(Operation::Load,
                                               std::array { Type::I32 },
                                               std::array { moved },
                                               loadOf(4, Extension::Zero, Type::I32));
            fixture.builder.ret({});
            CHECK(refusedWith(fixture.function, isoline::binary::DefaultPageSizeLog2) == unguarded);
        }
        SECTION("an offset past the largest guard, or a 64-bit index: refused")
        {
            auto past = Fixture {};
            std::ignore = guardOf(past, operation, Type::I32, largest + 1);
            past.builder.ret({});
            CHECK(refusedWith(past.function, isoline::binary::DefaultPageSizeLog2) == unguarded);
            auto wide = Fixture {};
            std::ignore = guardOf(wide, operation, Type::I64, 0);
            wide.builder.ret({});
            CHECK(refusedWith(wide.function, isoline::binary::DefaultPageSizeLog2) == unguarded);
        }
    }
}

TEST_CASE("Verifier.aContainedCheckReliesOnTheLayoutAsGuardPageGuardsDo")
{
    // checkMemoryContained selects nothing, relying on the layout's reservation and guard to contain every
    // address it can form: the verifier holds it to what a layout can contain, as it holds a guard-page guard
    // (a 32-bit memory of 64 KiB pages, by its I32 index, offset + size within the largest guard). It never
    // faults, so guardAddress may move its pointer, as it moves checkMemory's.
    auto const refusedWith = [](Function const& function, uint8_t pageSizeLog2) {
        auto const pageSizes = std::array { pageSizeLog2 };
        auto const verified = verify(function, {}, pageSizes);
        return verified ? std::optional<VerifierErrorCode> {} : std::optional { verified.error().code };
    };
    auto const unguarded = std::optional { VerifierErrorCode::UnguardedAddress };
    auto const containedOf = [](Fixture& fixture, Type indexType, uint64_t offset) {
        auto const index = fixture.builder.addParameter(fixture.entry, indexType);
        auto const base = baseOf(fixture, 0);
        auto const bound = fixture.builder.addParameter(fixture.entry, Type::I64);
        return fixture.builder.emit(Operation::CheckMemoryContained,
                                    std::array { Type::Pointer },
                                    std::array { index, base, bound },
                                    std::array<uint64_t, 3> { 0, offset, 8 })[0];
    };
    auto const largest = isoline::runtime::MaximumGuardBytes - 8;
    {
        auto fixture = Fixture {};
        auto const address = containedOf(fixture, Type::I32, largest);
        auto const value = fixture.builder.emit(Operation::Load,
                                                std::array { Type::I32 },
                                                std::array { address },
                                                loadOf(4, Extension::Zero, Type::I32))[0];
        auto const moved = fixture.builder.emit(Operation::GuardAddress,
                                                std::array { Type::Pointer },
                                                std::array { address },
                                                std::array<uint64_t, 1> { 4 })[0];
        std::ignore = fixture.builder.emit(
            Operation::Store, {}, std::array { moved, value }, std::array<uint64_t, 2> { 0, 4 });
        fixture.builder.ret({});
        CHECK_FALSE(refusedWith(fixture.function, isoline::binary::DefaultPageSizeLog2).has_value());
        CHECK(refusedWith(fixture.function, 0) == unguarded);
        CHECK(refusal(fixture.function).code == VerifierErrorCode::UnguardedAddress);
    }
    auto past = Fixture {};
    std::ignore = containedOf(past, Type::I32, largest + 1);
    past.builder.ret({});
    CHECK(refusedWith(past.function, isoline::binary::DefaultPageSizeLog2) == unguarded);
    auto wide = Fixture {};
    std::ignore = containedOf(wide, Type::I64, 0);
    wide.builder.ret({});
    CHECK(refusedWith(wide.function, isoline::binary::DefaultPageSizeLog2) == unguarded);
}

TEST_CASE("Verifier.clampAddressTakesTheIndexOfASelectingGuard")
{
    // clampAddress has no compare and no select of its own: its index is the one a dominating guard of the
    // same memory and index selected. A guard that selects nothing (unguardedAddress), another index's,
    // another memory's or something that is no guard is refused.
    auto const pageSizes =
        std::array { isoline::binary::DefaultPageSizeLog2, isoline::binary::DefaultPageSizeLog2 };
    auto const verdictOf = [&](Function const& function) {
        auto const verified = verify(function, {}, pageSizes);
        return verified ? std::optional<VerifierErrorCode> {} : std::optional { verified.error().code };
    };
    enum class Dominating : uint8_t
    {
        CheckMemoryIndex,
        ClampAddress,
        UnguardedAddress,
        OtherIndex,
        OtherMemory,
        Parameter,
    };
    for (auto const dominating: { Dominating::CheckMemoryIndex,
                                  Dominating::ClampAddress,
                                  Dominating::UnguardedAddress,
                                  Dominating::OtherIndex,
                                  Dominating::OtherMemory,
                                  Dominating::Parameter })
    {
        INFO("dominating " << static_cast<int>(dominating));
        auto fixture = Fixture {};
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const other = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const pointer = fixture.builder.addParameter(fixture.entry, Type::Pointer);
        auto const base = baseOf(fixture, 0);
        auto const bound = fixture.builder.addParameter(fixture.entry, Type::I64);
        auto const otherBase = baseOf(fixture, 1);
        auto const guard =
            [&](Operation operation, ValueId guarded, std::span<ValueId const> rest, uint64_t memory = 0) {
                auto operands = std::vector { guarded, memory == 0 ? base : otherBase };
                operands.insert(operands.end(), rest.begin(), rest.end());
                return fixture.builder.emit(operation,
                                            std::array { Type::Pointer },
                                            operands,
                                            std::array<uint64_t, 3> { memory, 0, 4 })[0];
            };
        auto const checked = guard(Operation::CheckMemoryIndex,
                                   dominating == Dominating::OtherIndex ? other : index,
                                   std::array { bound },
                                   dominating == Dominating::OtherMemory ? 1 : 0);
        auto const taken = [&] {
            switch (dominating)
            {
                case Dominating::ClampAddress:
                    return guard(Operation::ClampAddress, index, std::array { checked });
                case Dominating::UnguardedAddress:
                    return guard(Operation::UnguardedAddress, index, std::span<ValueId const> {});
                case Dominating::Parameter: return pointer;
                case Dominating::CheckMemoryIndex:
                case Dominating::OtherIndex:
                case Dominating::OtherMemory: break;
            }
            return checked;
        }();
        auto const clamped = guard(Operation::ClampAddress, index, std::array { taken });
        std::ignore = fixture.builder.emit(Operation::Load,
                                           std::array { Type::I32 },
                                           std::array { clamped },
                                           loadOf(4, Extension::Zero, Type::I32));
        fixture.builder.ret({});
        auto const accepted =
            dominating == Dominating::CheckMemoryIndex || dominating == Dominating::ClampAddress;
        CHECK(verdictOf(fixture.function)
              == (accepted ? std::optional<VerifierErrorCode> {}
                           : std::optional { VerifierErrorCode::UnguardedAddress }));
    }
}

TEST_CASE("Verifier.clampAddressRefusesADominatingGuardWithoutItsOperands")
{
    // Operands are checked in block order, so a dominating guard in a later block is read before its own
    // operand count was: one with none names no index to compare, and is refused rather than read past.
    auto const pageSizes = std::array { isoline::binary::DefaultPageSizeLog2 };
    auto fixture = Fixture {};
    auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
    auto const base = baseOf(fixture, 0);
    auto const early = fixture.builder.createBlock();
    auto const late = fixture.builder.createBlock();
    fixture.builder.jump(late, {});
    fixture.builder.switchTo(late);
    auto const checked = fixture.builder.emit(Operation::CheckMemoryIndex,
                                              std::array { Type::Pointer },
                                              std::span<ValueId const> {},
                                              std::array<uint64_t, 3> { 0, 0, 4 })[0];
    fixture.builder.jump(early, {});
    fixture.builder.switchTo(early);
    auto const clamped = fixture.builder.emit(Operation::ClampAddress,
                                              std::array { Type::Pointer },
                                              std::array { index, base, checked },
                                              std::array<uint64_t, 3> { 0, 0, 4 })[0];
    std::ignore = fixture.builder.emit(Operation::Load,
                                       std::array { Type::I32 },
                                       std::array { clamped },
                                       loadOf(4, Extension::Zero, Type::I32));
    fixture.builder.ret({});
    auto const verified = verify(fixture.function, {}, pageSizes);
    REQUIRE_FALSE(verified.has_value());
    CHECK(verified.error().code == VerifierErrorCode::UnguardedAddress);
    CHECK(verified.error().block == early);
}

TEST_CASE("Verifier.aTailCallComesRightAfterLeaveFrame")
{
    // P5b Decision D7: every tail-call terminator comes right after leaveFrame, a removed instruction between
    // them aside; anything else between is refused at the terminator.
    auto const leaveFrame = [](Fixture& fixture) {
        std::ignore = fixture.builder.emit(Operation::LeaveFrame, {}, {}, std::array { uint64_t { 1 } });
    };
    {
        auto fixture = Fixture {};
        leaveFrame(fixture);
        auto const removed = fixture.function.instructionCount();
        leaveFrame(fixture);
        fixture.function.remove(removed);
        std::ignore = fixture.builder.emit(Operation::ReturnCall, {}, {}, std::array { uint64_t { 0 } });
        auto const verified = verify(fixture.function);
        INFO((verified ? std::string {} : describe(verified.error())));
        CHECK(verified.has_value());
    }
    for (auto const operation: isoline::compiler::intermediate::FrameReleasingTerminators)
    {
        INFO(isoline::compiler::intermediate::nameOf(operation));
        auto fixture = Fixture {};
        auto operands = std::vector<ValueId> {};
        if (operation != Operation::ReturnCall)
            operands.push_back(fixture.builder.addParameter(fixture.entry, Type::Pointer));
        auto const immediates = operation == Operation::ReturnCallIndirect ? std::vector<uint64_t> { 0, 0 }
                                                                           : std::vector<uint64_t> { 0 };
        leaveFrame(fixture);
        std::ignore = fixture.i32(1);
        std::ignore = fixture.builder.emit(operation, {}, operands, immediates);
        CHECK(refusal(fixture.function).code == VerifierErrorCode::FrameNotReleased);
    }
}

TEST_CASE("Verifier.holdsVectorImmediatesToTheirLanes")
{
    // P5b Task 18's immediates: a lane lies within the vector by its width, a lane's width is a word at the
    // most, a vector load reads its form's bytes, and canonicalizeNanVector names a float lane type.
    struct Case
    {
        std::string_view name;
        Operation operation;
        std::array<Type, 1> result;
        std::vector<uint64_t> immediates;
        bool valid;
    };
    using isoline::compiler::intermediate::VectorLoad;
    auto const lanes = [](Type type) {
        return uint64_t { std::to_underlying(type) };
    };
    auto const load = [](VectorLoad form) {
        return uint64_t { std::to_underlying(form) };
    };
    auto const cases = std::to_array<Case>({
        { "i8 lane 15", Operation::ExtractLane, { Type::I32 }, { 15, 1, 1, lanes(Type::I32) }, true },
        { "i16 lane 8", Operation::ExtractLane, { Type::I32 }, { 8, 2, 0, lanes(Type::I32) }, false },
        { "f64 lane 1", Operation::ExtractLane, { Type::F64 }, { 1, 8, 0, lanes(Type::F64) }, true },
        { "f64 lane 2", Operation::ExtractLane, { Type::F64 }, { 2, 8, 0, lanes(Type::F64) }, false },
        { "a lane wider than a word",
          Operation::ExtractLane,
          { Type::I32 },
          { 0, 16, 0, lanes(Type::I32) },
          false },
        { "plain load of 16",
          Operation::LoadVector,
          { Type::V128 },
          { 0, 16, load(VectorLoad::Plain) },
          true },
        { "plain load of 8",
          Operation::LoadVector,
          { Type::V128 },
          { 0, 8, load(VectorLoad::Plain) },
          false },
        { "zero32 load of 4",
          Operation::LoadVector,
          { Type::V128 },
          { 0, 4, load(VectorLoad::Zero32) },
          true },
        { "f32 lanes", Operation::CanonicalizeNanVector, { Type::V128 }, { lanes(Type::F32) }, true },
        { "i32 lanes", Operation::CanonicalizeNanVector, { Type::V128 }, { lanes(Type::I32) }, false },
    });
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto fixture = Fixture {};
        auto const vector = fixture.builder.addParameter(fixture.entry, Type::V128);
        auto operand = vector;
        if (entry.operation == Operation::LoadVector)
        {
            auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
            auto const base = baseOf(fixture, 0);
            auto const bound = fixture.builder.addParameter(fixture.entry, Type::I64);
            operand = fixture.builder.emit(Operation::CheckMemory,
                                           std::array { Type::Pointer },
                                           std::array { index, base, bound },
                                           std::array<uint64_t, 3> { 0, 0, 16 })[0];
        }
        std::ignore =
            fixture.builder.emit(entry.operation, entry.result, std::array { operand }, entry.immediates);
        fixture.builder.ret({});
        auto const verified = verify(fixture.function);
        CHECK(verified.has_value() == entry.valid);
        if (!entry.valid && !verified)
            CHECK(verified.error().code == VerifierErrorCode::ImmediateValue);
    }
}

TEST_CASE("Verifier.exceptionEdgeArgumentsMatch")
{
    // A call's exception edges pass their landing pads' parameters as a branch passes its target's: as many
    // arguments as parameters, each of its parameter's type; its roots are references; and its own operands,
    // roots and edges' arguments are told apart by the counts its immediates hold.
    enum class Passed : uint8_t
    {
        Matching, ///< An I32 for the pad's I32.
        Fewer,    ///< None.
        Mistyped, ///< An I64.
    };
    auto const verified = [](Passed passed) {
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        std::ignore = fixture.function.addHandler(
            isoline::compiler::HandlerRecord { .labelDepth = 1, .clausesBegin = 0, .clausesCount = 1 });
        fixture.function.addCatch(
            isoline::compiler::CatchRecord { .kind = isoline::binary::CatchKind::CatchAll });
        auto const pad = builder.createBlock();
        auto const after = builder.createBlock();
        auto const parameter = builder.addParameter(pad, Type::I32);
        builder.switchTo(pad);
        builder.ret({});
        builder.switchTo(after);
        builder.ret({});
        builder.switchTo(fixture.entry);
        auto const argument = fixture.i32(5);
        auto const wide = builder.emit(Operation::I64Const, std::array { Type::I64 }, {}, constant(9))[0];
        auto const reference = builder.emit(Operation::RefNull, std::array { Type::Ref }, {}, constant(0))[0];
        auto const one = std::array { argument };
        auto const mistyped = std::array { wide };
        auto arguments = std::span<ValueId const> {};
        switch (passed)
        {
            case Passed::Matching: arguments = one; break;
            case Passed::Mistyped: arguments = mistyped; break;
            case Passed::Fewer: break;
        }
        auto const edges = std::array { BranchTo { .block = pad, .arguments = arguments } };
        auto const roots = std::array { reference };
        std::ignore = builder.emitSafepoint(Operation::Call,
                                            {},
                                            std::array { argument },
                                            std::array { uint64_t { 0 } },
                                            SafepointSite { .opaqueCount = 1, .labelDepth = 1, .handler = 0 },
                                            roots,
                                            edges);
        builder.jump(after, {});
        std::ignore = parameter;
        return verify(fixture.function);
    };
    CHECK(verified(Passed::Matching).has_value());
    auto const fewer = verified(Passed::Fewer);
    REQUIRE_FALSE(fewer.has_value());
    CHECK(fewer.error().code == VerifierErrorCode::ArgumentCount);
    auto const mistyped = verified(Passed::Mistyped);
    REQUIRE_FALSE(mistyped.has_value());
    CHECK(mistyped.error().code == VerifierErrorCode::ArgumentType);

    // A root that is no reference is refused as an operand of the wrong type.
    auto fixture = Fixture {};
    auto const number = fixture.i32(1);
    std::ignore = fixture.builder.emitSafepoint(
        Operation::Call, {}, {}, std::array { uint64_t { 0 } }, SafepointSite {}, std::array { number }, {});
    fixture.builder.ret({});
    auto const refused = verify(fixture.function);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == VerifierErrorCode::OperandType);
}

TEST_CASE("Verifier.landingPadSeesNoCallResult")
{
    // A call with exception edges defines its results on its normal path only: its landing pad, though the
    // call's block dominates it, may not use them, as the exception path never wrote them (P5b Decision D15).
    // The pad may use what dominates the call; the normal path the results.
    enum class PadReturns : uint8_t
    {
        Before, ///< A value defined before the call.
        Result, ///< The call's result.
    };
    auto const verified = [](PadReturns returned) {
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        std::ignore = fixture.function.addHandler(
            isoline::compiler::HandlerRecord { .labelDepth = 1, .clausesBegin = 0, .clausesCount = 1 });
        fixture.function.addCatch(
            isoline::compiler::CatchRecord { .kind = isoline::binary::CatchKind::CatchAll });
        auto const pad = builder.createBlock();
        auto const after = builder.createBlock();
        auto const before = fixture.i32(3);
        auto const edges = std::array { BranchTo { .block = pad } };
        auto const result = builder.emitSafepoint(Operation::Call,
                                                  I32Result,
                                                  {},
                                                  std::array { uint64_t { 0 } },
                                                  SafepointSite { .labelDepth = 1, .handler = 0 },
                                                  {},
                                                  edges)[0];
        builder.jump(after, {});
        builder.switchTo(after);
        builder.ret(std::array { result });
        builder.switchTo(pad);
        builder.ret(std::array { returned == PadReturns::Result ? result : before });
        return verify(fixture.function);
    };
    CHECK(verified(PadReturns::Before).has_value());
    auto const refused = verified(PadReturns::Result);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == VerifierErrorCode::UseNotDominated);
}

TEST_CASE("Verifier.edgeCallResultNotWhereThePadReaches")
{
    // A call's result is defined on its normal path only: a block its jump enters but its landing pad reaches
    // too (here the jump's own target, which the pad also jumps to) may not use it, though the call's block
    // and the jump's target both dominate it. And an exception edge's target is a pad of its own, one
    // predecessor.
    enum class Shape : uint8_t
    {
        PadJoinsTheNormalPath, ///< pad -> after, call -> after; after uses the result.
        PadSharedByAJump,      ///< the edge's target is the jump's too.
    };
    auto const verified = [](Shape shape) {
        auto fixture = Fixture {};
        auto& builder = fixture.builder;
        std::ignore = fixture.function.addHandler(
            isoline::compiler::HandlerRecord { .labelDepth = 1, .clausesBegin = 0, .clausesCount = 1 });
        fixture.function.addCatch(
            isoline::compiler::CatchRecord { .kind = isoline::binary::CatchKind::CatchAll });
        auto const pad = builder.createBlock();
        auto const after = builder.createBlock();
        auto const result = builder.addParameter(after, Type::I32);
        auto const edges = std::array { BranchTo { .block = pad } };
        auto const value = builder.emitSafepoint(Operation::Call,
                                                 I32Result,
                                                 {},
                                                 std::array { uint64_t { 0 } },
                                                 SafepointSite { .labelDepth = 1, .handler = 0 },
                                                 {},
                                                 edges)[0];
        if (shape == Shape::PadSharedByAJump)
        {
            builder.jump(pad, {});
            builder.switchTo(pad);
            builder.ret({});
            builder.switchTo(after);
            builder.ret({});
            std::ignore = result;
            std::ignore = value;
            return verify(fixture.function);
        }
        auto const passed = std::array { value };
        auto const joining = builder.createBlock();
        builder.jump(joining, {});
        builder.switchTo(joining);
        builder.jump(after, passed);
        builder.switchTo(pad);
        auto const zero = fixture.i32(0);
        builder.jump(joining, {});
        std::ignore = zero;
        builder.switchTo(after);
        builder.ret({});
        // joining uses the result in its jump, and the pad reaches joining.
        return verify(fixture.function);
    };
    for (auto const shape: { Shape::PadJoinsTheNormalPath, Shape::PadSharedByAJump })
    {
        INFO(static_cast<int>(shape));
        auto const refused = verified(shape);
        REQUIRE_FALSE(refused.has_value());
        CHECK((refused.error().code == VerifierErrorCode::UseNotDominated
               || refused.error().code == VerifierErrorCode::PadNotAlone));
    }
}

namespace
{

/// The GC heap's base (P20b), in the current block.
ValueId heapBase(Fixture& fixture)
{
    return fixture.builder.emit(Operation::HeapBase, std::array { Type::Pointer }, {})[0];
}

/// The address of element @p index of @p array, checked against its length: checkArrayIndex of @p base.
ValueId elementAddress(Fixture& fixture, ValueId base, ValueId array, ValueId index)
{
    return fixture.builder.emit(
        Operation::CheckArrayIndex,
        std::array { Type::Pointer },
        std::array { base, array, index },
        std::array { uint64_t { 4 }, uint64_t { std::to_underlying(TrapCode::ArrayOutOfBounds) } })[0];
}

/// loadField(@p address, @p object) of an I32 at @p offset.
ValueId loadI32Field(Fixture& fixture, ValueId address, ValueId object, uint64_t offset)
{
    return fixture.builder.emit(Operation::LoadField,
                                I32Result,
                                std::array { address, object },
                                std::array<uint64_t, 4> { offset, 4, 0, std::to_underlying(Type::I32) })[0];
}

/// storeField(@p address, @p object, @p value) at @p offset, of @p value's width.
void storeField(Fixture& fixture, ValueId address, ValueId object, ValueId value, uint64_t offset)
{
    auto const bytes = isoline::compiler::intermediate::typeRow(fixture.function.typeOf(value)).bytes;
    std::ignore = fixture.builder.emit(Operation::StoreField,
                                       {},
                                       std::array { address, object, value },
                                       std::array<uint64_t, 2> { offset, bytes });
}

/// writeBarrier(@p object).
void writeBarrier(Fixture& fixture, ValueId object)
{
    std::ignore = fixture.builder.emit(Operation::WriteBarrier, {}, std::array { object });
}

/// A call of function 0, no safepoint's fields: a collection may run in it all the same.
void call(Fixture& fixture)
{
    std::ignore = fixture.builder.emit(Operation::Call, {}, {}, std::array { uint64_t { 0 } });
}

/// struct.new_default of type 0: an allocation, always a safepoint.
ValueId allocate(Fixture& fixture)
{
    return fixture.builder.emitSafepoint(Operation::AllocateStruct,
                                         std::array { Type::Ref },
                                         {},
                                         std::array { uint64_t { 0 } },
                                         SafepointSite {},
                                         {},
                                         {})[0];
}

} // namespace

TEST_CASE("Verifier.derivedAddressAcrossSafepointRefused")
{
    // An array element's address is the heap base plus its offset: a collection between its check and its
    // access may have moved the heap (P20b, D12).
    SECTION("within the stretch it was derived in")
    {
        auto fixture = Fixture {};
        auto const array = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const address = elementAddress(fixture, heapBase(fixture), array, index);
        std::ignore = loadI32Field(fixture, address, array, 16);
        fixture.builder.ret({});
        auto const verified = verify(fixture.function);
        INFO((verified ? std::string {} : describe(verified.error())));
        CHECK(verified.has_value());
    }
    SECTION("across a call")
    {
        auto fixture = Fixture {};
        auto const array = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const address = elementAddress(fixture, heapBase(fixture), array, index);
        call(fixture);
        std::ignore = loadI32Field(fixture, address, array, 16);
        fixture.builder.ret({});
        auto const refused = refusal(fixture.function);
        CHECK(refused.code == VerifierErrorCode::DerivedAddressAcrossSafepoint);
        CHECK(refused.instruction == std::optional { fixture.last() - 1 });
    }
    SECTION("across an allocation")
    {
        auto fixture = Fixture {};
        auto const array = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const value = fixture.i32(7);
        auto const address = elementAddress(fixture, heapBase(fixture), array, index);
        std::ignore = allocate(fixture);
        storeField(fixture, address, array, value, 16);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::DerivedAddressAcrossSafepoint);
    }
    SECTION("on one path into the block that uses it")
    {
        // The left arm calls; the merge uses the address both arms reach it with.
        auto fixture = Fixture {};
        auto const array = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const condition = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const address = elementAddress(fixture, heapBase(fixture), array, index);
        auto const left = fixture.builder.createBlock();
        auto const right = fixture.builder.createBlock();
        auto const merge = fixture.builder.createBlock();
        fixture.builder.branch(condition, left, {}, right, {});
        fixture.builder.switchTo(left);
        call(fixture);
        fixture.builder.jump(merge, {});
        fixture.builder.switchTo(right);
        fixture.builder.jump(merge, {});
        fixture.builder.switchTo(merge);
        std::ignore = loadI32Field(fixture, address, array, 16);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::DerivedAddressAcrossSafepoint);
    }
    SECTION("passed to a block parameter")
    {
        // A parameter would carry the address past what the stretches see.
        auto fixture = Fixture {};
        auto const array = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const address = elementAddress(fixture, heapBase(fixture), array, index);
        auto const next = fixture.builder.createBlock();
        auto const parameter = fixture.builder.addParameter(next, Type::Pointer);
        fixture.builder.jump(next, std::array { address });
        fixture.builder.switchTo(next);
        std::ignore = loadI32Field(fixture, parameter, array, 16);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::DerivedAddressAcrossSafepoint);
    }
}

TEST_CASE("Verifier.heapBaseStaleAfterCallRefused")
{
    // A collection may flip the semispaces or move the heap: the base is loaded again after every call and
    // allocation (P20b, Review Focus 2).
    SECTION("re-materialized after the call")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        std::ignore = loadI32Field(fixture, heapBase(fixture), object, 8);
        call(fixture);
        std::ignore = loadI32Field(fixture, heapBase(fixture), object, 8);
        fixture.builder.ret({});
        auto const verified = verify(fixture.function);
        INFO((verified ? std::string {} : describe(verified.error())));
        CHECK(verified.has_value());
    }
    SECTION("used again after the call")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const base = heapBase(fixture);
        std::ignore = loadI32Field(fixture, base, object, 8);
        call(fixture);
        std::ignore = loadI32Field(fixture, base, object, 8);
        fixture.builder.ret({});
        auto const refused = refusal(fixture.function);
        CHECK(refused.code == VerifierErrorCode::HeapBaseAcrossSafepoint);
        CHECK(refused.instruction == std::optional { fixture.last() - 1 });
    }
    SECTION("used again in a later block, after the call")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const base = heapBase(fixture);
        call(fixture);
        auto const next = fixture.builder.createBlock();
        fixture.builder.jump(next, {});
        fixture.builder.switchTo(next);
        std::ignore = fixture.builder.emit(
            Operation::ArrayLength, I32Result, std::array { base, object }, std::span<uint64_t const> {});
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::HeapBaseAcrossSafepoint);
    }
    SECTION("used again after an allocation")
    {
        auto fixture = Fixture {};
        auto const base = heapBase(fixture);
        auto const object = allocate(fixture);
        std::ignore = loadI32Field(fixture, base, object, 8);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::HeapBaseAcrossSafepoint);
    }
    SECTION("in a later block no call reaches")
    {
        // A loop's preheader may keep it: no safepoint lies between.
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const base = heapBase(fixture);
        auto const next = fixture.builder.createBlock();
        fixture.builder.jump(next, {});
        fixture.builder.switchTo(next);
        std::ignore = loadI32Field(fixture, base, object, 8);
        fixture.builder.ret({});
        auto const verified = verify(fixture.function);
        INFO((verified ? std::string {} : describe(verified.error())));
        CHECK(verified.has_value());
    }
}

TEST_CASE("Verifier.referenceStoreWithoutBarrierRefused")
{
    // Every reference store has its write-barrier hook right before it (P20b, D4).
    auto const build = [](Fixture& fixture, auto const& between) {
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const other = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const value = fixture.builder.addParameter(fixture.entry, Type::Ref);
        between(object, other);
        storeField(fixture, heapBase(fixture), object, value, 8);
        fixture.builder.ret({});
    };
    SECTION("with its barrier")
    {
        auto fixture = Fixture {};
        build(fixture, [&](ValueId object, ValueId) { writeBarrier(fixture, object); });
        auto const verified = verify(fixture.function);
        INFO((verified ? std::string {} : describe(verified.error())));
        CHECK(verified.has_value());
    }
    SECTION("without one")
    {
        auto fixture = Fixture {};
        build(fixture, [](ValueId, ValueId) {});
        auto const refused = refusal(fixture.function);
        CHECK(refused.code == VerifierErrorCode::StoreWithoutBarrier);
        CHECK(refused.instruction == std::optional { fixture.last() - 1 });
    }
    SECTION("with another object's")
    {
        auto fixture = Fixture {};
        build(fixture, [&](ValueId, ValueId other) { writeBarrier(fixture, other); });
        CHECK(refusal(fixture.function).code == VerifierErrorCode::StoreWithoutBarrier);
    }
    SECTION("with its barrier before a call")
    {
        auto fixture = Fixture {};
        build(fixture, [&](ValueId object, ValueId) {
            writeBarrier(fixture, object);
            call(fixture);
        });
        CHECK(refusal(fixture.function).code == VerifierErrorCode::StoreWithoutBarrier);
    }
    SECTION("with its barrier in the block before")
    {
        auto fixture = Fixture {};
        build(fixture, [&](ValueId object, ValueId) {
            writeBarrier(fixture, object);
            auto const next = fixture.builder.createBlock();
            fixture.builder.jump(next, {});
            fixture.builder.switchTo(next);
        });
        CHECK(refusal(fixture.function).code == VerifierErrorCode::StoreWithoutBarrier);
    }
    SECTION("a number needs none")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        storeField(fixture, heapBase(fixture), object, fixture.i32(1), 8);
        fixture.builder.ret({});
        CHECK(verify(fixture.function).has_value());
    }
}

namespace
{

/// A call of function 0 that is a safepoint listing @p roots, with no exception edge.
void safepointCall(Fixture& fixture, std::span<ValueId const> roots)
{
    std::ignore = fixture.builder.emitSafepoint(
        Operation::Call, {}, {}, std::array { uint64_t { 0 } }, SafepointSite {}, roots, {});
}

/// ref.is_null(@p reference): a use of it.
void use(Fixture& fixture, ValueId reference)
{
    std::ignore = fixture.builder.emit(Operation::RefIsNull, I32Result, std::array { reference });
}

} // namespace

TEST_CASE("Verifier.tracedReferenceUnrootedAcrossSafepointRefused")
{
    // Only the roots a safepoint lists are spilled to their cells and reloaded after it, so a reference
    // translation traces (Function::markTraced()) that is live past a safepoint must be among its roots: a
    // collection there moves its object (P20 D6). A reference it does not trace, a function's, never moves.
    auto const unlisted = std::span<ValueId const> {};
    SECTION("listed at the call")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        fixture.function.markTraced(object);
        safepointCall(fixture, std::array { object });
        use(fixture, object);
        fixture.builder.ret({});
        auto const verified = verify(fixture.function);
        INFO((verified ? std::string {} : describe(verified.error())));
        CHECK(verified.has_value());
    }
    SECTION("unlisted, used after the call")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        fixture.function.markTraced(object);
        safepointCall(fixture, unlisted);
        auto const call = fixture.last();
        use(fixture, object);
        fixture.builder.ret({});
        auto const refused = refusal(fixture.function);
        CHECK(refused.code == VerifierErrorCode::ReferenceNotRooted);
        CHECK(refused.instruction == std::optional { call });
    }
    SECTION("unlisted, dead after the call")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        fixture.function.markTraced(object);
        use(fixture, object);
        safepointCall(fixture, unlisted);
        fixture.builder.ret({});
        CHECK(verify(fixture.function).has_value());
    }
    SECTION("unlisted, live into a later block")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        fixture.function.markTraced(object);
        safepointCall(fixture, unlisted);
        auto const next = fixture.builder.createBlock();
        fixture.builder.jump(next, {});
        fixture.builder.switchTo(next);
        use(fixture, object);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ReferenceNotRooted);
    }
    SECTION("unlisted at a call in a block it passes through")
    {
        // Defined in the entry, used two blocks on: live through the middle one, whose call must list it.
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        fixture.function.markTraced(object);
        auto const middle = fixture.builder.createBlock();
        auto const last = fixture.builder.createBlock();
        fixture.builder.jump(middle, {});
        fixture.builder.switchTo(middle);
        safepointCall(fixture, unlisted);
        fixture.builder.jump(last, {});
        fixture.builder.switchTo(last);
        use(fixture, object);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ReferenceNotRooted);
    }
    SECTION("unlisted, passed to a block after the call")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        fixture.function.markTraced(object);
        safepointCall(fixture, unlisted);
        auto const next = fixture.builder.createBlock();
        auto const parameter = fixture.builder.addParameter(next, Type::Ref);
        fixture.builder.jump(next, std::array { object });
        fixture.builder.switchTo(next);
        use(fixture, parameter);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ReferenceNotRooted);
    }
    SECTION("the call's own result, unlisted")
    {
        auto fixture = Fixture {};
        auto const object = allocate(fixture);
        fixture.function.markTraced(object);
        use(fixture, object);
        fixture.builder.ret({});
        CHECK(verify(fixture.function).has_value());
    }
    SECTION("a reference not traced, unlisted")
    {
        auto fixture = Fixture {};
        auto const function = fixture.builder.addParameter(fixture.entry, Type::Ref);
        safepointCall(fixture, unlisted);
        use(fixture, function);
        fixture.builder.ret({});
        CHECK(verify(fixture.function).has_value());
    }
    SECTION("unlisted, passed along an exception edge")
    {
        // The landing pad reads its parameter after whatever the call collected.
        enum class Listed : uint8_t
        {
            No,
            Yes,
        };
        auto const verified = [](Listed listed) {
            auto fixture = Fixture {};
            auto& builder = fixture.builder;
            std::ignore = fixture.function.addHandler(
                isoline::compiler::HandlerRecord { .labelDepth = 1, .clausesBegin = 0, .clausesCount = 1 });
            fixture.function.addCatch(
                isoline::compiler::CatchRecord { .kind = isoline::binary::CatchKind::CatchAll });
            auto const object = builder.addParameter(fixture.entry, Type::Ref);
            fixture.function.markTraced(object);
            auto const pad = builder.createBlock();
            auto const after = builder.createBlock();
            auto const parameter = builder.addParameter(pad, Type::Ref);
            builder.switchTo(pad);
            use(fixture, parameter);
            builder.ret({});
            builder.switchTo(after);
            builder.ret({});
            builder.switchTo(fixture.entry);
            auto const roots = std::array { object };
            auto const edges = std::array { BranchTo { .block = pad, .arguments = roots } };
            std::ignore = builder.emitSafepoint(
                Operation::Call,
                {},
                {},
                std::array { uint64_t { 0 } },
                SafepointSite { .opaqueCount = 0, .labelDepth = 1, .handler = 0 },
                listed == Listed::Yes ? std::span<ValueId const> { roots } : std::span<ValueId const> {},
                edges);
            builder.jump(after, {});
            return verify(fixture.function);
        };
        auto const rooted = verified(Listed::Yes);
        INFO((rooted ? std::string {} : describe(rooted.error())));
        CHECK(rooted.has_value());
        auto const refused = verified(Listed::No);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == VerifierErrorCode::ReferenceNotRooted);
    }
    SECTION("compact() keeps the record, renumbered")
    {
        auto fixture = Fixture {};
        std::ignore = fixture.i32(1);
        auto const dropped =
            fixture.builder.emit(Operation::RefNull, std::array { Type::Ref }, {}, constant(0))[0];
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        fixture.function.markTraced(dropped);
        fixture.function.markTraced(object);
        fixture.function.instruction(1).operation = Operation::Removed;
        safepointCall(fixture, unlisted);
        use(fixture, object);
        fixture.builder.ret({});
        fixture.function.compact();
        REQUIRE(fixture.function.tracedValues().size() == 1);
        CHECK(fixture.function.tracedValues()[0] == ValueId { 0 });
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ReferenceNotRooted);
    }
}

TEST_CASE("Verifier.stopsInEachWalkOfTheTracedRoots")
{
    // Asked at every step, a Stop answered to each question in turn lands in every walk of the traced roots'
    // check: the safepoints, the uses, the backward walk to the definition and the safepoints checked. Each
    // stopped run found no fault, and the run no answer stops verifies.
    auto fixture = Fixture {};
    auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
    fixture.function.markTraced(object);
    safepointCall(fixture, std::array { object });
    auto const next = fixture.builder.createBlock();
    fixture.builder.jump(next, {});
    fixture.builder.switchTo(next);
    safepointCall(fixture, std::array { object });
    use(fixture, object);
    fixture.builder.ret({});
    REQUIRE(verify(fixture.function).has_value());
    for (auto const continues: std::views::iota(uint64_t { 0 }))
    {
        INFO("stopped at question " << continues + 1);
        REQUIRE(continues < 10'000);
        auto const interruption = StoppingInterruption { continues, 1 };
        auto const verified = verify(fixture.function, {}, interruption);
        REQUIRE(verified.has_value());
        if (*verified == WalkControl::Continue)
        {
            CHECK(continues > 10);
            break;
        }
        CHECK(interruption.questions() > continues);
    }
}

TEST_CASE("Verifier.stopsInEachWalkOfTheHeapAddresses")
{
    // Asked at every step, a Stop answered to each question in turn lands in every walk of the heap
    // addresses' check (P20b): the collection stretches' rounds, the stretch of each instruction, and the
    // uses checked against them; a block the entry never reaches is passed by in both. Each stopped run found
    // no fault, and the run no answer stops verifies.
    auto fixture = Fixture {};
    auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
    auto const base = heapBase(fixture);
    std::ignore = loadI32Field(fixture, base, object, 8);
    auto const next = fixture.builder.createBlock();
    fixture.builder.jump(next, {});
    fixture.builder.switchTo(next);
    std::ignore = loadI32Field(fixture, base, object, 12);
    fixture.builder.ret({});
    auto const orphan = fixture.builder.createBlock();
    fixture.builder.switchTo(orphan);
    fixture.builder.ret({});
    REQUIRE(verify(fixture.function).has_value());
    for (auto const continues: std::views::iota(uint64_t { 0 }))
    {
        INFO("stopped at question " << continues + 1);
        REQUIRE(continues < 10'000);
        auto const interruption = StoppingInterruption { continues, 1 };
        auto const verified = verify(fixture.function, {}, interruption);
        REQUIRE(verified.has_value());
        if (*verified == WalkControl::Continue)
        {
            CHECK(continues > 10);
            break;
        }
        CHECK(interruption.questions() > continues);
    }
}

TEST_CASE("Verifier.heapAccessesHoldToTheirRows")
{
    // The rows' shapes the GC operations add (P20b): a heap access takes a heap address, an allocation is
    // always a safepoint, an array's allocation and a bulk operation take their row's operands, and a field's
    // width is its type's.
    SECTION("a field's load through memory 0's base")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        std::ignore = loadI32Field(fixture, baseOf(fixture, 0), object, 8);
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::UnguardedAddress);
    }
    SECTION("an array's length through an element's address")
    {
        auto fixture = Fixture {};
        auto const array = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const index = fixture.builder.addParameter(fixture.entry, Type::I32);
        auto const address = elementAddress(fixture, heapBase(fixture), array, index);
        std::ignore = fixture.builder.emit(
            Operation::ArrayLength, I32Result, std::array { address, array }, std::span<uint64_t const> {});
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::UnguardedAddress);
    }
    SECTION("an allocation without its safepoint")
    {
        auto fixture = Fixture {};
        std::ignore = fixture.builder.emit(
            Operation::AllocateStruct, std::array { Type::Ref }, {}, std::array { uint64_t { 0 } });
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ImmediateCount);
    }
    SECTION("array.new of one operand")
    {
        auto fixture = Fixture {};
        auto const length = fixture.i32(3);
        std::ignore = fixture.builder.emitSafepoint(
            Operation::AllocateArray,
            std::array { Type::Ref },
            std::array { length },
            std::array<uint64_t, 3> {
                0, std::to_underlying(isoline::compiler::intermediate::ArraySource::Fill), 0 },
            SafepointSite {},
            {},
            {});
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::OperandCount);
    }
    SECTION("array.fill of three operands")
    {
        auto fixture = Fixture {};
        auto const array = fixture.builder.addParameter(fixture.entry, Type::Ref);
        auto const zero = fixture.i32(0);
        std::ignore = fixture.builder.emit(
            Operation::BulkArray,
            {},
            std::array { array, zero, zero },
            std::array<uint64_t, 3> {
                std::to_underlying(isoline::compiler::intermediate::BulkArrayKind::Fill), 0, 0 });
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::OperandCount);
    }
    SECTION("a reference field of four bytes")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        std::ignore =
            fixture.builder.emit(Operation::LoadField,
                                 std::array { Type::Ref },
                                 std::array { heapBase(fixture), object },
                                 std::array<uint64_t, 4> { 8, 4, 0, std::to_underlying(Type::Ref) });
        fixture.builder.ret({});
        CHECK(refusal(fixture.function).code == VerifierErrorCode::ImmediateValue);
    }
    SECTION("a packed field sign-extended")
    {
        auto fixture = Fixture {};
        auto const object = fixture.builder.addParameter(fixture.entry, Type::Ref);
        std::ignore = fixture.builder.emit(
            Operation::LoadField,
            I32Result,
            std::array { heapBase(fixture), object },
            std::array<uint64_t, 4> {
                8, 1, std::to_underlying(Extension::Sign), std::to_underlying(Type::I32) });
        fixture.builder.ret({});
        CHECK(verify(fixture.function).has_value());
    }
}
