// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/translation/MemoryTranslation.hpp>
#include <isoline/compiler/translation/NumericRules.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::binary::AddressType;
using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::I64;
using isoline::binary::Limits;
using isoline::binary::Opcode;
using isoline::binary::TableType;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::drop;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::i64Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::ModuleBuilder;
using isoline::compiler::RuntimeStub;
using isoline::compiler::intermediate::ContextValue;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Type;
using isoline::compiler::translation::StubCallTable;
using isoline::runtime::TrapCode;
using namespace isoline::compiler::translation::testing;
using TranslateOptions = isoline::compiler::translation::testing::Options;

namespace
{

/// The value @p function's instruction @p index defines.
isoline::compiler::intermediate::ValueId resultOf(Function const& function, uint32_t index)
{
    return function.operands(function.instruction(index).results)[0];
}

/// The operands of @p function's instruction @p index.
std::span<isoline::compiler::intermediate::ValueId const> operandsOf(Function const& function, uint32_t index)
{
    return function.operands(function.instruction(index).operands);
}

/// The immediates of @p function's instruction @p index.
std::span<uint64_t const> immediatesOf(Function const& function, uint32_t index)
{
    return function.immediates(function.instruction(index).immediates);
}

/// The operations of @p function's instructions from @p first on, in order.
std::vector<Operation> operationsFrom(Function const& function, uint32_t first)
{
    auto operations = std::vector<Operation> {};
    for (auto const index: std::views::iota(first, function.instructionCount()))
        operations.push_back(function.instruction(index).operation);
    return operations;
}

/// The one instruction of @p function that is @p operation.
uint32_t onlyOf(Function const& function, Operation operation)
{
    auto const found = instructionsOf(function, operation);
    REQUIRE(found.size() == 1);
    return found.front();
}

/// An immediate's value of @p value.
template <typename Enum>
uint64_t immediateOf(Enum value)
{
    return uint64_t { std::to_underlying(value) };
}

} // namespace

TEST_CASE("MemoryTranslation.loadChecksOffsetPlusSize")
{
    // i32.load offset=8 of memory 0: checkMemory of the index against the context's base and bound with
    // [memory 0, offset 8, size 4], then a load of the address it returns, its offset already in it.
    auto builder = oneFunction(FuncType { .params = { I32 }, .results = { I32 } },
                               {},
                               code({ localGet(0), access(Opcode::I32Load, 0, 8) }));
    builder.memory(memoryOf(AddressType::I32));
    auto const translated = translateOf(builder);
    auto const& function = *translated->function;
    auto const check = onlyOf(function, Operation::CheckMemory);
    auto const operands = operandsOf(function, check);
    REQUIRE(operands.size() == 3);
    CHECK(function.typeOf(operands[0]) == Type::I32);
    CHECK(std::ranges::equal(immediatesOf(function, check), std::array<uint64_t, 3> { 0, 8, 4 }));
    auto const load = onlyOf(function, Operation::Load);
    CHECK(load == check + 1);
    CHECK(operandsOf(function, load)[0] == resultOf(function, check));
    CHECK(std::ranges::equal(
        immediatesOf(function, load),
        std::array<uint64_t, 4> {
            0, 4, immediateOf(isoline::compiler::intermediate::Extension::Zero), immediateOf(Type::I32) }));
    // The base and bound are memory 0's context values: no memory_base or memory_bound.
    auto const text = translated->text();
    CHECK(text.contains("v2 = load_context [field=memory0_base, type=ptr]"));
    CHECK(text.contains("check_memory v0, v2, v3 [memory=0, offset=8, span=4]"));
    CHECK_FALSE(text.contains("memory_base"));
}

TEST_CASE("MemoryTranslation.indexKeepsTheAddressType")
{
    // A 32-bit memory's index reaches checkMemory as its I32, never widened: the guard reads its low 32
    // bits (GuardTable). A 64-bit memory's is an I64. A store's value follows the check.
    for (auto const address: { AddressType::I32, AddressType::I64 })
    {
        auto const index = address == AddressType::I32 ? I32 : I64;
        auto builder = oneFunction(FuncType { .params = { index, I64 }, .results = {} },
                                   {},
                                   code({ localGet(0), localGet(1), access(Opcode::I64Store16, 0, 2) }));
        builder.memory(memoryOf(address));
        auto const translated = translateOf(builder);
        auto const& function = *translated->function;
        auto const check = onlyOf(function, Operation::CheckMemory);
        CHECK(function.typeOf(operandsOf(function, check)[0])
              == (address == AddressType::I32 ? Type::I32 : Type::I64));
        CHECK(instructionsOf(function, Operation::I64ExtendI32U).empty());
        auto const store = onlyOf(function, Operation::Store);
        CHECK(operandsOf(function, store)[0] == resultOf(function, check));
        CHECK(std::ranges::equal(immediatesOf(function, store), std::array<uint64_t, 2> { 0, 2 }));
    }
}

TEST_CASE("MemoryTranslation.memory64OffsetNearTwoToThe64Traps")
{
    // i64.load offset=2^64 - 4 of a 64-bit memory: offset + 8 passes 2^64 - 1, which no index fits, so the
    // access is a trap after its index is evaluated, with no checkMemory. Offset 2^64 - 9 still fits a 0
    // index, and is checked. Executed agreement with the reference is Task 16's.
    auto const translatedAt = [](uint64_t offset) {
        auto builder =
            oneFunction(FuncType { .params = { I64 }, .results = { I64 } },
                        {},
                        code({ localGet(0), i64Const(1), { 0x7C }, access(Opcode::I64Load, 0, offset) }));
        builder.memory(memoryOf(AddressType::I64));
        return translateOf(builder);
    };
    auto const max = std::numeric_limits<uint64_t>::max();
    auto const past = translatedAt(max - 3);
    auto const& function = *past->function;
    CHECK(instructionsOf(function, Operation::CheckMemory).empty());
    auto const add = onlyOf(function, Operation::I64Add);
    auto const trap = onlyOf(function, Operation::Trap);
    CHECK(trap > add);
    CHECK(immediatesOf(function, trap)[0] == immediateOf(TrapCode::OutOfBoundsMemoryAccess));
    auto const fits = translatedAt(max - 8);
    CHECK(instructionsOf(*fits->function, Operation::CheckMemory).size() == 1);
    CHECK(instructionsOf(*fits->function, Operation::Trap).empty());
}

TEST_CASE("MemoryTranslation.bulkOperationsAreStubCalls")
{
    // memory.fill: its operands zero-extended, the countdown stored, callStub(MemoryFill) of memory 0 and
    // the three operands, then the countdown loaded again, alone: a fill polls but grows no memory, so memory
    // 0's base and bound stay as they were (StubContext::Countdown).
    auto builder =
        oneFunction(FuncType { .params = {}, .results = {} },
                    {},
                    code({ i32Const(0), i32Const(7), i32Const(16), withIndices(Opcode::MemoryFill, { 0 }) }));
    builder.memory(memoryOf(AddressType::I32));
    auto const translated = translateOf(builder);
    auto const& function = *translated->function;
    auto const stub = onlyOf(function, Operation::CallStub);
    CHECK(immediatesOf(function, stub)[0] == immediateOf(RuntimeStub::MemoryFill));
    auto const operands = operandsOf(function, stub);
    REQUIRE(operands.size() == 4);
    CHECK(function.typeOf(operands[0]) == Type::I32);
    for (auto const operand: operands.subspan(1))
        CHECK(function.typeOf(operand) == Type::I64);
    CHECK(instructionsOf(function, Operation::I64ExtendI32U).size() == 3);
    CHECK(function.instruction(stub - 1).operation == Operation::StoreContext);
    auto const after = operationsFrom(function, stub + 1);
    REQUIRE_FALSE(after.empty());
    CHECK(after.front() == Operation::LoadContext);
    CHECK(immediatesOf(function, stub + 1)[0] == immediateOf(ContextValue::StepCountdown));
    CHECK(instructionsOf(function, Operation::LoadContext).size()
          == 3 + 1); // the entry's three, the countdown
}

TEST_CASE("MemoryTranslation.everyStubRowCallsItsStub")
{
    // Each row of StubCallTable, on a 32-bit and a 64-bit memory and table: callStub of its stub with its
    // indices, then its operands; a grow's result narrowed for 32 bits.
    auto const bodyOf = [](Opcode opcode, Bytes const& index, Bytes const& count) {
        switch (opcode)
        {
            case Opcode::TableGet: return code({ index, withIndices(opcode, { 0 }), drop() });
            case Opcode::TableSet: return code({ index, refNullFunc(), withIndices(opcode, { 0 }) });
            case Opcode::MemoryGrow: return code({ index, withIndices(opcode, { 0 }), drop() });
            case Opcode::MemoryInit:
                return code({ index, i32Const(0), i32Const(0), withIndices(opcode, { 0, 0 }) });
            case Opcode::DataDrop:
            case Opcode::ElemDrop: return withIndices(opcode, { 0 });
            case Opcode::MemoryCopy: return code({ index, index, count, withIndices(opcode, { 0, 0 }) });
            case Opcode::MemoryFill: return code({ index, i32Const(0), count, withIndices(opcode, { 0 }) });
            case Opcode::TableInit:
                return code({ index, i32Const(0), i32Const(0), withIndices(opcode, { 0, 0 }) });
            case Opcode::TableCopy: return code({ index, index, count, withIndices(opcode, { 0, 0 }) });
            case Opcode::TableGrow: return code({ refNullFunc(), index, withIndices(opcode, { 0 }), drop() });
            case Opcode::TableFill: return code({ index, refNullFunc(), count, withIndices(opcode, { 0 }) });
            default: FAIL("no body for a row"); return Bytes {};
        }
    };
    for (auto const& row: StubCallTable)
        for (auto const address: { AddressType::I32, AddressType::I64 })
        {
            INFO(isoline::binary::OpcodeTable[std::to_underlying(row.opcode)].text
                 << ", 64-bit: " << (address == AddressType::I64));
            auto const index = address == AddressType::I32 ? i32Const(0) : i64Const(0);
            auto builder =
                oneFunction(FuncType { .params = {}, .results = {} }, {}, bodyOf(row.opcode, index, index));
            // table.get and table.set are stub calls on an imported table only.
            if (row.tables == isoline::compiler::translation::StubTables::Imported)
                builder.importTable("m", "t", tableOf(address));
            else
                builder.table(tableOf(address));
            builder.memory(memoryOf(address));
            builder.dataCount(1);
            builder.element({ 0x01, 0x00, 0x00 });
            builder.data({ 0x01, 0x01, 0xAA });
            auto const translated = translateOf(builder);
            auto const& function = *translated->function;
            auto const stub = onlyOf(function, Operation::CallStub);
            CHECK(immediatesOf(function, stub)[0] == immediateOf(row.stub));
            auto const indices = isoline::compiler::translation::indexCountOf(row.indices);
            auto const operands = operandsOf(function, stub);
            REQUIRE(operands.size() == indices + row.operands);
            for (auto const operand: operands.first(indices))
                CHECK(function.typeOf(operand) == Type::I32);
            for (auto const operand: operands.subspan(indices))
                CHECK((function.typeOf(operand) == Type::I64 || function.typeOf(operand) == Type::Ref));
            auto const isGrow = row.result == isoline::compiler::translation::StubResult::MemoryAddress
                                || row.result == isoline::compiler::translation::StubResult::TableAddress;
            auto const wraps = instructionsOf(function, Operation::I32WrapI64);
            CHECK(wraps.size() == (isGrow && address == AddressType::I32 ? 1U : 0U));
            for (auto const wrap: wraps)
                CHECK(operandsOf(function, wrap)[0] == resultOf(function, stub));
            // After it, the context values it may change loaded again: the countdown alone, or every one.
            auto const reloaded = std::ranges::distance(operationsFrom(function, stub + 1)
                                                        | std::views::take_while([](Operation operation) {
                                                              return operation == Operation::LoadContext;
                                                          }));
            switch (row.context)
            {
                case isoline::compiler::translation::StubContext::Countdown: CHECK(reloaded == 1); break;
                case isoline::compiler::translation::StubContext::Reloaded: CHECK(reloaded > 1); break;
            }
        }
}

TEST_CASE("MemoryTranslation.callIndirectCheckOrder")
{
    // call_indirect, in the reference's order: the element (UndefinedElement), a null element
    // (UninitializedElement, naming the index), the dispatch row (UndefinedElement, naming the index), the
    // type (IndirectCallTypeMismatch), then the call of the row, all before the callee's entry. The countdown
    // stored at the first trap site is the call's: no second store.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I64 }, .results = { I32 } });
    builder.type(FuncType { .params = { I64, I32 }, .results = { I32 } });
    builder.function(1, {}, code({ localGet(0), localGet(1), { 0x11, 0x00, 0x00 } }));
    builder.table(tableOf(AddressType::I32));
    auto const translated = translateOf(builder);
    auto const& function = *translated->function;
    auto const first = onlyOf(function, Operation::CheckTable);
    auto const expected = std::to_array({ Operation::CheckTable,
                                          Operation::LoadTableElement,
                                          Operation::RefIsNull,
                                          Operation::TrapIfSubject,
                                          Operation::CheckDispatch,
                                          Operation::LoadDispatchType,
                                          Operation::TypeId,
                                          Operation::I32Ne,
                                          Operation::TrapIf,
                                          Operation::CallIndirect });
    auto const operations = operationsFrom(function, first);
    REQUIRE(operations.size() >= expected.size());
    CHECK(std::ranges::equal(operations | std::views::take(expected.size()), expected));
    auto const index = operandsOf(function, first)[0];
    CHECK(function.typeOf(index) == Type::I32);
    CHECK(immediatesOf(function, first)[1] == immediateOf(TrapCode::UndefinedElement));
    auto const nullTrap = first + 3;
    CHECK(operandsOf(function, nullTrap)[1] == index);
    CHECK(immediatesOf(function, nullTrap)[0] == immediateOf(TrapCode::UninitializedElement));
    auto const dispatch = first + 4;
    CHECK(operandsOf(function, dispatch)[0] == resultOf(function, first + 1));
    CHECK(operandsOf(function, dispatch)[1] == index);
    CHECK(immediatesOf(function, dispatch)[0] == immediateOf(TrapCode::UndefinedElement));
    CHECK(immediatesOf(function, first + 6)[0] == 0);
    CHECK(immediatesOf(function, first + 8)[0] == immediateOf(TrapCode::IndirectCallTypeMismatch));
    auto const call = first + 9;
    auto const arguments = operandsOf(function, call);
    REQUIRE(arguments.size() == 2);
    CHECK(arguments[0] == resultOf(function, dispatch));
    CHECK(function.typeOf(arguments[1]) == Type::I64);
    // The context values are reloaded after the call.
    CHECK(function.instruction(call + 1).operation == Operation::LoadContext);
}

TEST_CASE("MemoryTranslation.tableElementsByField")
{
    // A defined table's table.set: checkTable (OutOfBoundsTableAccess), then storeTableElement, whose
    // immediates name the table and RefLayout's four field offsets; no 16-byte access anywhere. table.get
    // reads the same fields.
    auto builder = oneFunction(FuncType { .params = { I32 }, .results = {} },
                               {},
                               code({ localGet(0),
                                      localGet(0),
                                      withIndices(Opcode::TableGet, { 0 }),
                                      withIndices(Opcode::TableSet, { 0 }) }));
    builder.table(tableOf(AddressType::I32));
    auto const translated = translateOf(builder);
    auto const& function = *translated->function;
    CHECK(instructionsOf(function, Operation::CallStub).empty());
    auto const& layout = isoline::runtime::RefLayoutOfRef;
    auto const fields = std::array<uint64_t, 5> {
        0, layout.kindOffset, layout.heapKindOffset, layout.heapTypeIndexOffset, layout.addressOffset
    };
    auto const store = onlyOf(function, Operation::StoreTableElement);
    CHECK(std::ranges::equal(immediatesOf(function, store), fields));
    CHECK(std::ranges::equal(immediatesOf(function, onlyOf(function, Operation::LoadTableElement)), fields));
    for (auto const check: instructionsOf(function, Operation::CheckTable))
        CHECK(immediatesOf(function, check)[1] == immediateOf(TrapCode::OutOfBoundsTableAccess));
    CHECK(operandsOf(function, store)[0]
          == resultOf(function, instructionsOf(function, Operation::CheckTable).back()));
    CHECK(instructionsOf(function, Operation::Load).empty());
    CHECK(instructionsOf(function, Operation::Store).empty());
    CHECK_FALSE(translated->text().contains("size=16"));
}

TEST_CASE("MemoryTranslation.customPageSizeOfOneByte")
{
    // memory.size is the bound in pages: shifted by 16 for the default page, not at all for a page of one
    // byte; a 32-bit memory's is narrowed to an I32, a 64-bit one's is the I64 itself.
    struct Row
    {
        AddressType address;
        uint8_t pageSizeLog2;
        std::size_t shifts;
        std::size_t wraps;
    };
    for (auto const& row: std::to_array<Row>({ { AddressType::I32, 16, 1, 1 },
                                               { AddressType::I32, 0, 0, 1 },
                                               { AddressType::I64, 16, 1, 0 },
                                               { AddressType::I64, 0, 0, 0 } }))
    {
        auto const result = row.address == AddressType::I32 ? I32 : I64;
        auto builder = oneFunction(
            FuncType { .params = {}, .results = { result } }, {}, withIndices(Opcode::MemorySize, { 0 }));
        builder.memory(memoryOf(row.address, row.pageSizeLog2));
        auto const translated = translateOf(builder);
        auto const& function = *translated->function;
        INFO(translated->text());
        auto const shifts = instructionsOf(function, Operation::I64ShrU);
        CHECK(shifts.size() == row.shifts);
        CHECK(instructionsOf(function, Operation::I32WrapI64).size() == row.wraps);
        if (row.shifts != 0)
            CHECK(translated->text().contains("i64.const [value=16]"));
        CHECK(instructionsOf(function, Operation::MemoryBound).empty());
    }
}

TEST_CASE("MemoryTranslation.tableSizeNarrowsForThirtyTwoBits")
{
    for (auto const address: { AddressType::I32, AddressType::I64 })
    {
        auto const result = address == AddressType::I32 ? I32 : I64;
        auto builder = oneFunction(
            FuncType { .params = {}, .results = { result } }, {}, withIndices(Opcode::TableSize, { 0 }));
        builder.table(tableOf(address));
        auto const translated = translateOf(builder);
        auto const& function = *translated->function;
        auto const size = onlyOf(function, Operation::TableSize);
        auto const wraps = instructionsOf(function, Operation::I32WrapI64);
        CHECK(wraps.size() == (address == AddressType::I32 ? 1U : 0U));
        for (auto const wrap: wraps)
            CHECK(operandsOf(function, wrap)[0] == resultOf(function, size));
    }
}

TEST_CASE("MemoryTranslation.otherMemoriesReloadPerBlockAndAfterCalls")
{
    // Memory 1's base and bound: loaded once for two accesses in a block, again after a call, again in an
    // if's arm, and again after its end, where the arm's values do not dominate. Memory 0 never loads them.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} });
    builder.type(FuncType { .params = {}, .results = {} });
    builder.function(0,
                     {},
                     code({ localGet(0),
                            access(Opcode::I32Load, 1, 0),
                            drop(),
                            localGet(0),
                            access(Opcode::I32Load8U, 1, 0),
                            drop(),
                            localGet(0),
                            access(Opcode::I32Load, 0, 0),
                            drop(),
                            isoline::binary::testing::call(1),
                            localGet(0),
                            access(Opcode::I32Load, 1, 0),
                            drop(),
                            localGet(0),
                            { 0x04, 0x40 },
                            localGet(0),
                            access(Opcode::I32Load, 1, 4),
                            drop(),
                            { 0x0B },
                            localGet(0),
                            access(Opcode::I32Load, 1, 8),
                            drop() }));
    builder.function(1, {}, {});
    builder.memory(memoryOf(AddressType::I32));
    builder.memory(memoryOf(AddressType::I32));
    auto const translated = translateOf(builder);
    auto const& function = *translated->function;
    CHECK(instructionsOf(function, Operation::CheckMemory).size() == 6);
    CHECK(instructionsOf(function, Operation::MemoryBase).size() == 4);
    CHECK(instructionsOf(function, Operation::MemoryBound).size() == 4);
    for (auto const base: instructionsOf(function, Operation::MemoryBase))
        CHECK(immediatesOf(function, base)[0] == 1);
}

TEST_CASE("MemoryTranslation.everyCompiledOpcodeTranslates")
{
    // Every instruction of every feature moduleFeatures() holds translates: none reaches a refusal it
    // should not, or the end of the translator's routes. A row of a compiled or staged feature added without
    // a sample (testing/OpcodeSamples.hpp) fails, as does one whose route is missing.
    auto translatedCount = 0;
    for (auto const& sample: everyCompiledOpcode())
    {
        INFO(sample.info->text);
        auto const translated = translateOf(sample.module);
        CHECK(translated->function.has_value());
        ++translatedCount;
    }
    // Every row of a compiled feature: 172 of the MVP, 5 + 8 + 9 + 7 of four proposals, 4 of wide arithmetic
    // and the 67 of threads (63 atomic accesses, notify, two waits and the fence); 4 of a staged one, typed
    // function references, the 3 tail calls, staged on arm64 (P5b Task 7), and exception handling's throw,
    // throw_ref and try_table, staged on arm64 (P5b Task 15).
    CHECK(translatedCount == 282);
}

TEST_CASE("MemoryTranslation.wideIndirectCallsRefuseAtThePoolCap", "[.hostile]")
{
    // 200 call_indirects of a type of 1'000 parameters: each reserves its operands before it emits, so a pool
    // cap of 100'000 refuses at the call that would pass it, not after the body; the default caps take it.
    // Run capped (tests/CMakeLists.txt).
    constexpr auto Parameters = std::size_t { 1'000 };
    constexpr auto Calls = 200;
    auto body = Bytes {};
    body.reserve(((Parameters * 2) + 5) * Calls);
    for ([[maybe_unused]] auto const call: std::views::iota(0, Calls))
    {
        for ([[maybe_unused]] auto const argument: std::views::iota(std::size_t { 0 }, Parameters))
            body.insert(body.end(), { 0x20, 0x00 });
        body.insert(body.end(), { 0x41, 0x00, 0x11, 0x01, 0x00 });
    }
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} });
    builder.type(FuncType { .params = std::vector(Parameters, I32), .results = {} });
    builder.function(0, {}, body);
    builder.table(tableOf(AddressType::I32));
    auto limits = isoline::compiler::CompileLimits {};
    limits.maxPoolEntries = 100'000;
    auto const refused = translateOf(builder, Options { .limits = limits });
    auto const error = refusalOf(*refused);
    CHECK(error.code == isoline::compiler::CompileErrorCode::PoolTooLarge);
    CHECK(error.limit == 100'000);
    CHECK(error.poolCheck == isoline::compiler::PoolCheck::Reservation);
    CHECK(error.requested - error.limit <= Parameters + 1'100);
    auto const taken = translateOf(builder);
    CHECK(instructionsOf(*taken->function, Operation::CallIndirect).size() == Calls);

    // One such call and an unreachable, after which nothing reserves: the call's own reservation refuses it.
    auto single = Bytes {};
    for ([[maybe_unused]] auto const argument: std::views::iota(std::size_t { 0 }, Parameters))
        single.insert(single.end(), { 0x20, 0x00 });
    single.insert(single.end(), { 0x41, 0x00, 0x11, 0x01, 0x00, 0x00 });
    auto lone = ModuleBuilder {};
    lone.type(FuncType { .params = { I32 }, .results = {} });
    lone.type(FuncType { .params = std::vector(Parameters, I32), .results = {} });
    lone.function(0, {}, single);
    lone.table(tableOf(AddressType::I32));
    limits.maxPoolEntries = 1'500;
    auto const loneError = refusalOf(*translateOf(lone, Options { .limits = limits }));
    CHECK(loneError.code == isoline::compiler::CompileErrorCode::PoolTooLarge);
    CHECK(loneError.poolCheck == isoline::compiler::PoolCheck::Reservation);
}

TEST_CASE("MemoryTranslation.lookupsMissOutsideTheirTables")
{
    using isoline::compiler::translation::indexCountOf;
    using isoline::compiler::translation::scalarAccessOf;
    using isoline::compiler::translation::stubCallOf;
    CHECK_FALSE(scalarAccessOf(Opcode::Nop).has_value());
    CHECK_FALSE(scalarAccessOf(Opcode::MemorySize).has_value());
    CHECK_FALSE(stubCallOf(Opcode::Nop).has_value());
    CHECK_FALSE(stubCallOf(Opcode::TableSize).has_value());
    CHECK_FALSE(stubCallOf(Opcode::V128Load).has_value());
    REQUIRE(stubCallOf(Opcode::TableFill).has_value());
    CHECK(stubCallOf(Opcode::TableFill)->stub == RuntimeStub::TableFill);
    CHECK(indexCountOf(isoline::compiler::translation::StubIndices::None) == 0);
}

TEST_CASE("MemoryTranslation.importedEntitiesComeFirst")
{
    // An imported global, memory and table, beside a tag: each index space starts with its imports, which
    // global.get, a load, memory.size and table.get (a stub call, the table being imported) reach.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I32 } });
    builder.type(FuncType { .params = {}, .results = {} });
    builder.importGlobal("m", "g", isoline::binary::GlobalType { .type = I32 });
    builder.importMemory("m", "memory", memoryOf(AddressType::I64, 0));
    builder.importTable("m", "table", tableOf(AddressType::I32));
    builder.importTag("m", "tag", 1);
    builder.function(0,
                     {},
                     code({ { 0x23, 0x00, 0x1A },
                            i64Const(0),
                            access(Opcode::I32Load, 0, 0),
                            drop(),
                            withIndices(Opcode::MemorySize, { 0 }),
                            drop(),
                            localGet(0),
                            withIndices(Opcode::TableGet, { 0 }),
                            drop(),
                            localGet(0) }));
    auto const translated = translateOf(builder);
    auto const& function = *translated->function;
    CHECK(function.typeOf(operandsOf(function, onlyOf(function, Operation::CheckMemory))[0]) == Type::I64);
    CHECK(instructionsOf(function, Operation::I64ShrU).empty());
    CHECK(immediatesOf(function, onlyOf(function, Operation::CallStub))[0]
          == immediateOf(RuntimeStub::TableGet));
}

TEST_CASE("MemoryTranslation.tablesOfExceptionReferencesTranslate")
{
    // A table of exception references, met by each instruction that names one, in either of its table
    // positions: translated, as exception handling is (P5b Task 11), while checkModule() refuses the module
    // on x86-64 until its lowering (Task 14) and admits it on arm64, which stages it (Task 15). (A table of
    // typed function references is staged now, P5b Decision D2, and translated; call_indirect cannot name a
    // table of exnref.)
    auto const exceptionReference = isoline::binary::ExnRef;
    auto const bodies = std::to_array<Bytes>({
        code({ i32Const(0), withIndices(Opcode::TableGet, { 1 }), drop() }),
        code({ withIndices(Opcode::TableSize, { 1 }), drop() }),
        code({ i32Const(0), i32Const(0), i32Const(0), withIndices(Opcode::TableInit, { 0, 1 }) }),
        code({ i32Const(0), i32Const(0), i32Const(0), withIndices(Opcode::TableCopy, { 1, 1 }) }),
    });
    for (auto const& body: bodies)
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = {}, .results = {} });
        builder.function(0, {}, body);
        builder.table(tableOf(AddressType::I32));
        builder.table(
            TableType { .element = exceptionReference, .limits = Limits { .min = 1, .max = std::nullopt } });
        builder.element({ 0x05, 0x69, 0x00 }); // passive, of exnref, empty
        auto const translated = translateOf(builder);
        CHECK(translated->function.has_value());
        auto const checked = isoline::compiler::checkModule(*translated->module,
                                                            isoline::compiler::machine::Architecture::X64);
        REQUIRE_FALSE(checked.has_value());
        CHECK(checked.error().code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
        CHECK(checked.error().feature == isoline::Feature::ExceptionHandling);
        CHECK(isoline::compiler::checkModule(*translated->module,
                                             isoline::compiler::machine::Architecture::Arm64)
                  .has_value());
    }
}

TEST_CASE("MemoryTranslation.trapSitesStoreTheCountdown")
{
    // In a loop the countdown is the header's parameter, not the stored one: a load's checkMemory and a
    // table.get's checkTable each follow a trapCountdown naming it to their trap paths; a call_indirect's
    // checkTable and a call_ref's checkFunctionReference follow the store their call needs.
    auto const firstIn = [](Bytes const& access) {
        auto builder = oneFunction(FuncType { .params = { I32 }, .results = {} },
                                   {},
                                   code({ { 0x03, 0x40 }, access, localGet(0), { 0x0D, 0x00, 0x0B } }));
        builder.type(FuncType { .params = {}, .results = {} });
        builder.function(1, {}, {});
        builder.element({ 0x03, 0x00, 0x01, 0x01 });
        builder.memory(memoryOf(AddressType::I32));
        builder.table(tableOf(AddressType::I32));
        return translateOf(builder);
    };
    struct Row
    {
        Bytes access;
        Operation check;
        Operation before; ///< What names or stores the countdown right before the check.
    };
    for (auto const& row: std::to_array<Row>({
             { code({ localGet(0), access(Opcode::I32Load, 0, 0), drop() }),
               Operation::CheckMemory,
               Operation::TrapCountdown },
             { code({ localGet(0), withIndices(Opcode::TableGet, { 0 }), drop() }),
               Operation::CheckTable,
               Operation::TrapCountdown },
             // call_indirect stores it for its call before its first trap site.
             { code({ localGet(0), { 0x11, 0x01, 0x00 } }), Operation::CheckTable, Operation::StoreContext },
             // call_ref of ref.func 1 alike, before its null check.
             { Bytes { 0xD2, 0x01, 0x14, 0x01 }, Operation::CheckFunctionReference, Operation::StoreContext },
         }))
    {
        auto const translated = firstIn(row.access);
        auto const& function = *translated->function;
        auto const check = onlyOf(function, row.check);
        CHECK(function.instruction(check - 1).operation == row.before);
    }
}

namespace
{

/// Wasmtime's layout (runtime::LayoutRow::WasmtimeParity): 4 GiB reserved, a 32 MiB guard.
constexpr auto ParityLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                               .guardBytes = uint64_t { 32 } << 20 };

/// A capped layout: 1 MiB reserved, a 32 MiB guard, which covers every offset but no index.
constexpr auto CappedLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                               .guardBytes = uint64_t { 32 } << 20 };

/// The text of function 0 of a module of one 32-bit memory of @p pages to at most @p maximum pages of
/// 2^@p pageSizeLog2 bytes, whose function takes an index and runs @p body, under @p options.
std::string guardedTextOf(isoline::binary::testing::Bytes const& body,
                          TranslateOptions options,
                          std::optional<uint64_t> maximum = std::nullopt,
                          AddressType address = AddressType::I32,
                          uint8_t pageSizeLog2 = isoline::binary::DefaultPageSizeLog2)
{
    auto const index = address == AddressType::I32 ? I32 : I64;
    auto builder = oneFunction(FuncType { .params = { index }, .results = {} }, {}, body);
    builder.memory(
        isoline::binary::MemoryType { .limits = Limits { .min = 1, .max = maximum, .addressType = address },
                                      .pageSizeLog2 = pageSizeLog2 });
    return translateOf(builder, options)->text();
}

/// Translation options under @p layout, on a target whose straddling stores do as @p atomicity says.
TranslateOptions underLayout(
    isoline::runtime::MemoryLayout layout,
    isoline::runtime::StoreFaultAtomicity atomicity = isoline::runtime::StoreFaultAtomicity::AllOrNothing)
{
    return TranslateOptions { .guardLayout = layout, .storeAtomicity = atomicity };
}

} // namespace

TEST_CASE("MemoryTranslation.explicitModeIsUnchanged")
{
    // Without a layout every scalar access is checkMemory, as before guard pages; under a layout, a 64-bit
    // memory and a memory of 1-byte pages translate exactly as without one (spec §7).
    for (auto const& row: isoline::compiler::translation::MemoryAccessTable)
    {
        INFO(isoline::binary::OpcodeTable[std::to_underlying(row.opcode)].text);
        // Each row's own access: a store stores a value of its own type, so narrow stores are covered too.
        auto const value = [&row] {
            switch (row.type)
            {
                case Type::I32: return i32Const(0);
                case Type::I64: return i64Const(0);
                case Type::F32: return Bytes { 0x43, 0, 0, 0, 0 };
                default: return Bytes { 0x44, 0, 0, 0, 0, 0, 0, 0, 0 };
            }
        }();
        auto const body = row.kind == isoline::compiler::translation::AccessKind::Load
                              ? code({ localGet(0), access(row.opcode, 0, 8), drop() })
                              : code({ localGet(0), value, access(row.opcode, 0, 8) });
        auto const text = guardedTextOf(body, TranslateOptions {});
        CHECK(text.contains("check_memory v"));
        CHECK_FALSE(text.contains("check_memory_index"));
        CHECK_FALSE(text.contains("unguarded_address"));
        CHECK(guardedTextOf(body, underLayout(ParityLayout), std::nullopt, AddressType::I32, 0)
              == guardedTextOf(body, TranslateOptions {}, std::nullopt, AddressType::I32, 0));
    }
    auto const wide = code({ localGet(0), access(Opcode::I32Load, 0, 8), drop() });
    CHECK(guardedTextOf(wide, underLayout(ParityLayout), std::nullopt, AddressType::I64)
          == guardedTextOf(wide, TranslateOptions {}, std::nullopt, AddressType::I64));
}

TEST_CASE("MemoryTranslation.indexOnlyFoldsTheOffset")
{
    // A capped layout covers the offset but not every index: i32.load offset=8 is checkMemoryIndex of the
    // index with [memory 0, offset 8, size 4], whose address already holds the offset, then a load of it.
    auto const text = guardedTextOf(code({ localGet(0), access(Opcode::I32Load, 0, 8), drop() }),
                                    underLayout(CappedLayout));
    CHECK(text.contains("check_memory_index v0, v2, v3 [memory=0, offset=8, span=4]"));
    CHECK(text.contains("load v4 [memory=0, size=4"));
    CHECK_FALSE(text.contains("check_memory v"));
    CHECK_FALSE(text.contains("unguarded_address"));
}

TEST_CASE("MemoryTranslation.elidedHasNoCheck")
{
    // Wasmtime's layout covers every index of a 32-bit memory and the offset: nothing is checked, the
    // address is unguardedAddress of the index and the base, and the bound is not even read.
    auto const text = guardedTextOf(code({ localGet(0), access(Opcode::I32Load, 0, 8), drop() }),
                                    underLayout(ParityLayout));
    CHECK(text.contains("unguarded_address v0, v2 [memory=0, offset=8, span=4]"));
    CHECK_FALSE(text.contains("check_memory"));
    // A maximum past the reservation leaves an index the reservation does not hold: IndexOnly.
    auto const capped = guardedTextOf(
        code({ localGet(0), access(Opcode::I32Load, 0, 8), drop() }),
        underLayout(isoline::runtime::MemoryLayout { .reservationBytes = (uint64_t { 4 } << 30) - 65'536,
                                                     .guardBytes = uint64_t { 32 } << 20 }));
    CHECK(capped.contains("check_memory_index"));
}

TEST_CASE("MemoryTranslation.offsetBeyondTheGuardStaysExplicit")
{
    // An access whose offset + size passes the guard is checked whole; one that ends at the guard is not.
    auto const guard = ParityLayout.guardBytes;
    auto const textAt = [&](uint64_t offset) {
        return guardedTextOf(code({ localGet(0), access(Opcode::I32Load, 0, offset), drop() }),
                             underLayout(ParityLayout));
    };
    CHECK(textAt(guard - 4).contains("unguarded_address"));
    auto const past = textAt(guard - 3);
    CHECK(past.contains("check_memory v"));
    CHECK_FALSE(past.contains("unguarded_address"));
}

TEST_CASE("MemoryTranslation.tearingStoresStayExplicit")
{
    // On a target whose straddling stores may write some bytes before they fault (arm64), a store wider
    // than a byte is checked whole; a byte store and every load rely on the guard. x86-64's stores do not
    // tear: there an i64.store relies on the guard too.
    auto const store = [](Opcode opcode) {
        return code({ localGet(0), i64Const(0), access(opcode, 0, 8) });
    };
    using isoline::runtime::StoreFaultAtomicity;
    auto const tearing = underLayout(ParityLayout, StoreFaultAtomicity::MayTear);
    // Parity's reservation contains every address the store can form: its check selects nothing
    // (checkMemoryContained). A capped one does not, and keeps checkMemory's select.
    CHECK(guardedTextOf(store(Opcode::I64Store), tearing).contains("check_memory_contained v"));
    CHECK(guardedTextOf(store(Opcode::I64Store), underLayout(CappedLayout, StoreFaultAtomicity::MayTear))
              .contains("check_memory v"));
    CHECK(guardedTextOf(store(Opcode::I64Store8), tearing).contains("unguarded_address"));
    CHECK(guardedTextOf(code({ localGet(0), access(Opcode::I64Load, 0, 8), drop() }), tearing)
              .contains("unguarded_address"));
    CHECK(guardedTextOf(store(Opcode::I64Store), underLayout(ParityLayout)).contains("unguarded_address"));
}
