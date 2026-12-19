// SPDX-License-Identifier: Apache-2.0
#pragma once

// The executed atomic cases every backend's everySelectionRowExecuted runs: a module of three functions
// (setup, peek and a carrier), the carrier's IR rewritten into one atomic operation (IrRewrite), compiled,
// called, and its result, its trap and the word it leaves compared with what the operation means, computed
// here independently of the code. Test support.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/Validator.hpp>

namespace isoline::execution::testing::atomics
{

using binary::AddressType;
using binary::AtomicOperation;
using binary::FuncType;
using binary::Limits;
using binary::Opcode;
using binary::ValueType;
using binary::testing::Bytes;
using binary::testing::code;
using binary::testing::localGet;
using binary::testing::ModuleBuilder;
using compiler::intermediate::BlockId;
using compiler::intermediate::Extension;
using compiler::intermediate::Function;
using compiler::intermediate::Operation;
using compiler::intermediate::Type;
using compiler::intermediate::ValueId;
using compiler::translation::testing::access;
using compiler::translation::testing::opcodeBytes;
using runtime::I32;
using runtime::I64;
using runtime::TrapCode;
using runtime::Value;

/// The widths of an atomic access, in bytes.
inline constexpr auto AccessWidths = std::to_array<uint64_t>({ 1, 2, 4, 8 });

/// The value bits of @p value, an I32 or an I64.
inline uint64_t bitsOf(Value const& value)
{
    if (auto const* i64 = std::get_if<I64>(&value))
        return i64->bits;
    return std::get<I32>(value).bits;
}

/// What a carrier is rewritten into.
enum class Carried : uint8_t
{
    Load,             ///< atomicLoad.
    Store,            ///< atomicStore.
    ReadModifyWrite,  ///< atomicReadModifyWrite, its result returned.
    UnusedResult,     ///< atomicReadModifyWrite, its result unread (the function returns its operand).
    CompareExchange,  ///< atomicCompareExchange.
    Alignment,        ///< checkAlignment of the address, then the operand returned.
    Fence,            ///< fence, then the operand returned.
    SharedMemorySize, ///< sharedMemorySize, as memory.size's bytes.
};

/// One executed case: the carrier's rewrite, its arguments, and what it must leave.
struct ExecutedCase
{
    std::string_view name;
    Carried carried;
    AtomicOperation operation = AtomicOperation::Load; ///< A read-modify-write's.
    uint64_t size = 8;                                 ///< The access's bytes.
    uint32_t address = 8;                              ///< The carrier's address.
    uint64_t offset = 0;                               ///< An alignment check's offset.
    uint64_t operand = 0;                              ///< The second argument.
    uint64_t replacement = 0;                          ///< The third argument.
};

/// The word at address 8 before each case.
constexpr auto InitialWord = uint64_t { 0x8877'6655'4433'2211 };

/// A value with bits set in every byte, so that a narrow access that read or wrote past its width shows.
constexpr auto WideOperand = uint64_t { 0x0102'0304'0506'0708 };

/// The low @p size bytes of @p value.
constexpr uint64_t wrapped(uint64_t value, uint64_t size) noexcept
{
    return size == 8 ? value : value & ((uint64_t { 1 } << (size * 8)) - 1);
}

/// What a case's carrier returns, or its trap, and the word at address 8 after it.
struct Outcome
{
    std::expected<uint64_t, TrapCode> result;
    uint64_t word = InitialWord;
};

/// What @p row must give: computed here, independently of the code.
inline Outcome expectedOf(ExecutedCase const& row)
{
    auto const old = wrapped(InitialWord, row.size);
    auto const mask = wrapped(~uint64_t { 0 }, row.size);
    auto const written = [&](uint64_t value) {
        return (InitialWord & ~mask) | wrapped(value, row.size);
    };
    switch (row.carried)
    {
        case Carried::Load: return Outcome { .result = old };
        case Carried::Store: return Outcome { .result = row.operand, .word = written(row.operand) };
        case Carried::ReadModifyWrite:
        case Carried::UnusedResult: {
            auto const value = [&]() -> uint64_t {
                switch (row.operation)
                {
                    case AtomicOperation::Add: return old + row.operand;
                    case AtomicOperation::Sub: return old - row.operand;
                    case AtomicOperation::And: return old & row.operand;
                    case AtomicOperation::Or: return old | row.operand;
                    case AtomicOperation::Xor: return old ^ row.operand;
                    default: return row.operand;
                }
            }();
            return Outcome { .result = row.carried == Carried::UnusedResult ? row.operand : old,
                             .word = written(value) };
        }
        case Carried::CompareExchange:
            return Outcome { .result = old,
                             .word = wrapped(row.operand, row.size) == old ? written(row.replacement)
                                                                           : InitialWord };
        case Carried::Alignment:
            if ((row.address + row.offset) % row.size != 0)
                return Outcome { .result = std::unexpected { TrapCode::UnalignedAtomic } };
            return Outcome { .result = row.operand };
        case Carried::Fence: return Outcome { .result = row.operand };
        case Carried::SharedMemorySize: return Outcome { .result = 1 };
    }
    return Outcome { .result = 0 };
}

/// Whether a carrier stores rather than loads.
constexpr bool storesIn(Carried carried) noexcept
{
    return carried == Carried::Store || carried == Carried::Alignment || carried == Carried::Fence;
}

/// The module of @p row: setup (i32 i64) stores a word, peek (i32) -> i64 loads one, and the carrier
/// (i32 i64 i64) -> i64: an i64.load32_s of its address, an i64.store32 of its operand there then the
/// operand, or memory.size, which the rewrite finds by those (no other function has one).
inline ModuleBuilder carrierModule(Carried carried)
{
    auto const i32 = ValueType { binary::I32 };
    auto const i64 = ValueType { binary::I64 };
    auto body = Bytes {};
    if (carried == Carried::SharedMemorySize)
        body = code({ opcodeBytes(Opcode::MemorySize), { 0x00 }, opcodeBytes(Opcode::I64ExtendI32U) });
    else if (storesIn(carried))
        body = code({ localGet(0), localGet(1), access(Opcode::I64Store32, 0, 0), localGet(1) });
    else
        body = code({ localGet(0), access(Opcode::I64Load32S, 0, 0) });
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { i32, i64 }, .results = {} })
        .type(FuncType { .params = { i32 }, .results = { i64 } })
        .type(FuncType { .params = { i32, i64, i64 }, .results = { i64 } })
        .function(0, {}, code({ localGet(0), localGet(1), access(Opcode::I64Store, 0, 0) }))
        .function(1, {}, code({ localGet(0), access(Opcode::I64Load, 0, 0) }))
        .function(2, {}, std::move(body))
        .memory(Limits { .min = 1, .max = 1, .addressType = AddressType::I32 });
    return builder;
}

/// The instruction of @p function that @p matches, if any.
template <typename Match>
std::optional<uint32_t> findInstruction(Function const& function, Match const& matches)
{
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (matches(function.instruction(index), function.immediates(function.instruction(index).immediates)))
            return index;
    return std::nullopt;
}

/// The rewrite of @p row's carrier into its atomic operation; a function without the carrier stays as it is.
inline std::function<void(Function&)> rewriteOf(ExecutedCase const& row)
{
    return [row](Function& function) {
        auto builder = compiler::intermediate::Builder { function };
        auto const parameters = function.operands(function.block(BlockId { 0 }).parameters);
        auto const operand = parameters.size() > 1 ? parameters[1] : ValueId {};
        auto const toI64 = static_cast<uint64_t>(std::to_underlying(Type::I64));
        if (row.carried == Carried::SharedMemorySize)
        {
            auto const bound = findInstruction(function, [](auto const& instruction, auto immediates) {
                return (instruction.operation == Operation::LoadContext
                        && immediates[0]
                               == std::to_underlying(compiler::intermediate::ContextValue::Memory0Bound))
                       || (instruction.operation == Operation::MemoryBound && immediates[0] == 0);
            });
            if (!bound)
                return;
            function.instruction(*bound).operation = Operation::SharedMemorySize;
            builder.replaceImmediates(*bound, std::array { uint64_t { 0 } });
            return;
        }
        if (storesIn(row.carried))
        {
            auto const store = findInstruction(function, [](auto const& instruction, auto immediates) {
                return instruction.operation == Operation::Store && immediates[1] == 4;
            });
            if (!store)
                return;
            auto& instruction = function.instruction(*store);
            switch (row.carried)
            {
                case Carried::Store:
                    instruction.operation = Operation::AtomicStore;
                    builder.replaceImmediates(*store, std::array { uint64_t { 0 }, row.size });
                    break;
                case Carried::Alignment:
                    instruction.operation = Operation::CheckAlignment;
                    builder.replaceOperands(*store, std::array { parameters[0] });
                    builder.replaceImmediates(*store, std::array { uint64_t { 0 }, row.offset, row.size });
                    break;
                default:
                    instruction.operation = Operation::Fence;
                    builder.replaceOperands(*store, std::span<ValueId const> {});
                    builder.replaceImmediates(*store, std::span<uint64_t const> {});
                    break;
            }
            return;
        }
        auto const load = findInstruction(function, [](auto const& instruction, auto immediates) {
            return instruction.operation == Operation::Load
                   && immediates[2] == std::to_underlying(Extension::Sign);
        });
        if (!load)
            return;
        auto const pointer = function.operands(function.instruction(*load).operands)[0];
        switch (row.carried)
        {
            case Carried::Load:
                function.instruction(*load).operation = Operation::AtomicLoad;
                builder.replaceImmediates(
                    *load,
                    std::array {
                        uint64_t { 0 }, row.size, uint64_t { std::to_underlying(Extension::Zero) }, toI64 });
                break;
            case Carried::CompareExchange:
                function.instruction(*load).operation = Operation::AtomicCompareExchange;
                builder.replaceOperands(*load, std::array { pointer, operand, parameters[2] });
                builder.replaceImmediates(*load, std::array { uint64_t { 0 }, row.size, toI64 });
                break;
            default: {
                function.instruction(*load).operation = Operation::AtomicReadModifyWrite;
                builder.replaceOperands(*load, std::array { pointer, operand });
                builder.replaceImmediates(
                    *load,
                    std::array {
                        uint64_t { 0 }, row.size, uint64_t { std::to_underlying(row.operation) }, toI64 });
                if (row.carried != Carried::UnusedResult)
                    break;
                // Its result unread: the function returns the operand instead.
                auto const ret = findInstruction(function, [](auto const& instruction, auto) {
                    return instruction.operation == Operation::Return;
                });
                REQUIRE(ret.has_value());
                builder.replaceOperands(*ret, std::array { operand });
            }
            break;
        }
    };
}

/// The validated module @p builder builds.
inline std::shared_ptr<validate::ValidatedModule const> validatedOf(ModuleBuilder const& builder)
{
    auto module =
        validate::ValidatedModule::load(builder.build(), FeatureSet::all(), binary::DecodeLimits {});
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// The executed cases: every read-modify-write at every width, the compare-exchange matching (its expected
/// value's high bits set, which the wrap drops) and not, the store and load at every width, the alignment
/// check passing and trapping, the fence and the size.
inline std::vector<ExecutedCase> executedCases()
{
    auto cases = std::vector<ExecutedCase> {};
    for (auto const size: AccessWidths)
    {
        cases.push_back({ .name = "load", .carried = Carried::Load, .size = size });
        cases.push_back({ .name = "store", .carried = Carried::Store, .size = size, .operand = WideOperand });
        for (auto const operation: { AtomicOperation::Add,
                                     AtomicOperation::Sub,
                                     AtomicOperation::And,
                                     AtomicOperation::Or,
                                     AtomicOperation::Xor,
                                     AtomicOperation::Exchange })
        {
            cases.push_back({ .name = "read-modify-write",
                              .carried = Carried::ReadModifyWrite,
                              .operation = operation,
                              .size = size,
                              .operand = WideOperand });
            cases.push_back({ .name = "unused read-modify-write",
                              .carried = Carried::UnusedResult,
                              .operation = operation,
                              .size = size,
                              .operand = WideOperand });
        }
        auto const highBits = size == 8 ? uint64_t { 0 } : uint64_t { 0xdead } << (size * 8);
        cases.push_back({ .name = "compare-exchange, equal",
                          .carried = Carried::CompareExchange,
                          .size = size,
                          .operand = wrapped(InitialWord, size) | highBits,
                          .replacement = WideOperand });
        cases.push_back({ .name = "compare-exchange, unequal",
                          .carried = Carried::CompareExchange,
                          .size = size,
                          .operand = wrapped(InitialWord, size) ^ 1,
                          .replacement = WideOperand });
        cases.push_back(
            { .name = "alignment, aligned", .carried = Carried::Alignment, .size = size, .operand = 7 });
        cases.push_back({ .name = "alignment, by the offset",
                          .carried = Carried::Alignment,
                          .size = size,
                          .address = 9,
                          .offset = size - 1,
                          .operand = 7 });
        if (size > 1)
            cases.push_back({ .name = "alignment, misaligned",
                              .carried = Carried::Alignment,
                              .size = size,
                              .address = 9,
                              .operand = 7 });
    }
    cases.push_back({ .name = "fence", .carried = Carried::Fence, .operand = 7 });
    cases.push_back({ .name = "memory size", .carried = Carried::SharedMemorySize });
    return cases;
}

/// Runs @p row compiled for @p config: the word set up, the carrier called, its result or its trap and the
/// word it leaves checked against expectedOf().
/// @param row The case.
/// @param config The compile: the host's target, with the CPU features whose rows the run takes.
inline void runExecutedCase(ExecutedCase const& row, compiler::CompileConfig const& config)
{
    CAPTURE(row.name, std::to_underlying(row.operation), row.size, row.address, row.offset);
    auto created =
        CompiledInstance::create(validatedOf(carrierModule(row.carried)), config, {}, rewriteOf(row));
    REQUIRE(created.has_value());
    auto& instance = **created;
    REQUIRE(instance
                .call(0,
                      std::array { runtime::Value { runtime::I32 { .bits = 8 } },
                                   runtime::Value { runtime::I64 { .bits = InitialWord } } })
                .has_value());
    auto const called =
        instance.call(2,
                      std::array { runtime::Value { runtime::I32 { .bits = row.address } },
                                   runtime::Value { runtime::I64 { .bits = row.operand } },
                                   runtime::Value { runtime::I64 { .bits = row.replacement } } });
    auto const expected = expectedOf(row);
    if (!expected.result)
    {
        REQUIRE_FALSE(called.has_value());
        auto const* trap = std::get_if<runtime::Trap>(&called.error());
        REQUIRE(trap != nullptr);
        CHECK(trap->code == expected.result.error());
    }
    else
    {
        REQUIRE(called.has_value());
        REQUIRE(called->size() == 1);
        CHECK(bitsOf(called->front()) == *expected.result);
    }
    auto const peeked = instance.call(1, std::array { runtime::Value { runtime::I32 { .bits = 8 } } });
    REQUIRE(peeked.has_value());
    CHECK(bitsOf(peeked->front()) == expected.word);
}

/// Whether a case runs where it is compiled: only where the host runs the target's code.
enum class Execution : uint8_t
{
    CompileOnly, ///< Compiled, not run: another target's code.
    Runs,        ///< Compiled and called.
};

/// One executed atomic of a constant address, compiled from WebAssembly with the passes, which fold its
/// alignment check: an aligned address runs the access, a misaligned one is the UnalignedAtomic trap.
struct ConstantAddressCase
{
    std::string_view instruction; ///< The atomic, as the text format names it.
    std::string_view operands;    ///< What it takes after its address, in the text format.
    uint64_t size;                ///< Its bytes.
    uint32_t address;             ///< The constant address.
    uint32_t offset;              ///< Its static offset.
};

/// The executed constant-address cases: a load, a store, a read-modify-write and a compare-exchange at
/// every width above a byte, each aligned, misaligned by its address and misaligned by its offset; a byte
/// at an odd address, which is always aligned.
inline std::vector<ConstantAddressCase> constantAddressCases()
{
    struct Form
    {
        std::string_view instruction;
        std::string_view operands;
        uint64_t size;
    };
    auto const forms = std::to_array<Form>({
        { "i64.atomic.load16_u", "", 2 },
        { "i64.atomic.store32", "(i64.const 5)", 4 },
        { "i64.atomic.rmw.add", "(i64.const 1)", 8 },
        { "i64.atomic.rmw32.cmpxchg_u", "(i64.const 0) (i64.const 9)", 4 },
    });
    auto cases = std::vector<ConstantAddressCase> {};
    for (auto const& form: forms)
    {
        auto const size = static_cast<uint32_t>(form.size);
        for (auto const& [address, offset]: { std::pair { 2 * size, 0U },
                                              std::pair { size + 1, 0U },
                                              std::pair { size, 1U },
                                              std::pair { size + 1, size - 1 } })
            cases.push_back({ .instruction = form.instruction,
                              .operands = form.operands,
                              .size = form.size,
                              .address = address,
                              .offset = offset });
    }
    cases.push_back({ .instruction = "i64.atomic.rmw8.add_u",
                      .operands = "(i64.const 1)",
                      .size = 1,
                      .address = 3,
                      .offset = 0 });
    return cases;
}

/// The module of @p row: one function () -> i64 of the atomic at its constant address, its result
/// extended to i64, or 7 after a store.
inline std::string constantAddressModule(ConstantAddressCase const& row)
{
    auto const isStore = row.instruction.contains("store");
    return std::format("(module (memory 1 1 shared) (func (result i64) ({} offset={} (i32.const {}) {}){}))",
                       row.instruction,
                       row.offset,
                       row.address,
                       row.operands,
                       isStore ? " (i64.const 7)" : "");
}

/// Compiles @p row for @p config with the passes and, where @p executes, runs it: a misaligned address
/// traps UnalignedAtomic, an aligned one returns what the zeroed bytes held (7 after a store).
inline void runConstantAddressCase(ConstantAddressCase const& row,
                                   compiler::CompileConfig const& config,
                                   Execution executes)
{
    CAPTURE(row.instruction, row.address, row.offset);
    auto const module = moduleOf(constantAddressModule(row));
    if (executes == Execution::CompileOnly)
    {
        CHECK(compileModule(*module, config, nullptr, nullptr).has_value());
        return;
    }
    auto created = CompiledInstance::create(module, config);
    REQUIRE(created.has_value());
    auto const called = (*created)->call(0, {});
    if ((row.address + row.offset) % row.size != 0)
    {
        REQUIRE_FALSE(called.has_value());
        auto const* trap = std::get_if<runtime::Trap>(&called.error());
        REQUIRE(trap != nullptr);
        CHECK(trap->code == TrapCode::UnalignedAtomic);
        return;
    }
    REQUIRE(called.has_value());
    REQUIRE(called->size() == 1);
    auto const isStore = row.instruction.contains("store");
    CHECK(bitsOf(called->front()) == (isStore ? 7U : 0U));
}

/// One executed read-modify-write of a constant operand whose result nothing reads, compiled from
/// WebAssembly with the passes: a lock form in memory of an imm8 where the constant fits one, of a register
/// where it does not.
struct ConstantOperandCase
{
    std::string instruction;   ///< The read-modify-write, as the text format names it.
    std::string_view type;     ///< Its operand's type: i32 or i64.
    AtomicOperation operation; ///< What it does.
    uint64_t size;             ///< Its bytes.
    int64_t operand;           ///< The constant.
};

/// The executed constant-operand cases: add, sub, and, or and xor at every width, each of a constant that
/// fits an imm8 sign-extended to the width, of one at either end of that, and of one past it.
inline std::vector<ConstantOperandCase> constantOperandCases()
{
    struct Form
    {
        std::string_view pattern; ///< {} for the operation's name.
        std::string_view type;
        uint64_t size;
    };
    auto const forms = std::to_array<Form>({
        { "i32.atomic.rmw8.{}_u", "i32", 1 },
        { "i32.atomic.rmw16.{}_u", "i32", 2 },
        { "i32.atomic.rmw.{}", "i32", 4 },
        { "i64.atomic.rmw32.{}_u", "i64", 4 },
        { "i64.atomic.rmw.{}", "i64", 8 },
    });
    auto const operations = std::to_array<std::pair<AtomicOperation, std::string_view>>({
        { AtomicOperation::Add, "add" },
        { AtomicOperation::Sub, "sub" },
        { AtomicOperation::And, "and" },
        { AtomicOperation::Or, "or" },
        { AtomicOperation::Xor, "xor" },
    });
    auto cases = std::vector<ConstantOperandCase> {};
    for (auto const& form: forms)
        for (auto const& [operation, name]: operations)
            for (auto const operand: { int64_t { 1 },
                                       int64_t { -1 },
                                       int64_t { 127 },
                                       int64_t { -128 },
                                       int64_t { 128 },
                                       int64_t { 300 } })
                cases.push_back({ .instruction = std::vformat(form.pattern, std::make_format_args(name)),
                                  .type = form.type,
                                  .operation = operation,
                                  .size = form.size,
                                  .operand = operand });
    return cases;
}

/// The module of @p row: one function () -> i64 that stores InitialWord at address 8, runs the
/// read-modify-write of its constant there, drops its result, and returns the word.
inline std::string constantOperandModule(ConstantOperandCase const& row)
{
    return std::format("(module (memory 1 1 shared) (func (result i64)"
                       " (i64.atomic.store (i32.const 8) (i64.const {}))"
                       " (drop ({} (i32.const 8) ({}.const {})))"
                       " (i64.atomic.load (i32.const 8))))",
                       static_cast<int64_t>(InitialWord),
                       row.instruction,
                       row.type,
                       row.operand);
}

/// Compiles @p row for @p config with the passes and, where @p executes, runs it: the word it returns is
/// expectedOf()'s for the same operation on a register operand.
inline void runConstantOperandCase(ConstantOperandCase const& row,
                                   compiler::CompileConfig const& config,
                                   Execution executes)
{
    CAPTURE(row.instruction, row.operand);
    auto const module = moduleOf(constantOperandModule(row));
    if (executes == Execution::CompileOnly)
    {
        CHECK(compileModule(*module, config, nullptr, nullptr).has_value());
        return;
    }
    auto created = CompiledInstance::create(module, config);
    REQUIRE(created.has_value());
    auto const called = (*created)->call(0, {});
    REQUIRE(called.has_value());
    REQUIRE(called->size() == 1);
    auto const expected = expectedOf(ExecutedCase { .name = row.instruction,
                                                    .carried = Carried::UnusedResult,
                                                    .operation = row.operation,
                                                    .size = row.size,
                                                    .operand = static_cast<uint64_t>(row.operand) });
    CHECK(bitsOf(called->front()) == expected.word);
}

} // namespace isoline::execution::testing::atomics
