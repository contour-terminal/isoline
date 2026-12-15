// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/Printer.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::compiler::intermediate::BlockId;
using isoline::compiler::intermediate::Builder;
using isoline::compiler::intermediate::Effect;
using isoline::compiler::intermediate::effectOf;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Hotness;
using isoline::compiler::intermediate::ImmediateField;
using isoline::compiler::intermediate::immediateSchemaRow;
using isoline::compiler::intermediate::ImmediateSchemaTable;
using isoline::compiler::intermediate::InterruptionPoll;
using isoline::compiler::intermediate::isTerminator;
using isoline::compiler::intermediate::nameOf;
using isoline::compiler::intermediate::operandSignatureRow;
using isoline::compiler::intermediate::OperandTail;
using isoline::compiler::intermediate::OperandType;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationCount;
using isoline::compiler::intermediate::OperationTable;
using isoline::compiler::intermediate::print;
using isoline::compiler::intermediate::ResultRule;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::ValueId;
using isoline::compiler::intermediate::verify;
using isoline::compiler::intermediate::WalkControl;
using isoline::compiler::intermediate::testing::FixedInterruption;
using isoline::compiler::intermediate::testing::StoppingInterruption;

namespace
{

/// The operand type a WebAssembly value kind becomes.
OperandType operandTypeOf(isoline::binary::ValueKind kind)
{
    using isoline::binary::ValueKind;
    switch (kind)
    {
        case ValueKind::I32: return OperandType::I32;
        case ValueKind::I64: return OperandType::I64;
        case ValueKind::F32: return OperandType::F32;
        case ValueKind::F64: return OperandType::F64;
        case ValueKind::V128: return OperandType::V128;
        default: FAIL("no numeric kind"); return OperandType::Any;
    }
}

/// The result rule a WebAssembly value kind becomes.
ResultRule resultRuleOf(isoline::binary::ValueKind kind)
{
    using isoline::binary::ValueKind;
    switch (kind)
    {
        case ValueKind::I32: return ResultRule::I32;
        case ValueKind::I64: return ResultRule::I64;
        case ValueKind::F32: return ResultRule::F32;
        case ValueKind::F64: return ResultRule::F64;
        case ValueKind::V128: return ResultRule::V128;
        default: FAIL("no numeric kind"); return ResultRule::None;
    }
}

/// The value of @p value as an immediate.
uint64_t immediate(auto value)
{
    return static_cast<uint64_t>(value);
}

/// The immediates of a constant @p value.
std::array<uint64_t, 1> constant(uint64_t value)
{
    return { value };
}

constexpr auto I32Result = std::array { Type::I32 };

/// An arena for one test: what every Function of it allocates from.
struct Arena
{
    std::pmr::monotonic_buffer_resource memory { std::pmr::new_delete_resource() };
};

/// Makes @p resource the default resource for its lifetime, restoring the previous one however the scope
/// is left, a failed REQUIRE included.
class DefaultResourceScope
{
  public:
    explicit DefaultResourceScope(std::pmr::memory_resource* resource):
        _previous { std::pmr::set_default_resource(resource) }
    {
    }
    DefaultResourceScope(DefaultResourceScope const&) = delete;
    DefaultResourceScope& operator=(DefaultResourceScope const&) = delete;
    DefaultResourceScope(DefaultResourceScope&&) = delete;
    DefaultResourceScope& operator=(DefaultResourceScope&&) = delete;
    ~DefaultResourceScope() { std::pmr::set_default_resource(_previous); }

  private:
    std::pmr::memory_resource* _previous;
};

} // namespace

TEST_CASE("Function.operationTableIsComplete")
{
    // One row per enumerator, in order (also a static_assert), each text unique.
    auto texts = std::set<std::string_view> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, OperationCount))
    {
        auto const& row = OperationTable[index];
        INFO(row.text);
        CHECK(std::to_underlying(row.operation) == index);
        CHECK(texts.insert(row.text).second);
        CHECK(nameOf(row.operation) == row.text);
        CHECK(effectOf(row.operation) == row.effect);

        auto const& operands = operandSignatureRow(row.operands);
        auto const& schema = immediateSchemaRow(row.immediates);
        // A rule that reads the first operand has one; one that reads a type immediate has a fixed one.
        if (row.result == ResultRule::SameAsOperand0)
            CHECK(operands.count >= 1);
        auto const fixedType = std::ranges::count(schema.fixed, ImmediateField::Type);
        CHECK((row.result == ResultRule::FromImmediate) == (fixedType == 1));
        CHECK(std::ranges::count(schema.repeated, ImmediateField::Type) == 0);
        // Any number of results only for what takes any number of operands, or for a WebAssembly instruction
        // of a fixed list that pushes more than one: wide arithmetic's two halves.
        if (row.result == ResultRule::Multiple && operands.tail != OperandTail::Variadic)
        {
            auto const instruction =
                std::ranges::find(isoline::binary::OpcodeTable, row.text, &isoline::binary::OpcodeInfo::text);
            REQUIRE(instruction != isoline::binary::OpcodeTable.end());
            CHECK(isoline::binary::signatureInfo(instruction->signature).resultCount > 1);
        }
        // A terminator defines nothing; an operation with targets is a terminator, whose targets' arguments
        // are its last operands: variadic, but for a safepoint's, which holds its count of roots before them.
        if (isTerminator(row.operation))
            CHECK(row.result == ResultRule::None);
        auto const targets = std::ranges::count(schema.fixed, ImmediateField::Target)
                             + std::ranges::count(schema.repeated, ImmediateField::Target);
        if (targets != 0)
        {
            CHECK(isTerminator(row.operation));
            auto const isSafepoint = std::ranges::contains(schema.fixed, ImmediateField::Roots);
            CHECK((operands.tail == OperandTail::Variadic || isSafepoint));
        }
        // SameAsOperand0 operand types refer back to a first operand of their own.
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { operands.count }))
            if (operands.types[position] == OperandType::SameAsOperand0)
                CHECK(position > 0);
    }
    CHECK(OperationTable[0].operation == Operation::Removed);

    // Every schema pairs each Target with the ArgumentCount right after it.
    for (auto const& schema: ImmediateSchemaTable)
        for (auto const fields: { schema.fixed, schema.repeated })
            for (auto const index: std::views::iota(std::size_t { 0 }, fields.size()))
                if (fields[index] == ImmediateField::Target)
                {
                    REQUIRE(index + 1 < fields.size());
                    CHECK(fields[index + 1] == ImmediateField::ArgumentCount);
                }

    // One row per scalar numeric WebAssembly instruction the compiler compiles (staged ones included: wide
    // arithmetic compiles on both targets before its row is offered), named as the text format
    // names it, with the instruction's operand and result types; the trapping ones, and only they, MayTrap.
    auto numeric = std::size_t { 0 };
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        using isoline::binary::OpcodeSignature;
        // A vector instruction with an immediate (a lane's extract or replace) is one of the hand-written
        // forms of SimdOperations.hpp's vectorFormOf(), which no generated row spells.
        if (info.signature == OpcodeSignature::Special || info.signature == OpcodeSignature::None
            || !isoline::compiler::moduleFeatures().includes(info.required)
            || (isoline::compiler::intermediate::isVectorInstruction(info)
                && info.immediate != isoline::binary::ImmediateKind::None))
            continue;
        INFO(info.text);
        ++numeric;
        auto const found = std::ranges::find(
            OperationTable, info.text, &isoline::compiler::intermediate::OperationRow::text);
        REQUIRE(found != OperationTable.end());
        auto const& signature = isoline::binary::SignatureTable[std::to_underlying(info.signature)];
        auto const& operands = operandSignatureRow(found->operands);
        CHECK(operands.tail == OperandTail::Fixed);
        REQUIRE(operands.count == signature.paramCount);
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { operands.count }))
            CHECK(operands.types[position] == operandTypeOf(signature.params[position]));
        if (signature.resultCount == 1)
            CHECK(found->result == resultRuleOf(signature.results[0]));
        else
            CHECK(found->result == ResultRule::Multiple); // wide arithmetic's halves, typed by the signature
        auto const text = std::string_view { info.text };
        auto const traps = text.contains(".div_") || text.contains(".rem_")
                           || (text.contains(".trunc_f") && !text.contains("_sat_"));
        CHECK((found->effect == Effect::MayTrap) == traps);
        CHECK((found->effect == Effect::Pure) == !traps);
    }
    // 144 scalar ones, SIMD's 198 without an immediate and relaxed SIMD's 20, staged on arm64 since P5b Tasks
    // 25 and 26.
    CHECK(numeric == 144 + 198 + 20);
}

TEST_CASE("Function.buildsBlockParameters")
{
    // A diamond whose merge takes the value either arm computed as a block parameter.
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    auto const left = builder.createBlock();
    auto const right = builder.createBlock();
    auto const merge = builder.createBlock();
    auto const condition = builder.addParameter(entry, Type::I32);
    auto const merged = builder.addParameter(merge, Type::I32);
    function.block(right).hotness = Hotness::Cold;

    builder.switchTo(entry);
    builder.branch(condition, left, {}, right, {});
    builder.switchTo(left);
    auto const one = builder.emit(Operation::I32Const, I32Result, {}, constant(1))[0];
    builder.jump(merge, std::array { one });
    builder.switchTo(right);
    auto const two = builder.emit(Operation::I32Const, I32Result, {}, constant(2))[0];
    builder.jump(merge, std::array { two });
    builder.switchTo(merge);
    auto const sum = builder.emit(Operation::I32Add, I32Result, std::array { merged, condition })[0];
    builder.ret(std::array { sum });

    REQUIRE(verify(function).has_value());
    CHECK(print(function)
          == "b0(v0:i32):\n"
             "  branch v0, b1(), b2()\n"
             "b1():\n"
             "  v2 = i32.const [value=1]\n"
             "  jump b3(v2)\n"
             "b2() cold:\n"
             "  v3 = i32.const [value=2]\n"
             "  jump b3(v3)\n"
             "b3(v1:i32):\n"
             "  v4 = i32.add v1, v0\n"
             "  return v4\n");
    CHECK(function.successors(entry) == std::pmr::vector<BlockId> { { left, right }, &arena.memory });
    CHECK(function.successors(merge).empty());
    auto const& jump = function.instruction(function.block(left).instructions.back());
    auto const targets = function.targets(jump);
    REQUIRE(targets.size() == 1);
    CHECK(targets[0].block == merge);
    CHECK(std::ranges::equal(function.operands(targets[0].arguments), std::array { one }));

    // compact() renumbers values in block order: the merge's parameter becomes the last but one.
    function.compact();
    REQUIRE(verify(function).has_value());
    CHECK(print(function)
          == "b0(v0:i32):\n"
             "  branch v0, b1(), b2()\n"
             "b1():\n"
             "  v1 = i32.const [value=1]\n"
             "  jump b3(v1)\n"
             "b2() cold:\n"
             "  v2 = i32.const [value=2]\n"
             "  jump b3(v2)\n"
             "b3(v3:i32):\n"
             "  v4 = i32.add v3, v0\n"
             "  return v4\n");
}

TEST_CASE("Function.printsEveryFormOfInstruction")
{
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    auto const exit = builder.createBlock();
    auto const index = builder.addParameter(entry, Type::I32);
    auto const bound = builder.addParameter(entry, Type::I64);
    builder.switchTo(entry);
    auto const base = builder.emit(
        Operation::MemoryBase, std::array { Type::Pointer }, {}, std::array<uint64_t, 1> { 0 })[0];
    auto const address = builder.emit(Operation::CheckMemory,
                                      std::array { Type::Pointer },
                                      std::array { index, base, bound },
                                      std::array<uint64_t, 3> { 0, 16, 4 })[0];
    auto const loaded = builder.emit(
        Operation::Load,
        std::array { Type::I64 },
        std::array { address },
        std::array { immediate(0), immediate(1), immediate(1), immediate(std::to_underlying(Type::I64)) })[0];
    auto const results = builder.emit(Operation::Call,
                                      std::array { Type::I32, Type::F64 },
                                      std::array { loaded, index },
                                      std::array<uint64_t, 1> { 7 });
    auto const resultIndex = results[0];
    builder.switchOn(resultIndex,
                     std::array { isoline::compiler::intermediate::BranchTo { .block = exit } },
                     isoline::compiler::intermediate::BranchTo { .block = exit });
    builder.switchTo(exit);
    builder.trap(isoline::runtime::TrapCode::Unreachable);

    REQUIRE(verify(function).has_value());
    CHECK(print(function)
          == "b0(v0:i32, v1:i64):\n"
             "  v2 = memory_base [memory=0]\n"
             "  v3 = check_memory v0, v2, v1 [memory=0, offset=16, span=4]\n"
             "  v4 = load v3 [memory=0, size=1, extension=1, type=i64]\n"
             "  v5, v6 = call v4, v0 [function=7]\n"
             "  switch v5, b1(), b1()\n"
             "b1():\n"
             "  trap [trap=0]\n");
    // A type immediate past the type table, as only a malformed instruction holds, prints as its number.
    auto const load = function.block(entry).instructions[2];
    builder.replaceImmediates(load, std::array { immediate(0), immediate(1), immediate(1), immediate(999) });
    CHECK(print(function).contains("  v4 = load v3 [memory=0, size=1, extension=1, type=999]\n"));
    function.remove(load);
    CHECK(print(function).contains("  removed\n"));
}

TEST_CASE("Function.variadicOperandsAndPools")
{
    // A call with 1'000 arguments and 1'000 results, whose results are returned: every one round-trips
    // through the operand pool, each block's parameters stay one run while instructions interleave.
    constexpr auto Count = std::size_t { 1'000 };
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    auto const exit = builder.createBlock();
    auto types = std::vector<Type> {};
    auto arguments = std::vector<ValueId> {};
    auto exitParameters = std::vector<ValueId> {};
    builder.switchTo(entry);
    for (auto const index: std::views::iota(std::size_t { 0 }, Count))
    {
        auto const type = index % 2 == 0 ? Type::I64 : Type::F32;
        types.push_back(type);
        arguments.push_back(builder.addParameter(entry, type));
        // Interleaved: a constant in the entry, then a parameter of the exit, so that neither block's
        // parameters sit at the pool's end when the next is added.
        std::ignore = builder.emit(Operation::I32Const, I32Result, {}, constant(index));
        exitParameters.push_back(builder.addParameter(exit, type));
    }
    auto const callResults = builder.emit(Operation::Call, types, arguments, std::array<uint64_t, 1> { 1 });
    auto const results = std::vector<ValueId>(callResults.begin(), callResults.end());
    builder.jump(exit, results);
    builder.switchTo(exit);
    builder.ret(exitParameters);

    REQUIRE(verify(function).has_value());
    CHECK(std::ranges::equal(function.operands(function.block(entry).parameters), arguments));
    CHECK(std::ranges::equal(function.operands(function.block(exit).parameters), exitParameters));
    auto const& call = function.instruction(function.block(entry).instructions[Count]);
    REQUIRE(call.operation == Operation::Call);
    CHECK(std::ranges::equal(function.operands(call.operands), arguments));
    REQUIRE(call.results.count == Count);
    for (auto const index: std::views::iota(std::size_t { 0 }, Count))
        CHECK(function.typeOf(function.operands(call.results)[index]) == types[index]);
    CHECK(call.type == Type::I64);
    auto const& jump = function.instruction(function.block(entry).instructions.back());
    CHECK(std::ranges::equal(function.operands(function.targets(jump)[0].arguments), results));

    // compact() keeps every one of them, and the order; compacting again changes nothing.
    function.compact();
    REQUIRE(verify(function).has_value());
    CHECK(function.valueCount() == 4 * Count);
    // Parameters of both blocks, the constants' results, the call's operands and results, the jump's
    // and the return's operands: no slot left over from a parameter run that moved.
    CHECK(function.operandPoolSize() == 7 * Count);
    auto const& compacted = function.instruction(function.block(entry).instructions[Count]);
    CHECK(compacted.operands.count == Count);
    CHECK(compacted.results.count == Count);
    auto const compactedText = print(function);
    function.compact();
    CHECK(print(function) == compactedText);
}

TEST_CASE("Function.compactDropsRemovedInstructions")
{
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    builder.switchTo(entry);
    auto const unused = builder.emit(Operation::I32Const, I32Result, {}, constant(5))[0];
    auto const kept = builder.emit(Operation::I32Const, I32Result, {}, constant(6))[0];
    builder.ret(std::array { kept });
    CHECK(unused == ValueId { 0 });
    function.remove(function.block(entry).instructions[0]);
    REQUIRE(verify(function).has_value());
    function.compact();
    REQUIRE(verify(function).has_value());
    CHECK(function.instructionCount() == 2);
    CHECK(function.valueCount() == 1);
    CHECK(function.immediatePoolSize() == 1);
    CHECK(print(function) == "b0():\n  v0 = i32.const [value=6]\n  return v0\n");
}

TEST_CASE("Function.compactStopsWhenInterrupted")
{
    // compact(interruption) asks every 65'536 instructions of each of its two walks: a function of 70'000 is
    // stopped once asked, and goes on when the answer is Continue; one of 1'000 is never asked.
    for (auto const count: { 70'000U, 1'000U })
        for (auto const answer: { WalkControl::Stop, WalkControl::Continue })
        {
            auto arena = Arena {};
            auto function = Function { arena.memory };
            auto builder = Builder { function };
            builder.switchTo(builder.createBlock());
            auto last = builder.emit(Operation::I32Const, I32Result, {}, constant(0))[0];
            for ([[maybe_unused]] auto const index: std::views::iota(1U, count))
                last = builder.emit(Operation::I32Const, I32Result, {}, constant(index))[0];
            builder.ret(std::array { last });
            auto const interruption = FixedInterruption { answer };
            auto const control = function.compact(interruption);
            INFO(count << " instructions");
            if (count < 65'536U)
            {
                CHECK(interruption.questions() == 0);
                CHECK(control == WalkControl::Continue);
            }
            else
            {
                // Stopped at the first question; asked again in the repacking walk when it went on.
                CHECK(interruption.questions() == (answer == WalkControl::Stop ? 1U : 2U));
                CHECK(control == answer);
            }
        }
}

TEST_CASE("Function.compactStopsInItsRepackingWalk")
{
    // Let go on through the numbering walk, compact() is stopped by the repacking walk's first question.
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    builder.switchTo(builder.createBlock());
    auto last = builder.emit(Operation::I32Const, I32Result, {}, constant(0))[0];
    for ([[maybe_unused]] auto const index: std::views::iota(1U, 70'000U))
        last = builder.emit(Operation::I32Const, I32Result, {}, constant(index))[0];
    builder.ret(std::array { last });
    auto const interruption = StoppingInterruption { 1 };
    CHECK(function.compact(interruption) == WalkControl::Stop);
    CHECK(interruption.questions() == 2);
}

TEST_CASE("Function.anInterruptionPollAsksOncePerIntervalAndStaysStopped")
{
    // A poll asks once its steps reach an interval, and once answered Stop answers Stop without asking
    // again; a poll of no interruption never stops.
    auto const interruption = FixedInterruption { WalkControl::Stop };
    auto poll = InterruptionPoll { &interruption };
    CHECK(poll.take(InterruptionPoll::Interval - 1) == WalkControl::Continue);
    CHECK(interruption.questions() == 0);
    CHECK(poll.take(1) == WalkControl::Stop);
    CHECK(poll.take(3 * InterruptionPoll::Interval) == WalkControl::Stop);
    CHECK(interruption.questions() == 1);
    CHECK(poll.control() == WalkControl::Stop);
    auto unasked = InterruptionPoll { nullptr };
    CHECK(unasked.take(3 * InterruptionPoll::Interval) == WalkControl::Continue);
}

TEST_CASE("Function.allocatesOnlyFromItsResource")
{
    // With the default resource refusing, building, verifying, analysing and compacting a function
    // succeed: every container takes the function's resource, not the default one.
    auto arena = Arena {};
    auto const refusingDefault = DefaultResourceScope { std::pmr::null_memory_resource() };
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    auto const loop = builder.createBlock();
    auto const exit = builder.createBlock();
    auto const counter = builder.addParameter(loop, Type::I32);
    builder.switchTo(entry);
    auto const zero = builder.emit(Operation::I32Const, I32Result, {}, constant(0))[0];
    builder.jump(loop, std::array { zero });
    builder.switchTo(loop);
    builder.branch(counter, loop, std::array { counter }, exit, {});
    builder.switchTo(exit);
    builder.ret({});
    auto const verified = verify(function);
    auto const graph = isoline::compiler::intermediate::controlFlowGraphOf(function, arena.memory);
    auto const dominators = isoline::compiler::intermediate::DominatorTree { graph, arena.memory };
    auto const loops = isoline::compiler::intermediate::LoopNesting { graph, dominators, arena.memory };
    function.compact();
    CHECK(verified.has_value());
    CHECK(loops.isHeader(loop));
}

TEST_CASE("Function.parameterGrowthDoublesTheRoom")
{
    // A block's parameters take 4 slots of room first, then move to twice their room each time it fills:
    // parameterGrowth() says how many pool entries the next addParameter() appends.
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    auto const block = builder.createBlock();
    auto growths = std::vector<uint64_t> {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 17))
    {
        auto const growth = function.parameterGrowth(block);
        auto const before = function.operandPoolSize();
        std::ignore = builder.addParameter(block, Type::I32);
        CHECK(function.operandPoolSize() - before == growth);
        growths.push_back(growth);
    }
    CHECK(growths == std::vector<uint64_t> { 4, 0, 0, 0, 8, 0, 0, 0, 16, 0, 0, 0, 0, 0, 0, 0, 32 });
}

TEST_CASE("Function.reserveParametersSizesTheRunOnce")
{
    // A block's run sized by reserveParameters() takes exactly the count reserved, and the parameters
    // added within it append nothing more; one past it grows the run by doubling again. Reserving none
    // appends nothing.
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    auto const block = builder.createBlock();
    auto const empty = builder.createBlock();
    builder.reserveParameters(empty, 0);
    CHECK(function.operandPoolSize() == 0);
    constexpr auto Count = uint64_t { 1'025 };
    builder.reserveParameters(block, Count);
    CHECK(function.operandPoolSize() == Count);
    for ([[maybe_unused]] auto const index: std::views::iota(uint64_t { 0 }, Count))
    {
        CHECK(function.parameterGrowth(block) == 0);
        std::ignore = builder.addParameter(block, Type::I32);
    }
    CHECK(function.operandPoolSize() == Count);
    CHECK(function.block(block).parameters.count == Count);
    CHECK(function.parameterGrowth(block) == 2 * Count);
}

TEST_CASE("Function.moveAssignmentWithinItsArena")
{
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    builder.switchTo(builder.createBlock());
    builder.ret({});
    auto other = Function { arena.memory };
    other = std::move(function);
    CHECK(other.blockCount() == 1);
    CHECK(&other.memory() == &arena.memory);
    CHECK(verify(other).has_value());
}

// The contract test below ends the process at a failed Require; tests/CMakeLists.txt runs it alone.

TEST_CASE("Contract.Function.moveAssignmentStaysInItsArena", "[.contract]")
{
    // Moving a function of one arena into a function of another would copy into the second arena while
    // memory() named the first.
    isoline::runtime::testing::endAtContractViolation();
    auto first = Arena {};
    auto second = Arena {};
    auto target = Function { first.memory };
    target = Function { second.memory };
    FAIL("SURVIVED: a function moved between arenas");
}

TEST_CASE("Function.schemaTypeColumnsMatchTheirFields")
{
    // A schema narrows the types of a `type` field only when it has one, and checks an access width only
    // against a `size` field and the type it names: the `type` field's for OfType, none for OfValue.
    using isoline::compiler::intermediate::AccessWidth;
    using isoline::compiler::intermediate::AnyType;
    for (auto const& schema: ImmediateSchemaTable)
    {
        INFO("schema " << static_cast<int>(schema.schema));
        auto const hasType = std::ranges::count(schema.fixed, ImmediateField::Type) == 1;
        auto const hasSize = std::ranges::count(schema.fixed, ImmediateField::Size) == 1;
        CHECK((hasType || schema.types == AnyType));
        CHECK((schema.width == AccessWidth::None || hasSize));
        CHECK((schema.width != AccessWidth::OfType || hasType));
        CHECK((schema.width != AccessWidth::OfValue || !hasType));
    }
}

TEST_CASE("Function.everySimdOpcodeHasOneOperation")
{
    // Every instruction of SIMD and of relaxed SIMD has one operation (P5b Task 18). One without an immediate
    // has the row SimdOperations.def generated for it: the only row of its text, Pure, with its instruction's
    // operand and result types. One with an immediate has the hand-written row of its form: v128.const,
    // i8x16.shuffle, a lane's extract or replace, a vector load, a lane's load or store, or v128.store, which
    // is a store of a V128 value.
    using isoline::binary::ImmediateKind;
    using isoline::compiler::intermediate::ImmediateSchema;
    using isoline::compiler::intermediate::OperationRow;
    using isoline::compiler::intermediate::vectorOperationOf;
    /// The row of the form of an instruction with an immediate, as the instruction's own row says it.
    auto const formOf = [](isoline::binary::OpcodeInfo const& info) {
        switch (info.immediate)
        {
            case ImmediateKind::V128Const: return Operation::V128Const;
            case ImmediateKind::Shuffle: return Operation::Shuffle;
            case ImmediateKind::LaneIndex:
                return isoline::binary::signatureInfo(info.signature).resultKinds().front()
                               == isoline::binary::ValueKind::V128
                           ? Operation::ReplaceLane
                           : Operation::ExtractLane;
            default: break;
        }
        auto const* access = isoline::binary::memoryAccessOf(info.opcode);
        REQUIRE(access != nullptr);
        auto const lane = access->shape == isoline::binary::VectorShape::Lane;
        if (access->access == isoline::binary::MemoryAccessKind::Store)
            return lane ? Operation::StoreLane : Operation::Store;
        return lane ? Operation::LoadLane : Operation::LoadVector;
    };
    auto instructions = std::size_t { 0 };
    auto generated = std::size_t { 0 };
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        if (info.proposal != isoline::Feature::Simd && info.proposal != isoline::Feature::RelaxedSimd)
        {
            CHECK_FALSE(vectorOperationOf(info.opcode).has_value());
            continue;
        }
        INFO(info.text);
        ++instructions;
        auto const operation = vectorOperationOf(info.opcode);
        REQUIRE(operation.has_value());
        if (info.immediate != ImmediateKind::None)
        {
            CHECK(*operation == formOf(info));
            continue;
        }
        ++generated;
        CHECK(std::ranges::count(OperationTable, info.text, &OperationRow::text) == 1);
        auto const& row = OperationTable[std::to_underlying(*operation)];
        CHECK(row.text == info.text);
        CHECK(row.effect == Effect::Pure);
        CHECK(row.immediates == ImmediateSchema::None);
        auto const& signature = isoline::binary::signatureInfo(info.signature);
        auto const& operands = operandSignatureRow(row.operands);
        CHECK(operands.tail == OperandTail::Fixed);
        REQUIRE(operands.count == signature.paramCount);
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { operands.count }))
            CHECK(operands.types[position] == operandTypeOf(signature.params[position]));
        REQUIRE(signature.resultCount == 1);
        CHECK(row.result == resultRuleOf(signature.results[0]));
    }
    // SIMD's 236 and relaxed SIMD's 20; of them 218 take no immediate.
    CHECK(instructions == 256);
    CHECK(generated == 218);
}

TEST_CASE("Function.terminatorOfAnOpenBlock")
{
    // A block without a terminator has none: neither an empty one, nor one that ends in a value, nor one
    // whose only terminator was removed.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = Function { memory };
    auto builder = Builder { function };
    auto const empty = builder.createBlock();
    CHECK_FALSE(function.terminator(empty).has_value());
    auto const open = builder.createBlock();
    builder.switchTo(open);
    std::ignore =
        builder.emit(Operation::I32Const, std::array { Type::I32 }, {}, std::array<uint64_t, 1> { 1 });
    CHECK_FALSE(function.terminator(open).has_value());
    builder.ret({});
    REQUIRE(function.terminator(open).has_value());
    function.instruction(*function.terminator(open)).operation = Operation::Removed;
    CHECK_FALSE(function.terminator(open).has_value());
}

TEST_CASE("Function.tableLookupsAtRunTime")
{
    // What the tables answer when asked at run time rather than in a static_assert: the rows in their
    // enumerator order, and the rules that fix no result type.
    using isoline::compiler::intermediate::fixedTypeOf;
    CHECK(isoline::compiler::intermediate::detail::isInEnumeratorOrder(
        OperationTable,
        [](isoline::compiler::intermediate::OperationRow const& row) { return row.operation; }));
    CHECK_FALSE(isoline::compiler::intermediate::detail::isInEnumeratorOrder(
        OperationTable,
        [](isoline::compiler::intermediate::OperationRow const&) { return Operation::Trap; }));
    for (auto const rule:
         { ResultRule::None, ResultRule::SameAsOperand0, ResultRule::FromImmediate, ResultRule::Multiple })
        CHECK_FALSE(fixedTypeOf(rule).has_value());
    CHECK(fixedTypeOf(ResultRule::Pointer) == Type::Pointer);
}

TEST_CASE("Function.removeBlocksRenumbersTheRest")
{
    // b0 -> b2 -> b4, with b1 and b3 removed: the kept blocks become b0, b1, b2 in their order, every target
    // follows, and the removed blocks' instructions are Removed until compact() drops them.
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    auto blocks = std::vector<BlockId> {};
    for ([[maybe_unused]] auto const block: std::views::iota(0, 5))
        blocks.push_back(builder.createBlock());
    auto const carried = builder.addParameter(blocks[4], Type::I32);
    builder.switchTo(blocks[0]);
    builder.jump(blocks[2], {});
    builder.switchTo(blocks[1]);
    builder.jump(blocks[3], {});
    builder.switchTo(blocks[2]);
    auto const value =
        builder.emit(Operation::I32Const, std::array { Type::I32 }, {}, std::array { uint64_t { 7 } })[0];
    builder.jump(blocks[4], std::array { value });
    builder.switchTo(blocks[3]);
    builder.jump(blocks[4], std::array { value });
    builder.switchTo(blocks[4]);
    builder.ret(std::array { carried });
    auto const removedJump = *function.terminator(blocks[1]);
    function.removeBlocks(std::array { blocks[1], blocks[3] });
    REQUIRE(function.blockCount() == 3);
    CHECK(function.successors(BlockId { 0 }) == std::pmr::vector<BlockId> { BlockId { 1 } });
    CHECK(function.successors(BlockId { 1 }) == std::pmr::vector<BlockId> { BlockId { 2 } });
    CHECK(function.block(BlockId { 2 }).parameters.count == 1);
    CHECK(function.instruction(removedJump).operation == Operation::Removed);
    CHECK(verify(function).has_value());
    function.compact();
    CHECK(verify(function).has_value());
    CHECK(function.instructionCount() == 4);
    // Removing nothing changes nothing.
    function.removeBlocks({});
    CHECK(function.blockCount() == 3);
}

TEST_CASE("Function.replaceImmediatesRewritesAnInstruction")
{
    auto arena = Arena {};
    auto function = Function { arena.memory };
    auto builder = Builder { function };
    builder.switchTo(builder.createBlock());
    auto const value =
        builder.emit(Operation::I32Const, std::array { Type::I32 }, {}, std::array { uint64_t { 1 } })[0];
    builder.ret(std::array { value });
    builder.replaceImmediates(0, std::array { uint64_t { 99 } });
    CHECK(function.immediates(function.instruction(0).immediates)[0] == 99);
    CHECK(verify(function).has_value());
}

namespace
{

/// Two blocks, the entry jumping to the other.
struct TwoBlocks
{
    Arena arena {};
    Function function { arena.memory };
    Builder builder { function };
    BlockId entry = builder.createBlock();
    BlockId other = builder.createBlock();

    TwoBlocks()
    {
        builder.switchTo(entry);
        builder.jump(other, {});
        builder.switchTo(other);
        builder.ret({});
    }
};

} // namespace

TEST_CASE("Contract.Function.removeBlocksKeepsTheEntry", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto blocks = TwoBlocks {};
    blocks.function.removeBlocks(std::array { blocks.entry });
    FAIL("SURVIVED: the entry block removed");
}

TEST_CASE("Contract.Function.removeBlocksLeavesNoEdgeIntoThem", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto blocks = TwoBlocks {};
    blocks.function.removeBlocks(std::array { blocks.other });
    FAIL("SURVIVED: a removed block a kept one branches to");
}

TEST_CASE("Contract.Builder.reserveParametersOnce", "[.contract]")
{
    // A block's parameter run is sized once, before its first parameter: a second reservation would
    // leave the first's room unused.
    isoline::runtime::testing::endAtContractViolation();
    std::pmr::monotonic_buffer_resource memory;
    auto function = Function { memory };
    auto builder = Builder { function };
    auto const block = builder.createBlock();
    builder.reserveParameters(block, 2);
    builder.reserveParameters(block, 2);
    FAIL("SURVIVED: a parameter run reserved twice");
}

TEST_CASE("Function.removeBlocksKeepsAnUnterminatedBlock")
{
    // Removing blocks retargets the kept blocks' terminators; a kept block not terminated yet has none.
    std::pmr::monotonic_buffer_resource memory;
    auto function = Function { memory };
    auto builder = Builder { function };
    auto const entry = builder.createBlock();
    auto const dropped = builder.createBlock();
    auto const open = builder.createBlock();
    builder.switchTo(entry);
    builder.ret({});
    builder.switchTo(dropped);
    builder.ret({});
    function.removeBlocks(std::array { dropped });
    CHECK(function.blockCount() == 2);
    CHECK_FALSE(function.terminator(BlockId { 1 }).has_value());
    CHECK(std::to_underlying(open) == 2); // its ID before the removal
}
