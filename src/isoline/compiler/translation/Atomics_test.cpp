// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/BranchHints.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/translation/Atomics.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/runtime/Interrupt.hpp>

using isoline::Feature;
using isoline::binary::AddressType;
using isoline::binary::AtomicAccessTable;
using isoline::binary::AtomicOperation;
using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::Limits;
using isoline::binary::MemoryType;
using isoline::binary::Opcode;
using isoline::binary::Sharing;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::drop;
using isoline::binary::testing::encodeName;
using isoline::binary::testing::encodeU32;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::localGet;
using isoline::compiler::ObserverPolls;
using isoline::compiler::intermediate::ContextValue;
using isoline::compiler::intermediate::Effect;
using isoline::compiler::intermediate::effectOf;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::ValueId;
using isoline::compiler::translation::emitsPoll;
using isoline::compiler::translation::reloadsSharedBounds;
using isoline::compiler::translation::sharedOperationOf;
using isoline::runtime::PollSite;
using namespace isoline::compiler::translation::testing;

namespace
{

/// The memory type of one page, at most @p maximum, @p sharing.
MemoryType memoryType(Sharing sharing, uint64_t maximum = 2)
{
    return MemoryType { .limits = Limits { .min = 1, .max = maximum, .addressType = AddressType::I32 },
                        .sharing = sharing };
}

/// An atomic @p opcode of @p memory at offset 0, naturally aligned.
Bytes atomic(Opcode opcode, uint32_t memory = 0)
{
    auto const alignment = isoline::binary::naturalAlignmentOf(opcode).value_or(0);
    auto const flags =
        memory == 0 ? encodeU32(alignment) : code({ encodeU32(alignment | 0x40U), encodeU32(memory) });
    return code({ opcodeBytes(opcode), flags, encodeU32(0) });
}

/// A plain i32.load of @p memory at offset 0.
Bytes plainLoad(uint32_t memory = 0)
{
    return access(Opcode::I32Load, memory, 0);
}

/// A module of the memories @p memories and one function (i32) -> i32 of @p body.
ModuleBuilder moduleOf(std::vector<MemoryType> const& memories, Bytes body)
{
    auto builder = oneFunction(FuncType { .params = { I32 }, .results = { I32 } }, {}, std::move(body));
    for (auto const& memory: memories)
        builder.memory(memory);
    return builder;
}

/// The options that lower threads, with @p polls.
Options threads(ObserverPolls polls = ObserverPolls::Omitted)
{
    return Options { .features = isoline::compiler::compiledFeatures().with(Feature::Threads),
                     .observerPolls = polls };
}

/// The instruction of @p function that defines @p value.
uint32_t definitionOf(Function const& function, ValueId value)
{
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
    {
        auto const results = function.operands(function.instruction(index).results);
        if (std::ranges::contains(results, value))
            return index;
    }
    FAIL("no instruction defines the value");
    return 0;
}

/// The bound operand of @p function's check @p index (checkMemory(index, base, bound)).
ValueId boundOf(Function const& function, uint32_t index)
{
    return function.operands(function.instruction(index).operands)[2];
}

/// The immediates of @p function's instruction @p index.
std::span<uint64_t const> immediatesOf(Function const& function, uint32_t index)
{
    return function.immediates(function.instruction(index).immediates);
}

/// Whether @p function's instruction @p index loads memory 0's bound from the context.
bool loadsMemory0Bound(Function const& function, uint32_t index)
{
    auto const& instruction = function.instruction(index);
    return instruction.operation == Operation::LoadContext
           && immediatesOf(function, index)[0] == std::to_underlying(ContextValue::Memory0Bound);
}

/// Runs the passes over @p translated's function, verifying it after each pass.
/// @return What runPasses() returns; the function is rewritten in place.
isoline::compiler::optimization::PassOutcome runVerifiedPasses(Translated& translated)
{
    REQUIRE(translated.function.has_value());
    auto& memory = translated.memory;
    auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*translated.module, memory);
    auto const config = isoline::compiler::CompileConfig { isoline::compiler::machine::TargetDescription {},
                                                           isoline::runtime::ExecutionMode::Production };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
    auto context = isoline::compiler::optimization::PassContext {
        .module = *translated.module,
        .config = config,
        .interruption = interruption,
        .memory = memory,
        .verification = isoline::compiler::optimization::Verification::AfterEachPass,
        .codeIndex = 0,
        .memoryMinimumBytes = minimums
    };
    return isoline::compiler::optimization::runPasses(*translated.function, context);
}

/// The polls of @p function at @p site.
std::vector<uint32_t> pollsAt(Function const& function, PollSite site)
{
    auto polls = std::vector<uint32_t> {};
    for (auto const index: instructionsOf(function, Operation::Poll))
        if (immediatesOf(function, index)[0] == std::to_underlying(site))
            polls.push_back(index);
    return polls;
}

/// Whether any instruction of @p function is Effect::Atomic.
bool hasAtomicEffect(Function const& function)
{
    return std::ranges::any_of(
        std::views::iota(uint32_t { 0 }, function.instructionCount()),
        [&](uint32_t index) { return effectOf(function.instruction(index).operation) == Effect::Atomic; });
}

} // namespace

TEST_CASE("Translation.atomicInvalidatesSharedBound")
{
    // An atomic on a shared memory is in the Atomic set (D4): the plain access after it checks against a
    // bound read after it, memory 0's a context load, another memory's a memoryBound of its own.
    SECTION("memory 0")
    {
        auto const translated = translateOf(moduleOf({ memoryType(Sharing::Shared) },
                                                     code({ localGet(0),
                                                            i32Const(1),
                                                            atomic(Opcode::I32AtomicReadModifyWriteAdd),
                                                            drop(),
                                                            localGet(0),
                                                            plainLoad() })),
                                            threads());
        auto const& function = *translated->function;
        auto const atomicIndex = instructionsOf(function, Operation::AtomicReadModifyWrite).at(0);
        auto const checks = instructionsOf(function, Operation::CheckMemory);
        REQUIRE(checks.size() == 2);
        auto const bound = definitionOf(function, boundOf(function, checks[1]));
        CHECK(bound > atomicIndex);
        CHECK(loadsMemory0Bound(function, bound));
        CHECK(boundOf(function, checks[0]) != boundOf(function, checks[1]));
    }
    SECTION("another memory")
    {
        auto const translated = translateOf(
            moduleOf(
                { memoryType(Sharing::Unshared), memoryType(Sharing::Shared) },
                code({ localGet(0), atomic(Opcode::I32AtomicLoad, 1), drop(), localGet(0), plainLoad(1) })),
            threads());
        auto const& function = *translated->function;
        auto const atomicIndex = instructionsOf(function, Operation::AtomicLoad).at(0);
        auto const checks = instructionsOf(function, Operation::CheckMemory);
        REQUIRE(checks.size() == 2);
        auto const bound = definitionOf(function, boundOf(function, checks[1]));
        CHECK(bound > atomicIndex);
        CHECK(function.instruction(bound).operation == Operation::MemoryBound);
    }
}

TEST_CASE("Translation.memorySizeIsSeqCstAndInvalidates")
{
    // memory.size of a shared memory is a sequentially consistent read of its length (sharedMemorySize,
    // Effect::Atomic), which becomes its bound; the other shared memories' bounds are read again after it.
    auto const shared = memoryType(Sharing::Shared);
    auto const translated = translateOf(moduleOf({ shared, shared },
                                                 code({ withIndices(Opcode::MemorySize, { 1 }),
                                                        drop(),
                                                        localGet(0),
                                                        plainLoad(1),
                                                        drop(),
                                                        localGet(0),
                                                        plainLoad(0) })),
                                        threads());
    auto const& function = *translated->function;
    auto const size = instructionsOf(function, Operation::SharedMemorySize);
    REQUIRE(size.size() == 1);
    CHECK(effectOf(Operation::SharedMemorySize) == Effect::Atomic);
    CHECK(immediatesOf(function, size[0])[0] == 1);
    auto const checks = instructionsOf(function, Operation::CheckMemory);
    REQUIRE(checks.size() == 2);
    // Memory 1's bound is what memory.size read; memory 0's was loaded again after it.
    CHECK(definitionOf(function, boundOf(function, checks[0])) == size[0]);
    auto const memory0Bound = definitionOf(function, boundOf(function, checks[1]));
    CHECK(memory0Bound > size[0]);
    CHECK(loadsMemory0Bound(function, memory0Bound));
    // memory.size of memory 0 itself: what it read is memory 0's bound, never loaded again over it.
    auto const ofMemory0 = translateOf(
        moduleOf({ shared },
                 code({ withIndices(Opcode::MemorySize, { 0 }), drop(), localGet(0), plainLoad(0) })),
        threads());
    auto const& memory0 = *ofMemory0->function;
    auto const size0 = instructionsOf(memory0, Operation::SharedMemorySize).at(0);
    for (auto const index: std::views::iota(size0, memory0.instructionCount()))
        CHECK_FALSE(loadsMemory0Bound(memory0, index));
    CHECK(definitionOf(memory0, boundOf(memory0, instructionsOf(memory0, Operation::CheckMemory).at(0)))
          == size0);
    // An unshared memory's memory.size stays its bound, shifted.
    auto const unshared = translateOf(
        moduleOf({ memoryType(Sharing::Unshared) }, code({ withIndices(Opcode::MemorySize, { 0 }) })),
        threads());
    CHECK(instructionsOf(*unshared->function, Operation::SharedMemorySize).empty());
}

TEST_CASE("Translation.schedulePointPollInvalidatesSharedBoundWhenEmitted")
{
    // Under ObserverPolls::Emitted a loop's back-edge poll is a schedule point, where another agent may grow
    // the memory: memory 0's bound is loaded again right after it. Without an observer it is not.
    auto const body = code(
        { { 0x03, 0x40 }, localGet(0), plainLoad(), drop(), localGet(0), { 0x0D, 0x00, 0x0B }, i32Const(0) });
    for (auto const polls: { ObserverPolls::Omitted, ObserverPolls::Emitted })
    {
        INFO(std::to_underlying(polls));
        auto const translated = translateOf(moduleOf({ memoryType(Sharing::Shared) }, body), threads(polls));
        auto const& function = *translated->function;
        auto const backEdges = pollsAt(function, PollSite::LoopBackEdge);
        REQUIRE(backEdges.size() == 1);
        auto const reloads =
            backEdges[0] + 1 < function.instructionCount() && loadsMemory0Bound(function, backEdges[0] + 1);
        CHECK(reloads == (polls == ObserverPolls::Emitted));
        CHECK(reloadsSharedBounds(PollSite::LoopBackEdge, polls) == (polls == ObserverPolls::Emitted));
    }
    // On an unshared memory nothing is loaded again, emitted or not.
    auto const unshared =
        translateOf(moduleOf({ memoryType(Sharing::Unshared) }, body), threads(ObserverPolls::Emitted));
    auto const backEdge = pollsAt(*unshared->function, PollSite::LoopBackEdge).at(0);
    CHECK_FALSE(loadsMemory0Bound(*unshared->function, backEdge + 1));
    // Nor without a memory: the schedule point has no bound to load again.
    auto const memoryless =
        translateOf(moduleOf({}, code({ { 0x03, 0x40 }, localGet(0), { 0x0D, 0x00, 0x0B }, i32Const(0) })),
                    threads(ObserverPolls::Emitted));
    auto const memorylessBackEdge = pollsAt(*memoryless->function, PollSite::LoopBackEdge).at(0);
    CHECK(memoryless->function->instruction(memorylessBackEdge + 1).operation != Operation::LoadContext);
    // Every schedule point reloads under Emitted, and only those.
    for (auto const& row: isoline::runtime::PollSiteTable)
        CHECK(reloadsSharedBounds(row.site, ObserverPolls::Emitted)
              == (row.schedulePoint == isoline::runtime::SchedulePoint::Yes));
}

TEST_CASE("Translation.atomicChecksBoundAfterItsPoll")
{
    // The Atomic poll may hand the baton to an agent that grows the memory, so an atomic's own bounds check
    // reads the bound after its poll (D4), and its alignment check comes first (AtomicTrapOrderTable).
    for (auto const memory: { 0U, 1U })
    {
        INFO("memory " << memory);
        auto const translated =
            translateOf(moduleOf({ memoryType(Sharing::Shared), memoryType(Sharing::Shared) },
                                 code({ localGet(0), atomic(Opcode::I32AtomicLoad, memory) })),
                        threads(ObserverPolls::Emitted));
        auto const& function = *translated->function;
        auto const poll = pollsAt(function, PollSite::Atomic).at(0);
        auto const alignment = instructionsOf(function, Operation::CheckAlignment).at(0);
        auto const check = instructionsOf(function, Operation::CheckMemory).at(0);
        CHECK(poll < alignment);
        CHECK(alignment < check);
        CHECK(definitionOf(function, boundOf(function, check)) > poll);
    }
}

TEST_CASE("Translation.atomicDoesNotInvalidateUnsharedBound")
{
    // An unshared memory's atomic is plain (D3): no Atomic effect, and the access after it keeps the bound.
    auto const translated = translateOf(moduleOf({ memoryType(Sharing::Unshared) },
                                                 code({ localGet(0),
                                                        i32Const(1),
                                                        atomic(Opcode::I32AtomicReadModifyWriteAdd),
                                                        drop(),
                                                        localGet(0),
                                                        plainLoad() })),
                                        threads(ObserverPolls::Emitted));
    auto const& function = *translated->function;
    auto const checks = instructionsOf(function, Operation::CheckMemory);
    REQUIRE(checks.size() == 2);
    CHECK(boundOf(function, checks[0]) == boundOf(function, checks[1]));
    CHECK_FALSE(hasAtomicEffect(function));
}

TEST_CASE("Translation.plainOperationOnlyOfAnArithmeticReadModifyWrite")
{
    // An arithmetic read-modify-write's plain operation is its integer operation at the access's type; an
    // exchange writes its operand as it is, and the other operations read or write without computing: none.
    using isoline::compiler::translation::plainOperationOf;
    using IrType = isoline::compiler::intermediate::Type;
    CHECK(plainOperationOf(AtomicOperation::Sub, IrType::I32) == Operation::I32Sub);
    CHECK(plainOperationOf(AtomicOperation::Xor, IrType::I64) == Operation::I64Xor);
    for (auto const operation: { AtomicOperation::Exchange,
                                 AtomicOperation::Load,
                                 AtomicOperation::Store,
                                 AtomicOperation::CompareExchange })
        CHECK_FALSE(plainOperationOf(operation, IrType::I32).has_value());
}

TEST_CASE("Translation.unsharedAtomicIsPlain")
{
    // Every atomic access row: on an unshared memory its alignment check, its bounds check, then plain loads
    // and stores (binary::UnsharedLowering::Plain); on a shared one the checks, then its sequentially
    // consistent operation.
    for (auto const& row: AtomicAccessTable)
    {
        INFO(isoline::binary::opcodeInfo(row.opcode).text);
        auto const& operation = isoline::binary::atomicOperationRow(row.operation);
        auto const operand = row.value.kind == isoline::binary::ValueKind::I64
                                 ? isoline::binary::testing::i64Const(1)
                                 : i32Const(1);
        auto body = code({ localGet(0) });
        for ([[maybe_unused]] auto const index: std::views::iota(0, int { operation.valueOperands }))
            body = code({ body, operand });
        body = code({ body, atomic(row.opcode) });
        if (operation.valueResults != 0)
            body = code({ body, drop() });
        body = code({ body, i32Const(0) });
        for (auto const sharing: { Sharing::Unshared, Sharing::Shared })
        {
            auto const translated = translateOf(moduleOf({ memoryType(sharing) }, body), threads());
            auto const& function = *translated->function;
            auto const alignment = instructionsOf(function, Operation::CheckAlignment);
            REQUIRE(alignment.size() == 1);
            CHECK(immediatesOf(function, alignment[0])[2] == row.widthBytes);
            CHECK(alignment[0] < instructionsOf(function, Operation::CheckMemory).at(0));
            if (sharing == Sharing::Shared)
            {
                CHECK(instructionsOf(function, sharedOperationOf(row.operation)).size() == 1);
                continue;
            }
            CHECK_FALSE(hasAtomicEffect(function));
            auto const loads = instructionsOf(function, Operation::Load).size();
            auto const stores = instructionsOf(function, Operation::Store).size();
            CHECK(loads == (row.operation == AtomicOperation::Store ? 0U : 1U));
            CHECK(stores == (row.operation == AtomicOperation::Load ? 0U : 1U));
        }
    }
    SECTION("a narrow compare-exchange compares the bytes read with its expected value wrapped to the width")
    {
        // The data flow, not the text: and(expected, mask), eq(old, that), select(replacement, old, eq).
        struct Narrow
        {
            Opcode opcode;
            Bytes operands; ///< (expected, replacement).
            Operation andOperation;
            Operation equal;
            Operation constant;
            uint64_t mask;
            uint64_t expected; ///< The expected value as the operand gives it, wider than the access.
            Bytes result;      ///< What makes its result the function's i32.
        };
        auto const i64 = isoline::binary::testing::i64Const;
        for (auto const& narrow: std::to_array<Narrow>({
                 { Opcode::I32AtomicReadModifyWrite8CompareExchangeU,
                   code({ i32Const(0x1FF), i32Const(2) }),
                   Operation::I32And,
                   Operation::I32Eq,
                   Operation::I32Const,
                   0xFF,
                   0x1FF,
                   {} },
                 { Opcode::I64AtomicReadModifyWrite32CompareExchangeU,
                   code({ i64(0x1'0000'0007), i64(2) }),
                   Operation::I64And,
                   Operation::I64Eq,
                   Operation::I64Const,
                   0xFFFF'FFFF,
                   0x1'0000'0007,
                   { 0xA7 } },
             }))
        {
            INFO(isoline::binary::opcodeInfo(narrow.opcode).text);
            auto const translated = translateOf(
                moduleOf({ memoryType(Sharing::Unshared) },
                         code({ localGet(0), narrow.operands, atomic(narrow.opcode), narrow.result })),
                threads());
            auto const& function = *translated->function;
            auto const operandsOf = [&](uint32_t index) {
                return function.operands(function.instruction(index).operands);
            };
            auto const constantOf = [&](ValueId value) {
                auto const index = definitionOf(function, value);
                REQUIRE(function.instruction(index).operation == narrow.constant);
                return immediatesOf(function, index)[0];
            };
            auto const ands = instructionsOf(function, narrow.andOperation);
            auto const equals = instructionsOf(function, narrow.equal);
            auto const selects = instructionsOf(function, Operation::Select);
            auto const loads = instructionsOf(function, Operation::Load);
            REQUIRE(ands.size() == 1);
            REQUIRE(equals.size() == 1);
            REQUIRE(selects.size() == 1);
            REQUIRE(loads.size() == 1);
            auto const masked = function.operands(function.instruction(ands[0]).results)[0];
            auto const old = function.operands(function.instruction(loads[0]).results)[0];
            CHECK(constantOf(operandsOf(ands[0])[1]) == narrow.mask);
            CHECK(constantOf(operandsOf(ands[0])[0]) == narrow.expected);
            CHECK(operandsOf(equals[0])[0] == old);
            CHECK(operandsOf(equals[0])[1] == masked);
            auto const equal = function.operands(function.instruction(equals[0]).results)[0];
            CHECK(operandsOf(selects[0])[1] == old);
            CHECK(operandsOf(selects[0])[2] == equal);
            CHECK(constantOf(operandsOf(selects[0])[0]) == 2);
        }
    }
}

TEST_CASE("Translation.observerPollsOnlyWhenConfigured")
{
    // The Atomic poll is ObserverOnly: emitted before every threads instruction but a wait under
    // ObserverPolls::Emitted, and nowhere otherwise; a wait polls in its stub, never inline.
    struct Row
    {
        std::string_view name;
        Bytes body;
        std::size_t emitted; ///< The Atomic polls under Emitted.
    };
    auto const rows = std::to_array<Row>({
        { "atomic load", code({ localGet(0), atomic(Opcode::I32AtomicLoad) }), 1 },
        { "fence", code({ opcodeBytes(Opcode::AtomicFence), { 0x00 }, i32Const(0) }), 1 },
        { "notify", code({ localGet(0), i32Const(1), atomic(Opcode::MemoryAtomicNotify) }), 1 },
        { "wait32",
          code({ localGet(0),
                 i32Const(0),
                 isoline::binary::testing::i64Const(0),
                 atomic(Opcode::MemoryAtomicWait32) }),
          0 },
    });
    for (auto const& row: rows)
        for (auto const polls: { ObserverPolls::Omitted, ObserverPolls::Emitted })
        {
            INFO(row.name << ", emitted " << (polls == ObserverPolls::Emitted));
            auto const translated =
                translateOf(moduleOf({ memoryType(Sharing::Shared) }, row.body), threads(polls));
            CHECK(pollsAt(*translated->function, PollSite::Atomic).size()
                  == (polls == ObserverPolls::Emitted ? row.emitted : 0U));
        }
    CHECK_FALSE(emitsPoll(PollSite::Atomic, ObserverPolls::Omitted));
    CHECK(emitsPoll(PollSite::Atomic, ObserverPolls::Emitted));
    CHECK(emitsPoll(PollSite::LoopBackEdge, ObserverPolls::Omitted));
}

TEST_CASE("Translation.waitAndNotifyCallTheirStubs")
{
    // wait32, wait64 and notify call their stubs with (memory, address, offset, operands...), and every
    // context value is loaded again after them.
    struct Row
    {
        Opcode opcode;
        Bytes operands;
        isoline::compiler::RuntimeStub stub;
    };
    auto const rows = std::to_array<Row>({
        { Opcode::MemoryAtomicWait32,
          code({ i32Const(0), isoline::binary::testing::i64Const(-1) }),
          isoline::compiler::RuntimeStub::AtomicWait32 },
        { Opcode::MemoryAtomicWait64,
          code({ isoline::binary::testing::i64Const(0), isoline::binary::testing::i64Const(-1) }),
          isoline::compiler::RuntimeStub::AtomicWait64 },
        { Opcode::MemoryAtomicNotify, i32Const(1), isoline::compiler::RuntimeStub::AtomicNotify },
    });
    for (auto const& row: rows)
    {
        INFO(isoline::binary::opcodeInfo(row.opcode).text);
        auto const translated = translateOf(moduleOf({ memoryType(Sharing::Shared) },
                                                     code({ localGet(0), row.operands, atomic(row.opcode) })),
                                            threads());
        auto const& function = *translated->function;
        auto const stubs = instructionsOf(function, Operation::CallStub);
        REQUIRE(stubs.size() == 1);
        CHECK(immediatesOf(function, stubs[0])[0] == std::to_underlying(row.stub));
        CHECK(loadsMemory0Bound(function, stubs[0] + 3));
    }
}

TEST_CASE("Translation.sharedBulkOperationsCallTheSharedStubs")
{
    // memory.fill, memory.copy and memory.init of a shared memory call the shared stubs, which reach the
    // bytes in relaxed steps (D5); an unshared memory's keep theirs.
    for (auto const sharing: { Sharing::Unshared, Sharing::Shared })
    {
        auto const translated = translateOf(moduleOf({ memoryType(sharing) },
                                                     code({ i32Const(0),
                                                            i32Const(0),
                                                            i32Const(0),
                                                            withIndices(Opcode::MemoryFill, { 0 }),
                                                            i32Const(0) })),
                                            threads());
        auto const& function = *translated->function;
        auto const stub = instructionsOf(function, Operation::CallStub).at(0);
        CHECK(immediatesOf(function, stub)[0]
              == std::to_underlying(sharing == Sharing::Shared
                                        ? isoline::compiler::RuntimeStub::SharedMemoryFill
                                        : isoline::compiler::RuntimeStub::MemoryFill));
    }
}

TEST_CASE("Translation.threadsRefusedWithoutTheFeature")
{
    // A compile lowers the features it is told to only: compiledFeatures() holds Threads since P21b, and
    // without it a threads instruction and a shared memory are refused UnsupportedFeature.
    auto const module =
        moduleOf({ memoryType(Sharing::Shared) }, code({ localGet(0), atomic(Opcode::I32AtomicLoad) }));
    CHECK_FALSE(translateOf(module)->error.has_value());
    auto const translated = translateOf(
        module, Options { .features = isoline::compiler::compiledFeatures().without(Feature::Threads) });
    auto const error = refusalOf(*translated);
    CHECK(error.code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
    CHECK(error.feature == Feature::Threads);
}

TEST_CASE("Passes.spinLoopLoadsTheSharedBoundOnlyAtItsExit")
{
    // An atomic marks memory 0's bound stale rather than loading it (D4): a spin loop of atomics on a
    // constant address loads no bound, and the plain access after it loads one, after the loop, where it is
    // used. Loaded in the loop's own block, it would be loaded on every turn.
    auto const translated = translateOf(moduleOf({ memoryType(Sharing::Shared) },
                                                 code({ { 0x03, 0x40 },
                                                        i32Const(0),
                                                        atomic(Opcode::I32AtomicLoad),
                                                        { 0x45, 0x0D, 0x00, 0x0B },
                                                        localGet(0),
                                                        plainLoad() })),
                                        threads());
    REQUIRE(runVerifiedPasses(*translated).has_value());
    auto& function = *translated->function;
    /// The block that lists instruction @p index.
    auto const blockOf = [&](uint32_t index) {
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            if (std::ranges::contains(
                    function.block(isoline::compiler::intermediate::BlockId { block }).instructions, index))
                return block;
        FAIL("no block lists the instruction");
        return uint32_t { 0 };
    };
    auto loads = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (loadsMemory0Bound(function, index))
            loads.push_back(index);
    REQUIRE(loads.size() == 1);
    auto const atomicLoad = instructionsOf(function, Operation::AtomicLoad).at(0);
    CHECK(blockOf(loads[0]) != blockOf(atomicLoad));
    auto const check = instructionsOf(function, Operation::CheckMemory).at(0);
    CHECK(definitionOf(function, boundOf(function, check)) == loads[0]);
}

TEST_CASE("Passes.branchTableEdgesKeepTheBoundTheyLoad")
{
    // `switch (atomic_load(&state))` to two blocks: each target's edge block settles the stale bound for its
    // arguments. The bound one edge loads dominates neither its sibling edge nor the code after the blocks,
    // so the sibling and each plain access load their own.
    auto const translated = translateOf(moduleOf({ memoryType(Sharing::Shared) },
                                                 code({ { 0x02, 0x40, 0x02, 0x40 },
                                                        i32Const(0),
                                                        atomic(Opcode::I32AtomicLoad),
                                                        { 0x0E, 0x01, 0x00, 0x01, 0x0B },
                                                        localGet(0),
                                                        plainLoad(),
                                                        drop(),
                                                        { 0x0B },
                                                        localGet(0),
                                                        plainLoad() })),
                                        threads());
    auto const verified = runVerifiedPasses(*translated);
    INFO((verified.has_value() ? std::string {} : isoline::compiler::describe(verified.error())));
    CHECK(verified.has_value());
}

TEST_CASE("Passes.coldBranchEdgeKeepsTheBoundItLoads")
{
    // An unlikely br_if to a block after an atomic: its edge is a cold block of its own, which settles the
    // stale bound for its arguments. The access on the fall-through path is not dominated by that load and
    // loads its own. The br_if is at offset 9: the locals declaration (1 byte), block (2), i32.const 0 (2),
    // i32.atomic.load (4).
    auto builder = moduleOf({ memoryType(Sharing::Shared) },
                            code({ { 0x02, 0x40 },
                                   i32Const(0),
                                   atomic(Opcode::I32AtomicLoad),
                                   { 0x0D, 0x00 },
                                   localGet(0),
                                   plainLoad(),
                                   drop(),
                                   { 0x0B },
                                   localGet(0),
                                   plainLoad() }));
    auto section = encodeName(isoline::binary::BranchHintSectionName);
    section.insert(section.end(), { 0x01, 0x00, 0x01, 0x09, 0x01, 0x00 });
    builder.rawSection(0, std::move(section));
    auto const translated = translateOf(builder, threads());
    REQUIRE(translated->module->module().branchHints.size() == 1);
    auto const verified = runVerifiedPasses(*translated);
    INFO((verified.has_value() ? std::string {} : isoline::compiler::describe(verified.error())));
    CHECK(verified.has_value());
}

TEST_CASE("Passes.atomicNeverMovedAcrossMemoryEffects")
{
    // The passes keep every Atomic instruction: an unused atomic load is not dead code, and two plain loads
    // of the same address around an atomic are not merged.
    auto const translated = translateOf(moduleOf({ memoryType(Sharing::Shared) },
                                                 code({ localGet(0),
                                                        atomic(Opcode::I32AtomicLoad),
                                                        drop(),
                                                        localGet(0),
                                                        plainLoad(),
                                                        opcodeBytes(Opcode::AtomicFence),
                                                        { 0x00 },
                                                        localGet(0),
                                                        plainLoad(),
                                                        { 0x6A } })),
                                        threads());
    REQUIRE(runVerifiedPasses(*translated).has_value());
    auto& function = *translated->function;
    CHECK(instructionsOf(function, Operation::AtomicLoad).size() == 1);
    CHECK(instructionsOf(function, Operation::Fence).size() == 1);
    CHECK(instructionsOf(function, Operation::Load).size() == 2);
    auto const fence = instructionsOf(function, Operation::Fence).at(0);
    auto const loads = instructionsOf(function, Operation::Load);
    CHECK(loads[0] < fence);
    CHECK(fence < loads[1]);
}
