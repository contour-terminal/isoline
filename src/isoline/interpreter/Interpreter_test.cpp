// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cfenv>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Listing.hpp>
#include <isoline/interpreter/LoweringTable.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/interpreter/testing/VectorOperations.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/FloatEnvironment.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>

using isoline::binary::AbstractHeapType;
using isoline::binary::FuncType;
using isoline::binary::GlobalType;
using isoline::binary::HeapType;
using isoline::binary::Mutability;
using isoline::binary::Opcode;
using isoline::binary::ValueKind;
using isoline::binary::ValueType;
using isoline::binary::testing::br;
using isoline::binary::testing::brIf;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::drop;
using isoline::binary::testing::encodeU32;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::i64Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::localSet;
using isoline::binary::testing::ModuleBuilder;
using isoline::binary::testing::unreachable;
using isoline::interpreter::availableDispatches;
using isoline::interpreter::describe;
using isoline::interpreter::FusionTable;
using isoline::interpreter::LoweredModule;
using isoline::interpreter::LoweringRow;
using isoline::interpreter::LoweringRows;
using isoline::interpreter::MaximumGrownChunkSlots;
using isoline::interpreter::MultiplyAddTable;
using isoline::interpreter::OperationForm;
using isoline::interpreter::OperationId;
using isoline::interpreter::OperationTable;
using isoline::interpreter::testing::CountingResource;
using isoline::interpreter::testing::encodingOf;
using isoline::interpreter::testing::EngineUnderTest;
using isoline::interpreter::testing::functionOf;
using isoline::interpreter::testing::handWritten;
using isoline::interpreter::testing::Harness;
using isoline::interpreter::testing::interpreterOfEachDispatch;
using isoline::interpreter::testing::interpreterUnder;
using isoline::interpreter::testing::isVectorOperation;
using isoline::interpreter::testing::memoryInstruction;
using isoline::interpreter::testing::mulAddOverCallResults;
using isoline::interpreter::testing::op;
using isoline::interpreter::testing::operationsOf;
using isoline::interpreter::testing::prefixed;
using isoline::interpreter::testing::Reference;
using isoline::interpreter::testing::typesOf;
using isoline::runtime::DebugCode;
using isoline::runtime::F32;
using isoline::runtime::F64;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Limit;
using isoline::runtime::PollSite;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::StoreLimits;
using isoline::runtime::TrapCode;
using isoline::runtime::V128;
using isoline::runtime::Value;
using isoline::runtime::testing::PollCounter;

namespace binary = isoline::binary;

namespace
{

/// A block, loop or if of the encoded @p blockType around @p body.
[[nodiscard]] Bytes blockOf(uint8_t opcode, Bytes const& blockType, Bytes const& body)
{
    return code({ { opcode }, blockType, body, { 0x0B } });
}

/// The block type naming no values.
[[nodiscard]] Bytes noValues()
{
    return { 0x40 };
}

/// The block type naming type index @p index (small indices only: one LEB128 byte).
[[nodiscard]] Bytes typeIndex(uint8_t index)
{
    return { index };
}

/// br_table over @p labels, the last the default.
[[nodiscard]] Bytes brTable(std::vector<uint8_t> const& labels)
{
    auto bytes = Bytes { 0x0E, static_cast<uint8_t>(labels.size() - 1) };
    bytes.insert(bytes.end(), labels.begin(), labels.end());
    return bytes;
}

[[nodiscard]] Value i32(int32_t value)
{
    return I32 { static_cast<uint32_t>(value) };
}

[[nodiscard]] Value i64(int64_t value)
{
    return I64 { static_cast<uint64_t>(value) };
}

/// The null funcref.
[[nodiscard]] Value nullFunc()
{
    return Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeapType::Func }, .address = 0 };
}

/// The funcref of @p harness's function 0.
[[nodiscard]] Value funcRefOf(Harness& harness)
{
    return Ref { .kind = RefKind::Func,
                 .heap = { .kind = AbstractHeapType::Func },
                 .address = harness.function(0) };
}

// --- The programs ----------------------------------------------------------------------------------------

/// (i64) -> i64: n!, by a loop.
[[nodiscard]] ModuleBuilder factorial()
{
    return functionOf({ binary::I64 },
                      { binary::I64 },
                      { binary::I64 },
                      code({ i64Const(1),
                             localSet(1),
                             blockOf(0x02,
                                     noValues(),
                                     blockOf(0x03,
                                             noValues(),
                                             code({ localGet(0),
                                                    op(0x50),
                                                    brIf(1),
                                                    localGet(1),
                                                    localGet(0),
                                                    op(0x7E),
                                                    localSet(1),
                                                    localGet(0),
                                                    i64Const(1),
                                                    op(0x7D),
                                                    localSet(0),
                                                    br(0) }))),
                             localGet(1) }));
}

/// (i32) -> i64: the n-th Fibonacci number, by a loop.
[[nodiscard]] ModuleBuilder fibonacci()
{
    return functionOf({ binary::I32 },
                      { binary::I64 },
                      { binary::I64, binary::I64, binary::I64 },
                      code({ i64Const(1),
                             localSet(2),
                             blockOf(0x02,
                                     noValues(),
                                     blockOf(0x03,
                                             noValues(),
                                             code({ localGet(0),
                                                    op(0x45),
                                                    brIf(1),
                                                    localGet(1),
                                                    localGet(2),
                                                    op(0x7C),
                                                    localSet(3),
                                                    localGet(2),
                                                    localSet(1),
                                                    localGet(3),
                                                    localSet(2),
                                                    localGet(0),
                                                    i32Const(1),
                                                    op(0x6B),
                                                    localSet(0),
                                                    br(0) }))),
                             localGet(1) }));
}

/// A count-down loop of one shape: its module, and the argument that makes it take 1'000 back-edges.
struct CountDown
{
    std::string name;     ///< What transfers control back to the loop.
    ModuleBuilder module; ///< (i32) -> i32, returning what is left of the count.
    int32_t argument;     ///< The count that takes 1'000 back-edges.
};

/// Every shape of loop back-edge the lowering emits: each must poll, once per iteration.
[[nodiscard]] std::vector<CountDown> countDowns()
{
    auto shapes = std::vector<CountDown> {};
    // jump.loop: br 0 at the loop's end, the exit a fused i32.eqz.br_if to the block.
    shapes.push_back({ .name = "jump.loop",
                       .module = functionOf({ binary::I32 },
                                            { binary::I32 },
                                            {},
                                            code({ blockOf(0x02,
                                                           noValues(),
                                                           blockOf(0x03,
                                                                   noValues(),
                                                                   code({ localGet(0),
                                                                          op(0x45),
                                                                          brIf(1),
                                                                          localGet(0),
                                                                          i32Const(1),
                                                                          op(0x6B),
                                                                          localSet(0),
                                                                          br(0) }))),
                                                   localGet(0) })),
                       .argument = 1'000 });
    // br_if.loop: the condition a local.tee's result.
    shapes.push_back({ .name = "br_if.loop",
                       .module = functionOf(
                           { binary::I32 },
                           { binary::I32 },
                           {},
                           code({ blockOf(0x03,
                                          noValues(),
                                          code({ localGet(0), i32Const(1), op(0x6B), op(0x22, 0), brIf(0) })),
                                  localGet(0) })),
                       .argument = 1'001 });
    // i32.gt_s.imm.br_if.loop: a comparison with a constant, fused with the br_if.
    shapes.push_back({ .name = "i32.gt_s.imm.br_if.loop",
                       .module = functionOf({ binary::I32 },
                                            { binary::I32 },
                                            {},
                                            code({ blockOf(0x03,
                                                           noValues(),
                                                           code({ localGet(0),
                                                                  i32Const(1),
                                                                  op(0x6B),
                                                                  localSet(0),
                                                                  localGet(0),
                                                                  i32Const(0),
                                                                  op(0x4A),
                                                                  brIf(0) })),
                                                   localGet(0) })),
                       .argument = 1'001 });
    // br_table: label 0 is the loop's, the default the block's.
    shapes.push_back({ .name = "br_table to a loop",
                       .module = functionOf({ binary::I32 },
                                            { binary::I32 },
                                            {},
                                            code({ blockOf(0x02,
                                                           noValues(),
                                                           blockOf(0x03,
                                                                   noValues(),
                                                                   code({ localGet(0),
                                                                          i32Const(1),
                                                                          op(0x6B),
                                                                          op(0x22, 0),
                                                                          op(0x45),
                                                                          brTable({ 0, 1 }) }))),
                                                   localGet(0) })),
                       .argument = 1'001 });
    // br_if.move.loop: the loop's param travels from above a value the branch leaves behind.
    auto moving = ModuleBuilder {};
    moving.type(FuncType { .params = { binary::I32 }, .results = { binary::I32 } });
    moving.type(FuncType { .params = { binary::I32 }, .results = {} });
    moving.function(0,
                    { binary::I32 },
                    code({ localGet(0),
                           blockOf(0x03,
                                   typeIndex(1),
                                   code({ i32Const(1),
                                          op(0x6B),
                                          op(0x22, 1),
                                          localGet(1),
                                          localGet(1),
                                          brIf(0),
                                          drop(),
                                          drop() })),
                           localGet(1) }));
    shapes.push_back({ .name = "br_if.move.loop", .module = std::move(moving), .argument = 1'001 });
    return shapes;
}

/// The listing of the interpreter's lowering of @p harness's function 0.
[[nodiscard]] std::string listingOf(Harness const& harness)
{
    REQUIRE(harness.code() != nullptr);
    return describe(harness.code()->functions().front());
}

} // namespace

TEST_CASE("Interpreter.runsArithmeticAndLoops")
{
    auto const engine = interpreterOfEachDispatch();
    CHECK(Harness { factorial(), engine }.result(0, { i64(10) }) == i64(3'628'800));
    CHECK(Harness { fibonacci(), engine }.result(0, { i32(40) }) == i64(102'334'155));
    CHECK(Harness { factorial(), engine }.result(0, { i64(0) }) == i64(1));
}

TEST_CASE("Interpreter.dividesByAConstantAsTheReference")
{
    // A constant divisor folds into the operation's immediate twin, which runs unchecked, where it cannot
    // trap (LoweringRow::fold); where it can (0, and -1 for a signed one), the instruction runs as lowered
    // from any divisor. Either way, every result and every trap is the reference's, for dividends at the
    // edges.
    auto const engine = interpreterOfEachDispatch();
    struct Width
    {
        ValueKind kind;
        std::array<uint8_t, 4> opcodes; // div_s, div_u, rem_s, rem_u
        std::vector<int64_t> values;
    };
    auto const widths = std::array {
        Width { .kind = ValueKind::I32,
                .opcodes = { 0x6D, 0x6E, 0x6F, 0x70 },
                .values = { 0,
                            1,
                            -1,
                            7,
                            -7,
                            139'968,
                            std::numeric_limits<int32_t>::min(),
                            std::numeric_limits<int32_t>::max() } },
        Width { .kind = ValueKind::I64,
                .opcodes = { 0x7F, 0x80, 0x81, 0x82 },
                .values = { 0,
                            1,
                            -1,
                            7,
                            -7,
                            139'968,
                            std::numeric_limits<int64_t>::min(),
                            std::numeric_limits<int64_t>::max() } },
    };
    for (auto const& width: widths)
    {
        auto const type = ValueType { .kind = width.kind };
        auto const valueOf = [&](int64_t value) {
            return width.kind == ValueKind::I32 ? i32(static_cast<int32_t>(value)) : i64(value);
        };
        for (auto const opcode: width.opcodes)
        {
            for (auto const divisor: width.values)
            {
                auto const constant = width.kind == ValueKind::I32 ? i32Const(static_cast<int32_t>(divisor))
                                                                   : i64Const(divisor);
                auto const module =
                    functionOf({ type }, { type }, {}, code({ localGet(0), constant, op(opcode) }));
                auto reference = Harness { module, Reference };
                auto interpreter = Harness { module, engine };
                for (auto const dividend: width.values)
                {
                    INFO("opcode " << int { opcode } << ", " << dividend << " by " << divisor);
                    CHECK(interpreter.outcome(0, { valueOf(dividend) })
                          == reference.outcome(0, { valueOf(dividend) }));
                }
            }
        }
    }
}

TEST_CASE("Interpreter.multipliesAndAddsAsTheReference")
{
    // A mul and the add of its product run fused (MultiplyAddTable): their wrapped sum is the reference's.
    auto const engine = interpreterOfEachDispatch();
    auto const i32Step = functionOf({ binary::I32, binary::I32, binary::I32 },
                                    { binary::I32 },
                                    {},
                                    code({ localGet(0), localGet(1), localGet(2), op(0x6C), op(0x6A) }));
    auto const i64Step = functionOf({ binary::I64, binary::I64, binary::I64 },
                                    { binary::I64 },
                                    {},
                                    code({ localGet(0), localGet(1), localGet(2), op(0x7E), op(0x7C) }));
    auto reference32 = Harness { i32Step, Reference };
    auto interpreter32 = Harness { i32Step, engine };
    auto reference64 = Harness { i64Step, Reference };
    auto interpreter64 = Harness { i64Step, engine };
    for (auto const value: std::array<int64_t, 6> {
             0, 1, -1, 46'341, std::numeric_limits<int32_t>::min(), std::numeric_limits<int64_t>::max() })
    {
        INFO(value);
        auto const narrow = static_cast<int32_t>(value);
        // The negation wraps, as i32.sub's does: INT32_MIN's has no int32_t.
        auto const negated = static_cast<int32_t>(0U - static_cast<uint32_t>(narrow));
        auto const args32 = std::vector { i32(narrow), i32(narrow), i32(negated) };
        CHECK(interpreter32.result(0, args32) == reference32.result(0, args32));
        auto const args64 = std::vector { i64(value), i64(value), i64(value - 1) };
        CHECK(interpreter64.result(0, args64) == reference64.result(0, args64));
    }
}

TEST_CASE("Interpreter.multipliesAndAddsAValueRunAsTheReference")
{
    // The fused mul and add over a call's results, one Run entry (Lowering.fusesAMulAddOverARunOfValues).
    auto const engine = interpreterOfEachDispatch();
    for (auto const& [prefix, results]: std::to_array<std::pair<Bytes, uint32_t>>(
             { { {}, 3 }, { i32Const(7), 2 }, { code({ i32Const(5), i32Const(7) }), 1 } }))
    {
        INFO(results << " results");
        auto const module = mulAddOverCallResults(prefix, results);
        auto reference = Harness { module, Reference };
        auto interpreter = Harness { module, engine };
        CHECK(interpreter.result(0, {}) == reference.result(0, {}));
    }
}

TEST_CASE("Interpreter.pollsLikeTheReference")
{
    auto const engine = interpreterOfEachDispatch();
    for (auto const& shape: countDowns())
    {
        INFO(shape.name);
        auto referenceCounter = PollCounter {};
        auto interpreterCounter = PollCounter {};
        auto reference = Harness { shape.module, Reference, {}, &referenceCounter };
        auto interpreterHarness = Harness { shape.module, engine, {}, &interpreterCounter };
        // Debug code merges no comparison with its branch.
        if (engine.debugCode == DebugCode::Omitted)
            CHECK(listingOf(interpreterHarness)
                      .contains(shape.name.starts_with("br_table") ? "br_table" : shape.name));
        CHECK(reference.result(0, { i32(shape.argument) })
              == interpreterHarness.result(0, { i32(shape.argument) }));
        for (auto const& row: isoline::runtime::PollSiteTable)
        {
            INFO(row.name);
            CHECK(interpreterCounter.count(row.site) == referenceCounter.count(row.site));
        }
        CHECK(interpreterCounter.count(PollSite::LoopBackEdge) == 1'000);
        CHECK(interpreterCounter.count(PollSite::FunctionEntry) == 1);
    }
}

TEST_CASE("Interpreter.stepLimitStopsAtTheSamePoll")
{
    auto const engine = interpreterOfEachDispatch();
    auto const limits = StoreLimits { .maxSteps = 500 };
    for (auto const& shape: countDowns())
    {
        INFO(shape.name);
        {
            // Unobserved: the countdown is the executor's alone until it commits.
            auto reference = Harness { shape.module, Reference, limits };
            auto interpreterHarness = Harness { shape.module, engine, limits };
            CHECK(reference.trap(0, { i32(shape.argument) }) == TrapCode::StepLimitExceeded);
            CHECK(interpreterHarness.trap(0, { i32(shape.argument) }) == TrapCode::StepLimitExceeded);
            CHECK(interpreterHarness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
            CHECK(interpreterHarness.store().used(Limit::Steps) == 500);
        }
        {
            // Observed: every poll goes through the store, which checks the countdown is its own.
            auto referenceCounter = PollCounter {};
            auto interpreterCounter = PollCounter {};
            auto reference = Harness { shape.module, Reference, limits, &referenceCounter };
            auto interpreterHarness = Harness { shape.module, engine, limits, &interpreterCounter };
            CHECK(reference.trap(0, { i32(shape.argument) }) == TrapCode::StepLimitExceeded);
            CHECK(interpreterHarness.trap(0, { i32(shape.argument) }) == TrapCode::StepLimitExceeded);
            CHECK(interpreterHarness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
            CHECK(interpreterCounter.count(PollSite::LoopBackEdge)
                  == referenceCounter.count(PollSite::LoopBackEdge));
        }
    }
}

TEST_CASE("Interpreter.commitsTheStepsOnEveryWayOut")
{
    // On a store without an observer the countdown lives in the executor alone: what the store counts is
    // what the executor committed on its way out, by a return, a trap in code, or a trap at the entry.
    auto const engine = interpreterOfEachDispatch();
    SECTION("a return, after every loop shape")
    {
        for (auto const& shape: countDowns())
        {
            INFO(shape.name);
            auto reference = Harness { shape.module, Reference };
            auto interpreterHarness = Harness { shape.module, engine };
            CHECK(interpreterHarness.result(0, { i32(shape.argument) })
                  == reference.result(0, { i32(shape.argument) }));
            CHECK(interpreterHarness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
            CHECK(interpreterHarness.store().used(Limit::Steps) == 1'001);
        }
    }
    SECTION("a trap in code, after a loop")
    {
        auto const shape = countDowns().front();
        auto module = functionOf({ binary::I32 },
                                 {},
                                 {},
                                 code({ blockOf(0x02,
                                                noValues(),
                                                blockOf(0x03,
                                                        noValues(),
                                                        code({ localGet(0),
                                                               op(0x45),
                                                               brIf(1),
                                                               localGet(0),
                                                               i32Const(1),
                                                               op(0x6B),
                                                               localSet(0),
                                                               br(0) }))),
                                        unreachable() }));
        auto reference = Harness { module, Reference };
        auto interpreterHarness = Harness { module, engine };
        CHECK(reference.trap(0, { i32(shape.argument) }) == TrapCode::Unreachable);
        CHECK(interpreterHarness.trap(0, { i32(shape.argument) }) == TrapCode::Unreachable);
        CHECK(interpreterHarness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
        CHECK(interpreterHarness.store().used(Limit::Steps) == 1'001);
    }
    SECTION("a trap at the entry, after its poll")
    {
        auto const limits = StoreLimits { .maxCallDepth = 0 };
        auto reference = Harness { factorial(), Reference, limits };
        auto interpreterHarness = Harness { factorial(), engine, limits };
        CHECK(reference.trap(0, { i64(3) }) == TrapCode::CallStackExhausted);
        CHECK(interpreterHarness.trap(0, { i64(3) }) == TrapCode::CallStackExhausted);
        CHECK(interpreterHarness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
        CHECK(interpreterHarness.store().used(Limit::Steps) == 1);
    }
}

namespace
{

/// Interrupts a store from a thread of its own after a delay, and joins that thread however the test ends,
/// a failed REQUIRE's exception included.
class InterruptAfter
{
  public:
    /// Starts the thread, which interrupts @p interrupter after @p delay.
    InterruptAfter(std::shared_ptr<isoline::runtime::Interrupter> interrupter,
                   std::chrono::milliseconds delay):
        _thread { [interrupter = std::move(interrupter), delay] {
            std::this_thread::sleep_for(delay);
            interrupter->interrupt();
        } }
    {
    }

    InterruptAfter(InterruptAfter const&) = delete;
    InterruptAfter(InterruptAfter&&) = delete;
    InterruptAfter& operator=(InterruptAfter const&) = delete;
    InterruptAfter& operator=(InterruptAfter&&) = delete;

    ~InterruptAfter() { _thread.join(); }

  private:
    std::thread _thread;
};

} // namespace

TEST_CASE("Interpreter.interruptStopsASpin", "[threading]")
{
    // (loop (br 0)) on a store without an observer, so that the poll's own fast path sees the interrupt. The
    // interrupt is the only thing that stops a spinning guest, so the bound on a broken one is its step
    // budget: 10^8 steps take a few seconds under ASan, far longer than the 5 ms the interrupt comes after,
    // and a guest that ran out of them ends StepLimitExceeded, which fails the test.
    auto const engine = interpreterOfEachDispatch();
    auto harness = Harness { functionOf({}, {}, {}, blockOf(0x03, noValues(), br(0))),
                             engine,
                             StoreLimits { .maxSteps = 100'000'000 } };
    auto const interrupt = InterruptAfter { harness.store().interrupter(), std::chrono::milliseconds { 5 } };
    CHECK(harness.trap(0) == TrapCode::Interrupted);
}

TEST_CASE("Interpreter.floatEnvironmentIsPinned")
{
    auto const engine = interpreterOfEachDispatch();
    auto harness = Harness { functionOf({ binary::F32, binary::F32 },
                                        { binary::F32 },
                                        {},
                                        code({ localGet(0), localGet(1), op(0x92) })),
                             engine };
    auto const environment = isoline::runtime::testing::HostFloatEnvironment {};
    isoline::runtime::testing::departFromIeeeDefaults();
    // 1 + 2^-24 is a tie that rounds to 1 to nearest, and to the next float upward.
    CHECK(harness.result(0, { F32 { 0x3F80'0000 }, F32 { 0x3380'0000 } }) == Value { F32 { 0x3F80'0000 } });
    CHECK(std::fegetround() == FE_UPWARD);
}

TEST_CASE("Interpreter.runsAFrameOverSixtyFiveThousandSlots")
{
    // 35'000 v128 locals take two slots each, within the decoder's 50'000 locals: the three i64 locals after
    // them sit past slot 70'000, which no 16-bit slot index names.
    auto const engine = interpreterOfEachDispatch();
    constexpr auto Vectors = uint32_t { 35'000 };
    auto locals = std::vector<ValueType>(Vectors, binary::V128);
    locals.insert(locals.end(), 3, binary::I64);
    auto const last = Vectors + 2;
    auto module = functionOf({},
                             { binary::I64 },
                             std::move(locals),
                             code({ i64Const(5),
                                    localSet(last),
                                    i64Const(7),
                                    localSet(last - 1),
                                    localGet(last),
                                    localGet(last - 1),
                                    op(0x7C),
                                    localGet(last - 2),
                                    op(0x7C) }));
    auto reference = Harness { module, Reference };
    auto harness = Harness { module, engine };
    CHECK(harness.code()->functions().front().localSlots > 70'000);
    CHECK(harness.code()->functions().front().frameSlots > MaximumGrownChunkSlots);
    CHECK(harness.result(0) == i64(12));
    CHECK(reference.result(0) == i64(12));
}

TEST_CASE("Interpreter.entryChargesAndReleases")
{
    auto const engine = interpreterOfEachDispatch();
    SECTION("a return")
    {
        auto harness = Harness { factorial(), engine };
        CHECK(harness.result(0, { i64(5) }) == i64(120));
        CHECK(harness.store().chargedStackValues() == 0);
    }
    SECTION("a trap in code")
    {
        auto harness = Harness { functionOf({}, {}, {}, unreachable()), engine };
        CHECK(harness.trap(0) == TrapCode::Unreachable);
        CHECK(harness.store().chargedStackValues() == 0);
        auto divides = Harness {
            functionOf({ binary::I32 }, { binary::I32 }, {}, code({ localGet(0), i32Const(0), op(0x6D) })),
            engine
        };
        CHECK(divides.trap(0, { i32(7) }) == TrapCode::IntegerDivideByZero);
        CHECK(divides.store().chargedStackValues() == 0);
    }
    SECTION("a trap at the entry: the depth, then the stack charge")
    {
        for (auto const& limits: { StoreLimits { .maxCallDepth = 0 }, StoreLimits { .maxStackValues = 1 } })
        {
            auto reference = Harness { factorial(), Reference, limits };
            auto harness = Harness { factorial(), engine, limits };
            CHECK(harness.trap(0, { i64(5) }) == reference.trap(0, { i64(5) }));
            CHECK(harness.store().chargedStackValues() == 0);
        }
    }
}

TEST_CASE("Interpreter.entryAllocatesOnlyOnceAdmitted")
{
    // The frame's slots are reserved after the FunctionEntry poll, the depth check and the charge: a frame
    // any of them refuses allocates nothing, as the reference's refuses before its stacks grow. (An outermost
    // invocation's step budget is fresh, and instantiation's own poll refuses a budget of none: a
    // step-exhausted entry is a call's, which comes with calls.)
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    auto const refusals = std::vector<std::pair<StoreLimits, TrapCode>> {
        { StoreLimits { .maxCallDepth = 0 }, TrapCode::CallStackExhausted },
        { StoreLimits { .maxStackValues = 1 }, TrapCode::CallStackExhausted },
    };
    for (auto const& [limits, code]: refusals)
    {
        auto memory = CountingResource {};
        auto harness =
            Harness { factorial(), EngineUnderTest { .dispatch = dispatch, .slotMemory = &memory }, limits };
        CHECK(harness.trap(0, { i64(3) }) == code);
        CHECK(memory.allocations() == 0);
    }
    {
        auto memory = CountingResource {};
        auto harness =
            Harness { factorial(), EngineUnderTest { .dispatch = dispatch, .slotMemory = &memory } };
        harness.store().interrupter()->interrupt();
        CHECK(harness.trap(0, { i64(3) }) == TrapCode::Interrupted);
        CHECK(memory.allocations() == 0);
    }
    auto memory = CountingResource {};
    auto harness = Harness { factorial(), EngineUnderTest { .dispatch = dispatch, .slotMemory = &memory } };
    CHECK(harness.result(0, { i64(3) }) == i64(6));
    CHECK(memory.allocations() == 1);
}

TEST_CASE("Interpreter.runsTheOperationsNoLoweringEmitsYet")
{
    // nop lowers to nothing, so code written by hand runs it, beside a const128 into a slot no lowering would
    // give it: (param v128) (result v128), its body nop, const128 s2 #lanes, return s2.
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    auto const byHand = [dispatch](LoweredModule const& lowered) {
        REQUIRE(lowered.functions().front().frameSlots >= 4);
        return handWritten(
            lowered,
            { isoline::interpreter::headerWord(dispatch, OperationId::Nop, DebugCode::Omitted),
              isoline::interpreter::headerWord(dispatch, OperationId::Const128, DebugCode::Omitted),
              2,
              0x1111,
              0x2222,
              isoline::interpreter::headerWord(dispatch, OperationId::Return, DebugCode::Omitted),
              2 });
    };
    auto harness = Harness { functionOf({ binary::V128 }, { binary::V128 }, {}, localGet(0)),
                             interpreterUnder(dispatch),
                             byHand };
    CHECK(harness.result(0, { V128 { .lanes = { 7, 8 } } })
          == Value { V128 { .lanes = { 0x1111, 0x2222 } } });
}

TEST_CASE("Interpreter.runsTheDispatchItWasMadeFor")
{
    for (auto const dispatch: availableDispatches())
    {
        CHECK(isoline::interpreter::Interpreter { dispatch }.dispatch() == dispatch);
        CHECK(isoline::interpreter::Interpreter { dispatch }.engine()
              == isoline::runtime::ExecutionEngine::Interpreter);
    }
}

TEST_CASE("Interpreter.nullLocalsAreTheirBottom")
{
    // Type 1 repeats type 0, so the store interns both as one TypeId and type index 1 is not its TypeId: a
    // (ref null 1) local still starts as nofunc, which names neither, so code shared by every store holds it
    // as it is.
    auto const engine = interpreterOfEachDispatch();
    auto const concrete =
        ValueType { .kind = ValueKind::Ref,
                    .heap = HeapType { .kind = AbstractHeapType::Concrete, .typeIndex = 1 } };
    auto module = ModuleBuilder {};
    module.type(FuncType {});
    module.type(FuncType {});
    module.type(FuncType { .params = {}, .results = { concrete } });
    module.function(2, { concrete }, localGet(0));
    auto reference = Harness { module, Reference };
    auto harness = Harness { module, engine };
    auto const typeId = harness.instance().types.at(1);
    REQUIRE(typeId != 1);
    auto const result = harness.result(0);
    CHECK(result == reference.result(0));
    CHECK(result
          == Value { Ref {
              .kind = RefKind::Null, .heap = HeapType { .kind = AbstractHeapType::NoFunc }, .address = 0 } });
}

TEST_CASE("Interpreter.brTableTakesTheDefaultPastTheLabels")
{
    auto const engine = interpreterOfEachDispatch();
    SECTION("every index past the labels, up to the largest")
    {
        // block $2 (block $1 (block $0 (br_table $0 $1 $2 (local.get 0))) 100 return) 101 return) 102
        auto const body = code(
            { blockOf(
                  0x02,
                  noValues(),
                  code(
                      { blockOf(0x02,
                                noValues(),
                                code({ blockOf(0x02, noValues(), code({ localGet(0), brTable({ 0, 1, 2 }) })),
                                       i32Const(100),
                                       op(0x0F) })),
                        i32Const(101),
                        op(0x0F) })),
              i32Const(102) });
        auto const module = functionOf({ binary::I32 }, { binary::I32 }, {}, body);
        auto reference = Harness { module, Reference };
        auto harness = Harness { module, engine };
        auto const expected = std::vector<std::pair<uint32_t, int32_t>> {
            { 0, 100 }, { 1, 101 }, { 2, 102 }, { 3, 102 }, { std::numeric_limits<uint32_t>::max(), 102 },
        };
        for (auto const& [index, result]: expected)
        {
            INFO("index " << index);
            CHECK(harness.result(0, { I32 { index } }) == i32(result));
            CHECK(reference.result(0, { I32 { index } }) == i32(result));
        }
    }
    SECTION("each label's values in its own slots")
    {
        // block (result i64) (block (result i64) 99 7 (br_table 0 1 (local.get 0))) 1 i64.add): the branch
        // leaves 99 behind, so the 7 moves down to whichever label it goes to.
        auto const module = functionOf(
            { binary::I32 },
            { binary::I64 },
            {},
            blockOf(0x02,
                    { 0x7E },
                    code({ blockOf(0x02,
                                   { 0x7E },
                                   code({ i64Const(99), i64Const(7), localGet(0), brTable({ 0, 1 }) })),
                           i64Const(1),
                           op(0x7C) })));
        auto reference = Harness { module, Reference };
        auto harness = Harness { module, engine };
        for (auto const& [index, result]: std::vector<std::pair<uint32_t, int64_t>> {
                 { 0, 8 }, { 1, 7 }, { 2, 7 }, { std::numeric_limits<uint32_t>::max(), 7 } })
        {
            INFO("index " << index);
            CHECK(harness.result(0, { I32 { index } }) == i64(result));
            CHECK(reference.result(0, { I32 { index } }) == i64(result));
        }
    }
}

TEST_CASE("Interpreter.moveRangeCopiesOverlappingSlots")
{
    // block (result i64 i64 i64) 1 10 20 30 br 0: the three values move down one slot, over themselves.
    auto const engine = interpreterOfEachDispatch();
    auto module = ModuleBuilder {};
    module.type(FuncType { .params = {}, .results = { binary::I64, binary::I64, binary::I64 } });
    module.function(
        0,
        {},
        blockOf(0x02, typeIndex(0), code({ i64Const(1), i64Const(10), i64Const(20), i64Const(30), br(0) })));
    auto harness = Harness { module, engine };
    CHECK(listingOf(harness).contains("move.range s0, s1, #3"));
    auto const results = harness.outcome(0);
    REQUIRE(results.has_value());
    CHECK(*results == std::vector<Value> { i64(10), i64(20), i64(30) });
}

TEST_CASE("Interpreter.immediateComparesReadThirtyTwoBits")
{
    // An i32 immediate is stored zero-extended: -1 is 0xFFFF'FFFF, which compares as -1 only when read as 32
    // bits. As 64 bits, 1 < -1 would hold.
    auto const engine = interpreterOfEachDispatch();
    auto const compared =
        functionOf({ binary::I32 }, { binary::I32 }, {}, code({ localGet(0), i32Const(-1), op(0x48) }));
    auto const fused = functionOf(
        { binary::I32 },
        { binary::I32 },
        {},
        code({ blockOf(0x02,
                       noValues(),
                       code({ localGet(0), i32Const(-1), op(0x48), brIf(0), i32Const(0), op(0x0F) })),
               i32Const(1) }));
    auto const added = functionOf(
        { binary::I32 }, { binary::I64 }, {}, code({ localGet(0), i32Const(-1), op(0x6A), op(0xAD) }));
    auto comparedHarness = Harness { compared, engine };
    auto fusedHarness = Harness { fused, engine };
    auto addedHarness = Harness { added, engine };
    // Debug code folds no constant and merges no comparison with its branch.
    if (engine.debugCode == DebugCode::Omitted)
    {
        CHECK(listingOf(comparedHarness).contains("i32.lt_s.imm s1, s0, #4294967295"));
        CHECK(listingOf(fusedHarness).contains("i32.lt_s.imm.br_if s0, #4294967295"));
    }
    CHECK(comparedHarness.result(0, { i32(1) }) == i32(0));
    CHECK(comparedHarness.result(0, { i32(-5) }) == i32(1));
    CHECK(fusedHarness.result(0, { i32(1) }) == i32(0));
    CHECK(fusedHarness.result(0, { i32(-5) }) == i32(1));
    // 5 + -1 is 4, its upper 32 bits zero, as i64.extend_i32_u shows.
    CHECK(addedHarness.result(0, { i32(5) }) == i64(4));
}

namespace
{

/// Sample operands of each number kind: zeros, ones, extremes, a NaN, infinities and values just past the
/// integer ranges, so that every kernel's traps and edge cases run.
[[nodiscard]] std::vector<Value> samplesOf(ValueKind kind)
{
    switch (kind)
    {
        case ValueKind::I32:
            return { i32(0),
                     i32(1),
                     i32(7),
                     i32(31),
                     i32(-1),
                     i32(std::numeric_limits<int32_t>::min()),
                     i32(std::numeric_limits<int32_t>::max()) };
        case ValueKind::I64:
            return { i64(0),
                     i64(1),
                     i64(63),
                     i64(-1),
                     i64(std::numeric_limits<int64_t>::min()),
                     i64(std::numeric_limits<int64_t>::max()),
                     i64(0x1'0000'0001) };
        case ValueKind::F32:
            return { F32 { 0 },           F32 { 0x8000'0000 }, F32 { 0x3FC0'0000 }, F32 { 0xC020'0000 },
                     F32 { 0x7FC0'0000 }, F32 { 0x7F80'0000 }, F32 { 0x4F00'0000 }, F32 { 0x5F80'0000 } };
        case ValueKind::F64:
            return { F64 { 0 },
                     F64 { 0x8000'0000'0000'0000 },
                     F64 { 0x3FF8'0000'0000'0000 },
                     F64 { 0xC004'0000'0000'0000 },
                     F64 { 0x7FF8'0000'0000'0000 },
                     F64 { 0x7FF0'0000'0000'0000 },
                     F64 { 0x41E0'0000'0000'0000 },
                     F64 { 0x43F0'0000'0000'0000 } };
        case ValueKind::V128:
        case ValueKind::Ref: break;
    }
    return {};
}

/// The constants a folding row's right operand is tried with, as i32.const or i64.const of @p kind.
[[nodiscard]] std::vector<std::pair<Bytes, Value>> constantsOf(ValueKind kind)
{
    auto constants = std::vector<std::pair<Bytes, Value>> {};
    for (auto const value: { int64_t { 0 },
                             int64_t { 1 },
                             int64_t { 31 },
                             int64_t { -1 },
                             int64_t { std::numeric_limits<int32_t>::min() } })
    {
        if (kind == ValueKind::I32)
            constants.emplace_back(i32Const(static_cast<int32_t>(value)), i32(static_cast<int32_t>(value)));
        else
            constants.emplace_back(i64Const(value), i64(value));
    }
    return constants;
}

/// Every combination of one sample per kind of @p kinds.
[[nodiscard]] std::vector<std::vector<Value>> argumentsOf(std::vector<ValueKind> const& kinds)
{
    auto sets = std::vector<std::vector<Value>> { {} };
    for (auto const kind: kinds)
    {
        auto extended = std::vector<std::vector<Value>> {};
        for (auto const& set: sets)
        {
            for (auto const& sample: samplesOf(kind))
            {
                auto longer = set;
                longer.push_back(sample);
                extended.push_back(std::move(longer));
            }
        }
        sets = std::move(extended);
    }
    return sets;
}

/// What the cases of everyOperationAgreesWithTheReference share: each runs one module on both engines with
/// argument sets, and the operations of its lowering count as executed.
class Agreement
{
  public:
    explicit Agreement(EngineUnderTest engine): _engine { engine } {}

    /// Runs @p module's function 0 on both engines with each of @p argumentSets: the outcomes and the steps
    /// they took must be equal.
    void check(ModuleBuilder const& module,
               std::vector<std::vector<Value>> const& argumentSets,
               StoreLimits limits = {})
    {
        checkFunction(module, {}, 0, argumentSets, limits);
    }

    /// Runs @p module's function @p function on both engines with each of @p argumentSets, the imports bound
    /// to what @p imports adds to each store: the outcomes and the steps they took must be equal.
    void checkFunction(ModuleBuilder const& module,
                       Harness::Imports const& imports,
                       uint32_t function,
                       std::vector<std::vector<Value>> const& argumentSets,
                       StoreLimits limits = {})
    {
        auto reference = Harness { module, Reference, imports, limits };
        auto harness = Harness { module, _engine, imports, limits };
        _executed.merge(operationsOf(*harness.code()));
        for (auto const& args: argumentSets)
        {
            CHECK(harness.outcome(function, args) == reference.outcome(function, args));
            CHECK(harness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
            CHECK(harness.store().chargedStackValues() == 0);
        }
    }

    /// Runs @p module's function 0 on both engines with the arguments @p arguments makes of the reference's
    /// harness, which may name its entities: the stores are alike, so the same addresses name the same.
    void checkWith(ModuleBuilder const& module,
                   std::function<std::vector<std::vector<Value>>(Harness&)> const& arguments,
                   StoreLimits limits = {})
    {
        auto reference = Harness { module, Reference, limits };
        check(module, arguments(reference), limits);
    }

    /// The operations every module checked so far was lowered to.
    [[nodiscard]] std::set<OperationId> const& executed() const noexcept { return _executed; }

  private:
    EngineUnderTest _engine;
    std::set<OperationId> _executed;
};

/// The loop label's type of one i32 param, as type index 1 after a function's type 0.
[[nodiscard]] ModuleBuilder withLoopParam(FuncType const& function,
                                          ValueType param,
                                          std::vector<ValueType> locals,
                                          Bytes body)
{
    auto module = ModuleBuilder {};
    module.type(function);
    module.type(FuncType { .params = { param }, .results = {} });
    module.function(0, std::move(locals), std::move(body));
    return module;
}

/// The address @p value of a memory of @p addressType addresses.
[[nodiscard]] Value addressValue(binary::AddressType addressType, uint64_t value)
{
    if (addressType == binary::AddressType::I64)
        return I64 { value };
    return I32 { static_cast<uint32_t>(value) };
}

/// The value a store of @p kind writes: every byte distinct, a float a NaN with a payload.
[[nodiscard]] Value storedValue(ValueKind kind)
{
    switch (kind)
    {
        case ValueKind::I32: return I32 { 0x89AB'CDEF };
        case ValueKind::I64: return I64 { 0x0123'4567'89AB'CDEF };
        case ValueKind::F32: return F32 { 0x7FA0'0001 };
        default: return F64 { 0xFFF4'0000'0000'0001 };
    }
}

/// @p module with its memories added: memory @p memory of @p addressType addresses, of one page of up to two,
/// starting with 0x80, 0x81, … so that narrow loads show their extension, after a memory 0 of one page where
/// @p memory is 1.
[[nodiscard]] ModuleBuilder withMemories(ModuleBuilder module,
                                         binary::AddressType addressType,
                                         uint32_t memory)
{
    if (memory != 0)
        module.memory(
            binary::Limits { .min = 1, .max = std::nullopt, .addressType = binary::AddressType::I32 });
    module.memory(binary::Limits { .min = 1, .max = 2, .addressType = addressType });
    auto const prefix = memory == 0 ? Bytes { 0x00 } : code({ { 0x02 }, encodeU32(memory) });
    auto const offset = addressType == binary::AddressType::I64 ? i64Const(0) : i32Const(0);
    module.data(code({ prefix, offset, { 0x0B, 0x08, 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0xF7 } }));
    return module;
}

/// Runs the Load or Store row @p row on both engines, to memory @p memory of @p addressType addresses, in
/// bounds and past the end; a store's function loads its bytes back, so that what it wrote is a result.
void checkMemoryAccess(Agreement& agreement,
                       LoweringRow const& row,
                       binary::AddressType addressType,
                       uint32_t memory)
{
    INFO(binary::opcodeInfo(row.opcode).text);
    auto const* access = binary::memoryAccessOf(row.opcode);
    REQUIRE(access != nullptr);
    auto const load = row.form == OperationForm::Load;
    auto const value = ValueType { .kind = access->value };
    auto params =
        std::vector<ValueType> { addressType == binary::AddressType::I64 ? binary::I64 : binary::I32 };
    if (!load)
        params.push_back(value);
    auto const results = load ? std::vector { value } : std::vector<ValueType> {};
    auto const loadBack =
        load ? Bytes {} : code({ localGet(0), memoryInstruction(Opcode::I64Load, 3, memory), op(0x1A) });
    auto const operands = load ? localGet(0) : code({ localGet(0), localGet(1) });
    auto const module = withMemories(
        functionOf(
            params, results, {}, code({ operands, memoryInstruction(row.opcode, 3, memory), loadBack })),
        addressType,
        memory);
    auto argumentSets = std::vector<std::vector<Value>> {};
    for (auto const at: { uint64_t { 0 },
                          uint64_t { 1 },
                          uint64_t { 65'533 },
                          uint64_t { 65'536 },
                          std::numeric_limits<uint64_t>::max() })
    {
        auto arguments = std::vector { addressValue(addressType, at) };
        if (!load)
            arguments.push_back(storedValue(access->value));
        argumentSets.push_back(std::move(arguments));
    }
    agreement.check(module, argumentSets);
}

/// Runs @p row's load of memory 0 of i32 addresses with its address the i32.add of two locals right before
/// it, which lowering fuses into the load's added twin (LoweringRow::added), on both engines: in bounds, at
/// the edge and past it, and with addends whose sum wraps at 2^32, to an address in bounds and to one past
/// them.
void checkAddedLoad(Agreement& agreement, LoweringRow const& row)
{
    INFO(binary::opcodeInfo(row.opcode).text << " fused with i32.add");
    auto const* access = binary::memoryAccessOf(row.opcode);
    REQUIRE(access != nullptr);
    auto const module = withMemories(
        functionOf({ binary::I32, binary::I32 },
                   { ValueType { .kind = access->value } },
                   {},
                   code({ localGet(0), localGet(1), op(0x6A), memoryInstruction(row.opcode, 3, 0) })),
        binary::AddressType::I32,
        0);
    auto argumentSets = std::vector<std::vector<Value>> {};
    for (auto const& [left, right]:
         std::to_array<std::pair<uint32_t, uint32_t>>({ { 0, 0 },
                                                        { 1, 2 },
                                                        { 65'530, 3 },
                                                        { 65'530, 6 },
                                                        { 0xFFFF'FFFF, 1 },
                                                        { 0xFFFF'FFFF, 0xFFFF'FFFF } }))
        argumentSets.push_back({ i32(static_cast<int32_t>(left)), i32(static_cast<int32_t>(right)) });
    agreement.check(module, argumentSets);
}

/// Runs every Load and Store row on both engines, to memory 0 of i32 and of i64 addresses and to memory 1
/// (the indexed operations); and memory.size and memory.grow of each, granted and refused.
void checkMemoryOperations(Agreement& agreement)
{
    for (auto const addressType: { binary::AddressType::I32, binary::AddressType::I64 })
    {
        for (auto const memory: { 0U, 1U })
        {
            INFO((addressType == binary::AddressType::I64 ? "i64" : "i32")
                 << " addresses, memory " << memory);
            // The v128 accesses are Simd_test.cpp's (isVectorOperation()).
            for (auto const& row: LoweringRows)
                if ((row.form == OperationForm::Load || row.form == OperationForm::Store)
                    && !isVectorOperation(row.operation))
                    checkMemoryAccess(agreement, row, addressType, memory);
            if (addressType == binary::AddressType::I32 && memory == 0)
                for (auto const& row: LoweringRows)
                    if (row.form == OperationForm::Load && row.added != row.operation)
                        checkAddedLoad(agreement, row);
            auto const kind = addressType == binary::AddressType::I64 ? binary::I64 : binary::I32;
            auto const size = code({ { 0x3F }, encodeU32(memory) });
            auto const grow = code({ { 0x40 }, encodeU32(memory) });
            auto argumentSets = std::vector<std::vector<Value>> {};
            for (auto const delta:
                 { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 2 }, std::numeric_limits<uint64_t>::max() })
                argumentSets.push_back({ addressValue(addressType, delta) });
            agreement.check(
                withMemories(
                    functionOf({ kind }, { kind, kind, kind }, {}, code({ size, localGet(0), grow, size })),
                    addressType,
                    memory),
                argumentSets);
        }
    }
}

/// The value type of an address of @p addressType.
[[nodiscard]] ValueType addressKindOf(binary::AddressType addressType)
{
    return addressType == binary::AddressType::I64 ? binary::I64 : binary::I32;
}

/// A module of function 0 of @p params to @p results, its body @p body, over two memories of one page, the
/// first of @p first addresses, the second of @p second, and two passive data segments of 8 bytes.
[[nodiscard]] ModuleBuilder withBulkMemories(std::vector<ValueType> params,
                                             std::vector<ValueType> results,
                                             Bytes body,
                                             binary::AddressType first,
                                             binary::AddressType second)
{
    auto module = functionOf(std::move(params), std::move(results), {}, std::move(body));
    module.memory(binary::Limits { .min = 1, .max = std::nullopt, .addressType = first });
    module.memory(binary::Limits { .min = 1, .max = std::nullopt, .addressType = second });
    module.dataCount(2);
    module.data({ 0x01, 0x08, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17 });
    module.data({ 0x01, 0x08, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27 });
    return module;
}

/// Runs memory.fill, memory.copy, memory.init and data.drop on both engines, over memories of either address
/// type and across two memories, in bounds, at the edges and past them; each function loads 8 bytes back at
/// the destination, so that what it wrote is a result.
void checkBulkMemoryOperations(Agreement& agreement)
{
    using binary::AddressType;
    constexpr auto Page = uint64_t { 65'536 };
    for (auto const first: { AddressType::I32, AddressType::I64 })
    {
        for (auto const second: { AddressType::I32, AddressType::I64 })
        {
            INFO("memory 0 of " << (first == AddressType::I64 ? "i64" : "i32") << ", memory 1 of "
                                << (second == AddressType::I64 ? "i64" : "i32") << " addresses");
            auto const a = addressKindOf(first);
            auto const loadBack = code({ localGet(0), memoryInstruction(Opcode::I64Load, 0, 0) });
            auto const at = [first](uint64_t value) {
                return addressValue(first, value);
            };
            auto const threeOperands = code({ localGet(0), localGet(1), localGet(2) });
            // memory.fill of memory 0.
            agreement.check(withBulkMemories({ a, binary::I32, a },
                                             { binary::I64 },
                                             code({ threeOperands, prefixed(11, { 0 }), loadBack }),
                                             first,
                                             second),
                            { { at(0), i32(0x15A), at(16) },
                              { at(Page - 8), i32(7), at(8) },
                              { at(Page - 8), i32(7), at(9) },
                              { at(Page), i32(7), at(0) },
                              { at(1), i32(7), at(~uint64_t { 0 }) } });
            // memory.copy from memory 1, which an init wrote segment 1 to at both its ends, to memory 0, and
            // within memory 0 overlapping either way: the count is of the narrower address type.
            auto const countType = binary::copyCountType(first, second);
            auto const count = [countType](uint64_t value) {
                return addressValue(countType, value);
            };
            auto const sourceAt = [second](uint64_t value) {
                return addressValue(second, value);
            };
            agreement.check(
                withBulkMemories({ a, addressKindOf(second), addressKindOf(countType) },
                                 { binary::I64 },
                                 code({ second == AddressType::I64 ? i64Const(0) : i32Const(0),
                                        i32Const(0),
                                        i32Const(8),
                                        prefixed(8, { 1, 1 }),
                                        second == AddressType::I64 ? i64Const(static_cast<int64_t>(Page - 8))
                                                                   : i32Const(static_cast<int32_t>(Page - 8)),
                                        i32Const(0),
                                        i32Const(8),
                                        prefixed(8, { 1, 1 }),
                                        threeOperands,
                                        prefixed(10, { 0, 1 }),
                                        loadBack }),
                                 first,
                                 second),
                { { at(0), sourceAt(0), count(8) },
                  { at(Page - 8), sourceAt(Page - 8), count(8) },
                  { at(Page - 7), sourceAt(0), count(8) },
                  { at(0), sourceAt(Page - 7), count(8) },
                  { at(0), sourceAt(0), count(~uint64_t { 0 }) } });
            if (first == second)
            {
                // Within one memory, after an init writes a pattern: upwards and downwards by 3.
                auto const origin = first == AddressType::I64 ? i64Const(0) : i32Const(0);
                auto const pattern = code({ origin, i32Const(0), i32Const(8), prefixed(8, { 0, 0 }) });
                agreement.check(
                    withBulkMemories({ a, a, a },
                                     { binary::I64 },
                                     code({ pattern, threeOperands, prefixed(10, { 0, 0 }), loadBack }),
                                     first,
                                     second),
                    { { at(3), at(0), at(8) }, { at(0), at(3), at(5) }, { at(2), at(2), at(8) } });
            }
            // memory.init of memory 1 from segment 1; then data.drop and an init of 0 bytes, which a dropped
            // segment still allows, and of 1, which it does not.
            agreement.check(withBulkMemories({ addressKindOf(second), binary::I32, binary::I32 },
                                             { binary::I64 },
                                             code({ threeOperands,
                                                    prefixed(8, { 1, 1 }),
                                                    localGet(0),
                                                    memoryInstruction(Opcode::I64Load, 0, 1) }),
                                             first,
                                             second),
                            { { sourceAt(0), i32(0), i32(8) },
                              { sourceAt(Page - 8), i32(0), i32(8) },
                              { sourceAt(Page - 7), i32(0), i32(8) },
                              { sourceAt(0), i32(1), i32(8) },
                              { sourceAt(0), i32(8), i32(0) } });
            agreement.check(
                withBulkMemories({ a, binary::I32, binary::I32 },
                                 { binary::I64 },
                                 code({ prefixed(9, { 0 }), threeOperands, prefixed(8, { 0, 0 }), loadBack }),
                                 first,
                                 second),
                { { at(0), i32(0), i32(0) }, { at(0), i32(0), i32(1) } });
        }
    }
}

/// A module of function 0 of @p params to @p results, its body @p body, over two funcref tables of 4
/// elements, the first of @p first addresses, the second of @p second; function 0 in each table's element 1,
/// and two passive element segments of function 0 and a null.
[[nodiscard]] ModuleBuilder withBulkTables(std::vector<ValueType> params,
                                           std::vector<ValueType> results,
                                           Bytes body,
                                           binary::AddressType first,
                                           binary::AddressType second)
{
    auto module = functionOf(std::move(params), std::move(results), {}, std::move(body));
    module.table(binary::TableType { .element = binary::FuncRef,
                                     .limits = { .min = 4, .max = 6, .addressType = first } });
    module.table(binary::TableType { .element = binary::FuncRef,
                                     .limits = { .min = 4, .max = 6, .addressType = second } });
    auto const offset = [](binary::AddressType type) {
        return type == binary::AddressType::I64 ? i64Const(1) : i32Const(1);
    };
    // Active, table 0 and table 1 at 1: function 0.
    module.element(code({ { 0x02, 0x00 }, offset(first), { 0x0B, 0x00, 0x01, 0x00 } }));
    module.element(code({ { 0x02, 0x01 }, offset(second), { 0x0B, 0x00, 0x01, 0x00 } }));
    // Passive, of expressions: function 0, then a null.
    module.element({ 0x05, 0x70, 0x02, 0xD2, 0x00, 0x0B, 0xD0, 0x70, 0x0B });
    module.element({ 0x05, 0x70, 0x02, 0xD0, 0x70, 0x0B, 0xD2, 0x00, 0x0B });
    return module;
}

/// Runs table.get, table.set, table.size, table.grow, table.fill, table.copy, table.init and elem.drop on
/// both engines, over tables of either address type and across two tables, in bounds, at the edges and past
/// them; each function reads an element back with ref.is_null, so that what it wrote is a result. And
/// ref.null, ref.func, ref.is_null and ref.as_non_null.
void checkTableOperations(Agreement& agreement)
{
    using binary::AddressType;
    for (auto const first: { AddressType::I32, AddressType::I64 })
    {
        for (auto const second: { AddressType::I32, AddressType::I64 })
        {
            INFO("table 0 of " << (first == AddressType::I64 ? "i64" : "i32") << ", table 1 of "
                               << (second == AddressType::I64 ? "i64" : "i32") << " addresses");
            auto const a = addressKindOf(first);
            auto const at = [first](uint64_t value) {
                return addressValue(first, value);
            };
            auto const isNullAt = code({ localGet(0), { 0x25, 0x00, 0xD1 } });
            auto const indices =
                std::vector<std::vector<Value>> { { at(0) }, { at(1) },           { at(3) },
                                                  { at(4) }, { at(0xFFFF'FFFF) }, { at(~uint64_t { 0 }) } };
            // table.get, and table.set of a null over function 0 or of function 0 over a null.
            agreement.check(withBulkTables({ a }, { binary::I32 }, isNullAt, first, second), indices);
            agreement.check(withBulkTables({ a },
                                           { binary::I32 },
                                           code({ localGet(0), { 0xD2, 0x00, 0x26, 0x00 }, isNullAt }),
                                           first,
                                           second),
                            indices);
            // table.grow by the delta, with function 0, then table.size: refused past the maximum of 6.
            agreement.check(
                withBulkTables(
                    { a },
                    { a, a },
                    code({ { 0xD2, 0x00 }, localGet(0), prefixed(15, { 0 }), prefixed(16, { 0 }) }),
                    first,
                    second),
                { { at(0) }, { at(2) }, { at(3) }, { at(~uint64_t { 0 }) } });
            // table.fill with function 0.
            agreement.check(
                withBulkTables(
                    { a, a },
                    { binary::I32 },
                    code({ localGet(0), { 0xD2, 0x00 }, localGet(1), prefixed(17, { 0 }), isNullAt }),
                    first,
                    second),
                { { at(0), at(4) },
                  { at(3), at(1) },
                  { at(3), at(2) },
                  { at(4), at(0) },
                  { at(1), at(~uint64_t { 0 }) } });
            // table.copy from table 1 to table 0, its count of the narrower address type.
            auto const countType = binary::copyCountType(first, second);
            auto const count = [countType](uint64_t value) {
                return addressValue(countType, value);
            };
            auto const sourceAt = [second](uint64_t value) {
                return addressValue(second, value);
            };
            agreement.check(
                withBulkTables(
                    { a, addressKindOf(second), addressKindOf(countType) },
                    { binary::I32 },
                    code({ localGet(0), localGet(1), localGet(2), prefixed(14, { 0, 1 }), isNullAt }),
                    first,
                    second),
                { { at(0), sourceAt(1), count(1) },
                  { at(0), sourceAt(0), count(4) },
                  { at(1), sourceAt(0), count(4) },
                  { at(0), sourceAt(1), count(4) },
                  { at(0), sourceAt(0), count(~uint64_t { 0 }) } });
            if (first == second)
            {
                // Within one table, overlapping either way.
                agreement.check(
                    withBulkTables(
                        { a, a, a },
                        { binary::I32 },
                        code({ localGet(0), localGet(1), localGet(2), prefixed(14, { 0, 0 }), isNullAt }),
                        first,
                        second),
                    { { at(0), at(1), at(3) }, { at(2), at(1), at(2) }, { at(1), at(1), at(3) } });
            }
            // table.init of table 1 from segment 3; then elem.drop and an init of 0 elements and of 1.
            agreement.check(withBulkTables({ addressKindOf(second), binary::I32, binary::I32 },
                                           { binary::I32 },
                                           code({ localGet(0),
                                                  localGet(1),
                                                  localGet(2),
                                                  prefixed(12, { 3, 1 }),
                                                  localGet(0),
                                                  { 0x25, 0x01, 0xD1 } }),
                                           first,
                                           second),
                            { { sourceAt(0), i32(0), i32(2) },
                              { sourceAt(2), i32(0), i32(2) },
                              { sourceAt(3), i32(0), i32(2) },
                              { sourceAt(0), i32(1), i32(2) },
                              { sourceAt(0), i32(2), i32(0) } });
            agreement.check(withBulkTables({ a, binary::I32, binary::I32 },
                                           { binary::I32 },
                                           code({ prefixed(13, { 2 }),
                                                  localGet(0),
                                                  localGet(1),
                                                  localGet(2),
                                                  prefixed(12, { 2, 0 }),
                                                  isNullAt }),
                                           first,
                                           second),
                            { { at(0), i32(0), i32(0) }, { at(0), i32(0), i32(1) } });
        }
    }
    // ref.null of an abstract heap, ref.func, ref.is_null, and ref.as_non_null of a null and of a function.
    auto const nullOrNot = [](Harness& harness) {
        return std::vector<std::vector<Value>> { { nullFunc() }, { funcRefOf(harness) } };
    };
    agreement.check(functionOf({}, { binary::ExternRef }, {}, { 0xD0, 0x6F }), { {} });
    {
        auto module = functionOf({}, { binary::FuncRef }, {}, { 0xD2, 0x00 });
        module.element({ 0x03, 0x00, 0x01, 0x00 });
        agreement.check(module, { {} });
    }
    agreement.checkWith(functionOf({ binary::FuncRef }, { binary::I32 }, {}, code({ localGet(0), { 0xD1 } })),
                        nullOrNot);
    agreement.checkWith(
        functionOf({ binary::FuncRef }, { binary::FuncRef }, {}, code({ localGet(0), { 0xD4 } })), nullOrNot);
}

} // namespace

TEST_CASE("Interpreter.everyOperationAgreesWithTheReference")
{
    // Each row of every lowering table runs on both engines, over sample operands: the same results, the
    // same traps, the same steps. Together the modules run every operation lowering emits.
    auto const engine = interpreterOfEachDispatch();
    auto agreement = Agreement { engine };

    // Every Unary, Binary and BinaryImmediate row, over params of its operand types; a folding row's twin
    // with constants for its right operand.
    for (auto const& row: LoweringRows)
    {
        // The vector operators' rows are Simd_test.cpp's (isVectorOperation()).
        if (row.form == OperationForm::Special || row.form == OperationForm::Load
            || row.form == OperationForm::Store || isVectorOperation(row.operation))
            continue;
        auto const& info = binary::opcodeInfo(row.opcode);
        INFO(info.text);
        auto const& signature = binary::signatureInfo(info.signature);
        auto const params = typesOf(signature.paramKinds());
        auto const results = typesOf(signature.resultKinds());
        auto kinds = std::vector<ValueKind> {};
        for (auto const& param: params)
            kinds.push_back(param.kind);
        auto const body = params.size() == 1 ? code({ localGet(0), encodingOf(row.opcode) })
                                             : code({ localGet(0), localGet(1), encodingOf(row.opcode) });
        agreement.check(functionOf(params, results, {}, body), argumentsOf(kinds));
        if (row.form != OperationForm::BinaryImmediate)
            continue;
        for (auto const& [constant, value]: constantsOf(params[1].kind))
        {
            agreement.check(
                functionOf(
                    { params[0] }, results, {}, code({ localGet(0), constant, encodingOf(row.opcode) })),
                argumentsOf({ params[0].kind }));
        }
    }

    // Every MultiplyAddTable row: the addend below the factors, three params of the mul's operand type.
    for (auto const& row: MultiplyAddTable)
    {
        INFO(binary::opcodeInfo(row.multiply).text << " with " << binary::opcodeInfo(row.add).text);
        auto const type =
            typesOf(binary::signatureInfo(binary::opcodeInfo(row.multiply).signature).paramKinds()).front();
        agreement.check(functionOf({ type, type, type },
                                   { type },
                                   {},
                                   code({ localGet(0),
                                          localGet(1),
                                          localGet(2),
                                          encodingOf(row.multiply),
                                          encodingOf(row.add) })),
                        argumentsOf({ type.kind, type.kind, type.kind }));
    }

    // Every FusionTable row: br_if to a block and to a loop, if, each over slots and over a constant.
    for (auto const& row: FusionTable)
    {
        auto const& info = binary::opcodeInfo(row.compare);
        INFO(info.text << " with " << binary::opcodeInfo(row.branch).text);
        auto const params = typesOf(binary::signatureInfo(info.signature).paramKinds());
        auto const kind = params.front().kind;
        auto const unary = params.size() == 1;
        auto operandSets = std::vector<std::pair<Bytes, std::vector<ValueType>>> {};
        operandSets.emplace_back(unary ? localGet(0) : code({ localGet(0), localGet(1) }), params);
        if (!unary)
        {
            for (auto const& [constant, value]: constantsOf(kind))
                operandSets.emplace_back(code({ localGet(0), constant }),
                                         std::vector<ValueType> { params[0] });
        }
        for (auto const& [operands, operandParams]: operandSets)
        {
            auto kinds = std::vector<ValueKind>(operandParams.size(), kind);
            auto const compared = code({ operands, encodingOf(row.compare) });
            if (row.branch == Opcode::BrIf)
            {
                agreement.check(
                    functionOf(
                        operandParams,
                        { binary::I32 },
                        {},
                        code({ blockOf(0x02, noValues(), code({ compared, brIf(0), i32Const(0), op(0x0F) })),
                               i32Const(1) })),
                    argumentsOf(kinds));
                // To a loop: a comparison that holds spins until the step budget runs out.
                agreement.check(
                    functionOf(operandParams,
                               { binary::I32 },
                               {},
                               code({ blockOf(0x03, noValues(), code({ compared, brIf(0) })), i32Const(1) })),
                    argumentsOf(kinds),
                    StoreLimits { .maxSteps = 20 });
            }
            else
                agreement.check(
                    functionOf(
                        operandParams,
                        { binary::I32 },
                        {},
                        code({ compared,
                               blockOf(0x04, { 0x7F }, code({ i32Const(1), { 0x05 }, i32Const(0) })) })),
                    argumentsOf(kinds));
        }
    }

    // The operations of a body of their own and the conditional branches, a case each.
    auto const i32s = argumentsOf({ ValueKind::I32 });
    auto const nullOrNot = [](Harness& harness) {
        return std::vector<std::vector<Value>> { { nullFunc() }, { funcRefOf(harness) } };
    };
    auto const nullOrNotWithCount = [](Harness& harness) {
        return std::vector<std::vector<Value>> { { nullFunc(), i32(3) }, { funcRefOf(harness), i32(3) } };
    };
    agreement.check(functionOf({}, {}, {}, unreachable()), { {} });
    agreement.check(functionOf({ binary::I32 }, { binary::I32 }, {}, localGet(0)), i32s);
    agreement.check(functionOf({}, { binary::I32 }, {}, i32Const(7)), { {} });
    agreement.checkWith(functionOf({ binary::FuncRef }, { binary::FuncRef }, {}, localGet(0)), nullOrNot);
    agreement.check(functionOf({ binary::I32, binary::I32, binary::I32 },
                               { binary::I32 },
                               {},
                               code({ localGet(0), localGet(1), localGet(2), op(0x1B) })),
                    argumentsOf({ ValueKind::I32, ValueKind::I32, ValueKind::I32 }));
    agreement.check(functionOf({ binary::V128, binary::V128, binary::I32 },
                               { binary::V128 },
                               {},
                               code({ localGet(0), localGet(1), localGet(2), op(0x1B) })),
                    { { V128 { .lanes = { 1, 2 } }, V128 { .lanes = { 3, 4 } }, i32(0) },
                      { V128 { .lanes = { 1, 2 } }, V128 { .lanes = { 3, 4 } }, i32(1) } });
    {
        auto globals = functionOf(
            {}, { binary::I64 }, {}, code({ op(0x23, 0), i64Const(1), op(0x7C), op(0x24, 0), op(0x23, 0) }));
        globals.global(GlobalType { .type = binary::I64, .mutability = Mutability::Var }, i64Const(5));
        agreement.check(globals, { {}, {}, {} });
    }
    {
        // A vector global moves two slots each way (GlobalGet128, GlobalSet128).
        auto vectorGlobal = functionOf(
            { binary::V128 }, { binary::V128 }, {}, code({ localGet(0), op(0x24, 0), op(0x23, 0) }));
        auto vectorZero = std::vector<uint8_t> { 0xFD, 0x0C };
        vectorZero.resize(vectorZero.size() + 16, 0x00);
        vectorGlobal.global(GlobalType { .type = binary::V128, .mutability = Mutability::Var }, vectorZero);
        agreement.check(vectorGlobal, { { V128 { .lanes = { 7, 8 } } } });
    }
    agreement.check(
        functionOf({}, { binary::I32 }, {}, code({ blockOf(0x02, noValues(), br(0)), i32Const(3) })), { {} });
    agreement.check(
        functionOf(
            { binary::I32 },
            { binary::I32 },
            {},
            code({ localGet(0), blockOf(0x04, { 0x7F }, code({ i32Const(1), { 0x05 }, i32Const(2) })) })),
        i32s);
    agreement.check(
        functionOf({ binary::I32 },
                   { binary::I32 },
                   {},
                   code({ blockOf(0x02, noValues(), code({ localGet(0), brIf(0), i32Const(5), op(0x0F) })),
                          i32Const(6) })),
        i32s);
    // br_if.move: the branch leaves 99 behind.
    agreement.check(
        functionOf(
            { binary::I32, binary::I32 },
            { binary::I32 },
            {},
            blockOf(0x02, { 0x7F }, code({ i32Const(99), localGet(0), localGet(1), brIf(0), drop() }))),
        argumentsOf({ ValueKind::I32, ValueKind::I32 }));
    for (auto const& shape: countDowns())
        agreement.check(shape.module, { { i32(shape.argument) }, { i32(1) }, { i32(2) } });
    // br_on_null, to a block and to a loop, moving a value it leaves 99 under, or none.
    agreement.checkWith(
        functionOf({ binary::FuncRef },
                   { binary::I32 },
                   {},
                   code({ blockOf(0x02,
                                  noValues(),
                                  code({ localGet(0), { 0xD5, 0x00 }, drop(), i32Const(1), op(0x0F) })),
                          i32Const(0) })),
        nullOrNot);
    agreement.checkWith(
        functionOf(
            { binary::FuncRef },
            { binary::I32 },
            {},
            code({ blockOf(0x03, noValues(), code({ localGet(0), { 0xD5, 0x00 }, drop() })), i32Const(1) })),
        nullOrNot,
        StoreLimits { .maxSteps = 20 });
    agreement.checkWith(
        functionOf({ binary::FuncRef },
                   { binary::I32 },
                   {},
                   blockOf(0x02,
                           { 0x7F },
                           code({ i32Const(99), i32Const(5), localGet(0), { 0xD5, 0x00 }, drop(), drop() }))),
        nullOrNot);
    agreement.checkWith(
        withLoopParam(
            FuncType { .params = { binary::FuncRef, binary::I32 }, .results = { binary::I32 } },
            binary::I32,
            {},
            code({ localGet(1),
                   blockOf(0x03,
                           typeIndex(1),
                           code({ localGet(1), localGet(0), { 0xD5, 0x00 }, drop(), drop(), drop() })),
                   i32Const(7) })),
        nullOrNotWithCount,
        StoreLimits { .maxSteps = 20 });
    // br_on_non_null, to a block and to a loop, moving the reference over a value it leaves behind, or not.
    agreement.checkWith(
        functionOf({ binary::FuncRef },
                   { binary::FuncRef },
                   {},
                   blockOf(0x02, { 0x70 }, code({ localGet(0), { 0xD6, 0x00 }, localGet(0) }))),
        nullOrNot);
    agreement.checkWith(
        functionOf({ binary::FuncRef },
                   { binary::FuncRef },
                   {},
                   blockOf(0x02,
                           { 0x70 },
                           code({ i32Const(99), localGet(0), { 0xD6, 0x00 }, drop(), localGet(0) }))),
        nullOrNot);
    agreement.checkWith(
        withLoopParam(
            FuncType { .params = { binary::FuncRef }, .results = { binary::I32 } },
            binary::FuncRef,
            {},
            code({ localGet(0), blockOf(0x03, typeIndex(1), code({ { 0xD6, 0x00 } })), i32Const(1) })),
        nullOrNot,
        StoreLimits { .maxSteps = 20 });
    agreement.checkWith(
        withLoopParam(FuncType { .params = { binary::FuncRef }, .results = { binary::I32 } },
                      binary::FuncRef,
                      {},
                      code({ localGet(0),
                             blockOf(0x03, typeIndex(1), code({ localGet(0), { 0xD6, 0x00 }, drop() })),
                             i32Const(1) })),
        nullOrNot,
        StoreLimits { .maxSteps = 20 });
    // br to the function's own label, a return.
    agreement.check(functionOf({}, { binary::I32 }, {}, code({ i32Const(5), br(0) })), { {} });
    // Dead code cuts a block's two results, one entry, in the middle: the second block takes one as its
    // param.
    {
        auto module = ModuleBuilder {};
        module.type(FuncType { .params = {}, .results = { binary::I32 } });
        module.type(FuncType { .params = {}, .results = { binary::I32, binary::I32 } });
        module.type(FuncType { .params = { binary::I32 }, .results = {} });
        module.function(0,
                        {},
                        code({ blockOf(0x02, typeIndex(1), code({ i32Const(1), i32Const(2), br(0) })),
                               blockOf(0x02, typeIndex(2), unreachable()),
                               drop(),
                               i32Const(3) }));
        agreement.check(module, { {} });
    }
    // move.range and br_table.
    {
        auto module = ModuleBuilder {};
        module.type(FuncType { .params = {}, .results = { binary::I64, binary::I64, binary::I64 } });
        module.function(0,
                        {},
                        blockOf(0x02,
                                typeIndex(0),
                                code({ i64Const(1), i64Const(10), i64Const(20), i64Const(30), br(0) })));
        agreement.check(module, { {} });
    }

    // Calls by code index: f0(x) = return_call f1(f1(x)), f1(x) = x + 3.
    {
        auto module = ModuleBuilder {};
        module.type(FuncType { .params = { binary::I32 }, .results = { binary::I32 } });
        module.function(0, {}, code({ localGet(0), op(0x10, 1), op(0x12, 1) }));
        module.function(0, {}, code({ localGet(0), i32Const(3), op(0x6A) }));
        agreement.check(module, argumentsOf({ ValueKind::I32 }));
    }
    // Calls of an import, a host function: f1(x) = return_call double(double(x)). The host function invoked
    // directly too, by the embedder.
    {
        auto module = ModuleBuilder {};
        module.type(FuncType { .params = { binary::I32 }, .results = { binary::I32 } });
        module.importFunction("env", "double", 0);
        module.function(0, {}, code({ localGet(0), op(0x10, 0), op(0x12, 0) }));
        auto const doubling = [](isoline::runtime::Store& store) {
            auto const host = store.addHostFunction(
                FuncType { .params = { binary::I32 }, .results = { binary::I32 } },
                isoline::runtime::makeHostFunction(
                    [](isoline::runtime::HostContext&,
                       std::span<Value const> args,
                       std::span<Value> results) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
                        results[0] = I32 { std::get<I32>(args[0]).bits * 2 };
                        return {};
                    }));
            REQUIRE(host.has_value());
            return std::vector { isoline::runtime::ExternValue { .kind = binary::ExternKind::Func,
                                                                 .address = *host } };
        };
        agreement.checkFunction(module, doubling, 1, argumentsOf({ ValueKind::I32 }));
        agreement.checkFunction(module, doubling, 0, argumentsOf({ ValueKind::I32 }));
    }
    // Calls through a table: f0(i, x) = return_call_indirect[i] f1(call_indirect[i](x)), over the table
    // [f1, f2, null] of type 1's f1 and type 2's f2: a call, a type mismatch, an uninitialized and an
    // undefined element.
    {
        auto module = ModuleBuilder {};
        module.type(FuncType { .params = { binary::I32, binary::I32 }, .results = { binary::I32 } });
        module.type(FuncType { .params = { binary::I32 }, .results = { binary::I32 } });
        module.type(FuncType { .params = {}, .results = { binary::I32 } });
        module.table(binary::TableType {
            .element = binary::FuncRef,
            .limits = { .min = 3, .max = std::nullopt, .addressType = binary::AddressType::I32 } });
        module.function(
            0,
            {},
            code({ localGet(1), localGet(0), { 0x11, 0x01, 0x00 }, localGet(0), { 0x13, 0x01, 0x00 } }));
        module.function(1, {}, code({ localGet(0), i32Const(3), op(0x6A) }));
        module.function(2, {}, i32Const(9));
        module.element(code({ { 0x00 }, i32Const(0), { 0x0B, 0x02, 0x01, 0x02 } }));
        auto argumentSets = std::vector<std::vector<Value>> {};
        for (auto const index: { 0, 1, 2, 3, -1 })
            for (auto const value: { 0, 7 })
                argumentSets.push_back({ i32(index), i32(value) });
        agreement.check(module, argumentSets);
    }
    // Calls of a reference: f0(r, x) = return_call_ref r(call_ref r(x)), of f1 (of type 0) and of a null.
    {
        auto module = ModuleBuilder {};
        module.type(FuncType { .params = { binary::I32 }, .results = { binary::I32 } });
        module.type(FuncType { .params = { binary::concreteRef(0, binary::Nullable::Yes), binary::I32 },
                               .results = { binary::I32 } });
        module.function(
            1, {}, code({ localGet(1), localGet(0), { 0x14, 0x00 }, localGet(0), { 0x15, 0x00 } }));
        module.function(0, {}, code({ localGet(0), i32Const(3), op(0x6A) }));
        agreement.checkWith(module, [](Harness& reference) {
            auto const function = Value { Ref { .kind = RefKind::Func,
                                                .heap = { .kind = AbstractHeapType::Func },
                                                .address = reference.function(1) } };
            return std::vector<std::vector<Value>> { { function, i32(4) }, { nullFunc(), i32(4) } };
        });
    }

    checkMemoryOperations(agreement);
    checkBulkMemoryOperations(agreement);
    checkTableOperations(agreement);

    // No lowering emits nop, which lowers to nothing, nor a debug stop, which only debug code holds
    // (Dispatch.debugLoopsRunHandAssembledCode); the vector operations, the v128 accesses and wide
    // arithmetic are Simd_test.cpp's, which checks that every one of them runs (isVectorOperation()), and the
    // exception operations Exceptions_test.cpp's (Exceptions.everyExceptionOperationRuns), the threads
    // operations and shared memories' plain accesses InterpreterThreads', and the GC operations
    // Dispatch.gcRowsOnEveryDispatch's and InterpreterGc's.
    // Debug code merges nothing, so it holds none of the fused operations and immediate twins.
    if (engine.debugCode == DebugCode::Emitted)
    {
        CHECK(agreement.executed().contains(OperationId::DebugStop));
        return;
    }
    for (auto const& row: OperationTable)
    {
        INFO(row.name);
        if (isVectorOperation(row.id) || row.family == isoline::interpreter::OperationFamily::Exceptions
            || row.family == isoline::interpreter::OperationFamily::Atomics
            || row.family == isoline::interpreter::OperationFamily::InlineAtomics
            || row.family == isoline::interpreter::OperationFamily::Aggregates
            || row.id == OperationId::LoadShared || row.id == OperationId::StoreShared)
            continue;
        CHECK(agreement.executed().contains(row.id)
              != (row.id == OperationId::Nop || row.id == OperationId::DebugStop));
    }
}

// The contract test below ends the process at a failed Require, so it is hidden from the unit run:
// tests/CMakeLists.txt runs it in a process of its own and expects the Require's text.

TEST_CASE("Contract.Interpreter.dispatchMustBeAvailable", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    // One past the last Dispatch: no build compiles it.
    auto const uncompiled = static_cast<isoline::interpreter::Dispatch>(
        std::to_underlying(isoline::interpreter::Dispatch::TailCall) + 1);
    std::ignore = isoline::interpreter::Interpreter { uncompiled };
    FAIL("SURVIVED: an interpreter for a dispatch this build did not compile");
}

// Production code and debug code run through dispatch code of their own, so an interpreter of one refuses a
// module of the other, as it refuses another dispatch's, at the callee it resolves.

TEST_CASE("Contract.Interpreter.debugCodeNeedsItsInterpreter", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto const module = factorial();
    auto harness =
        Harness { module,
                  interpreterUnder(isoline::interpreter::bestDispatch()),
                  [&module](isoline::interpreter::LoweredModule const& production) {
                      return isoline::interpreter::testing::lowered(
                          isoline::interpreter::testing::validated(module),
                          isoline::interpreter::LoweringConfig { .dispatch = production.dispatch(),
                                                                 .debugCode = DebugCode::Emitted });
                  } };
    std::ignore = harness.outcome(0, { I64 { 3 } });
    FAIL("SURVIVED: debug code run by a production interpreter");
}

TEST_CASE("Contract.Interpreter.productionCodeNeedsItsInterpreter", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto const module = factorial();
    auto harness =
        Harness { module,
                  isoline::interpreter::testing::debugInterpreterUnder(isoline::interpreter::bestDispatch()),
                  [&module](isoline::interpreter::LoweredModule const& debug) {
                      return isoline::interpreter::testing::lowered(
                          isoline::interpreter::testing::validated(module),
                          isoline::interpreter::LoweringConfig { .dispatch = debug.dispatch() });
                  } };
    std::ignore = harness.outcome(0, { I64 { 3 } });
    FAIL("SURVIVED: production code run by a debug interpreter");
}

// An embedder's call made with the store's budget lent (PollGate::lend()), as a compiled stub that forgot to
// settle would leave it, is refused before its entry frame is charged (runtime::invokeChecked(), owner ruling
// 1 of #416 milestone 2): HostFailure{LeafReentry}, nothing run or charged, the lease left as it was. So the
// entry frame's own check (Store::chargeFrame()) is out of an embedder's reach; it is held by
// Contract.Store.lentBudgetForbidsChargingFrames.

TEST_CASE("Interpreter.heapBytesBoundSaturates")
{
    // The limits are an embedder's, up to the largest: a bound that wrapped would admit any guest.
    using isoline::interpreter::HeapBoundInputs;
    using isoline::interpreter::heapBytesBound;
    constexpr auto Largest = std::numeric_limits<uint64_t>::max();
    static constexpr auto Usual =
        HeapBoundInputs { .maxStackValues = 1'000, .maxCallDepth = 1'000, .invocations = 2 };
    constexpr auto With = [](uint64_t HeapBoundInputs::* input, uint64_t value) {
        auto inputs = Usual;
        inputs.*input = value;
        return heapBytesBound(inputs);
    };
    STATIC_CHECK(With(&HeapBoundInputs::maxStackValues, Largest) == Largest);
    STATIC_CHECK(With(&HeapBoundInputs::invocations, Largest) == Largest);
    STATIC_CHECK(With(&HeapBoundInputs::resultsPerInvocation, Largest) == Largest);
    // Every active frame costs a value: no more depth than the budget holds counts.
    STATIC_CHECK(With(&HeapBoundInputs::maxCallDepth, Largest) == heapBytesBound(Usual));
    STATIC_CHECK(heapBytesBound({ .maxStackValues = Largest,
                                  .maxCallDepth = Largest,
                                  .invocations = Largest,
                                  .resultsPerInvocation = Largest })
                 == Largest);
    // A larger limit never lowers it, wherever a term or the sum stops fitting.
    for (auto const input: { &HeapBoundInputs::maxStackValues,
                             &HeapBoundInputs::invocations,
                             &HeapBoundInputs::resultsPerInvocation })
        for (auto const shift: std::views::iota(1, 64))
        {
            CAPTURE(shift);
            CHECK(With(input, uint64_t { 1 } << shift) >= With(input, uint64_t { 1 } << (shift - 1)));
        }
}

TEST_CASE("Interpreter.aCallWithTheBudgetLentIsRefused")
{
    auto harness = Harness { factorial(), interpreterUnder(isoline::interpreter::bestDispatch()) };
    auto& store = harness.store();
    auto const stepsBefore = store.used(Limit::Steps); // instantiation's
    auto gate = isoline::runtime::PollGate { store };
    auto const lent = gate.lend();
    auto const refused = harness.outcome(0, { i64(3) });
    REQUIRE_FALSE(refused.has_value());
    auto const* const failure = std::get_if<isoline::runtime::HostFailure>(&refused.error());
    REQUIRE(failure != nullptr);
    CHECK(failure->kind == isoline::runtime::HostFailureKind::LeafReentry);
    CHECK(store.budgetState() == isoline::runtime::BudgetState::Lent);
    CHECK(store.invocationDepth() == 0);
    CHECK(store.chargedStackValues() == 0);
    gate.settle(lent, lent);
    CHECK(store.used(Limit::Steps) == stepsBefore);
    // Settled, the same call runs.
    CHECK(harness.result(0, { i64(3) }) == i64(6));
}

// A host function that lends the budget, as a compiled stub that forgot to settle would, ends the process at
// the next frame's check, not at the invocation's end. Its call back is refused (runtime::invokeChecked()),
// so that check is its own frame's release, which the interpreter's host call makes
// (runtime::callHostFunction()). The row's text is the frame's check, not ~InvocationScope's.

TEST_CASE("Contract.Interpreter.lentBudgetEndsAtAReentryFrame", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    // f1() calls the host, which lends the budget and calls f2() back.
    auto module = ModuleBuilder {};
    module.type(FuncType {});
    module.importFunction("env", "lendAndCall", 0);
    module.function(0, {}, code({ op(0x10, 0) }));
    module.function(0, {}, {});
    auto reentry = isoline::runtime::FuncAddr {};
    auto const imports = [&reentry](isoline::runtime::Store& store) {
        auto const host = store.addHostFunction(
            FuncType {},
            isoline::runtime::makeHostFunction([&store, &reentry](isoline::runtime::HostContext& context,
                                                                  std::span<Value const>,
                                                                  std::span<Value>) noexcept
                                                   -> std::expected<void, isoline::runtime::Abrupt> {
                auto gate = isoline::runtime::PollGate { store };
                std::ignore = gate.lend();
                return context.invoke(reentry, {}, {});
            }));
        REQUIRE(host.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = binary::ExternKind::Func,
                                                             .address = *host } };
    };
    auto harness = Harness { module, interpreterUnder(isoline::interpreter::bestDispatch()), imports };
    reentry = harness.function(2);
    std::ignore = harness.outcome(1);
    FAIL("SURVIVED: an interpreter frame re-entered with the budget lent");
}
