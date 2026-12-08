// SPDX-License-Identifier: Apache-2.0
// x86-64's atomics of a shared memory (the threads proposal, D3): their encoding rows read back by llvm-mc's
// cached agreement, their selection rows' shapes, and every row executed. Compiled code refuses threads until
// every target selects them (CompilerFeatureTable's Threads row), so the executed rows are reached by
// rewriting a plain module's IR into the atomic operations before selection (IrRewrite): on x86-64 an atomic
// of an unshared memory runs as it does on a shared one, one agent observing it.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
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
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/EncodingSamples.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/validate/Validator.hpp>

using isoline::Feature;
using isoline::binary::AddressType;
using isoline::binary::AtomicOperation;
using isoline::binary::FuncType;
using isoline::binary::Limits;
using isoline::binary::MemoryType;
using isoline::binary::Opcode;
using isoline::binary::Sharing;
using isoline::binary::ValueType;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::encodeU32;
using isoline::binary::testing::localGet;
using isoline::binary::testing::ModuleBuilder;
using isoline::compiler::intermediate::BlockId;
using isoline::compiler::intermediate::Extension;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::ValueId;
using isoline::compiler::translation::testing::access;
using isoline::compiler::translation::testing::opcodeBytes;
using isoline::compiler::x86_64::AtomicWidthTable;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::testing::joined;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// Every encoding row the atomics added: what llvm-mc's agreement must hold.
constexpr auto AtomicMnemonics = std::to_array<Mnemonic>({
    Mnemonic::Xadd64MR,    Mnemonic::Xadd32MR,    Mnemonic::Xadd16MR,    Mnemonic::Xadd8MR,
    Mnemonic::Cmpxchg64MR, Mnemonic::Cmpxchg32MR, Mnemonic::Cmpxchg16MR, Mnemonic::Cmpxchg8MR,
    Mnemonic::Xchg64MR,    Mnemonic::Xchg32MR,    Mnemonic::Xchg16MR,    Mnemonic::Xchg8MR,
    Mnemonic::LockAnd64MR, Mnemonic::LockAnd32MR, Mnemonic::LockAnd16MR, Mnemonic::LockAnd8MR,
    Mnemonic::LockOr64MR,  Mnemonic::LockOr32MR,  Mnemonic::LockOr16MR,  Mnemonic::LockOr8MR,
    Mnemonic::LockXor64MR, Mnemonic::LockXor32MR, Mnemonic::LockXor16MR, Mnemonic::LockXor8MR,
    Mnemonic::Mfence,      Mnemonic::RepMovsb,    Mnemonic::Std,         Mnemonic::Cld,
});

/// Every selection row the atomics added.
constexpr auto AtomicRows = std::to_array<SelectionRowId>({
    SelectionRowId::CheckAlignment,
    SelectionRowId::AtomicLoad,
    SelectionRowId::AtomicStore,
    SelectionRowId::AtomicUnusedReadModifyWrite,
    SelectionRowId::AtomicReadModifyWrite,
    SelectionRowId::AtomicCompareExchange,
    SelectionRowId::Fence,
    SelectionRowId::SharedMemorySize,
});

/// A shared memory of one page, at most two.
MemoryType sharedMemory()
{
    return MemoryType { .limits = Limits { .min = 1, .max = 2, .addressType = AddressType::I32 },
                        .sharing = Sharing::Shared };
}

/// An atomic @p opcode of memory 0 at offset 0, naturally aligned.
Bytes atomic(Opcode opcode)
{
    auto const alignment = isoline::binary::naturalAlignmentOf(opcode).value_or(0);
    return code({ opcodeBytes(opcode), encodeU32(alignment), encodeU32(0) });
}

/// A module of a shared memory and one function of @p type and @p body.
ModuleBuilder sharedModule(FuncType type, Bytes body)
{
    auto builder = isoline::compiler::translation::testing::oneFunction(std::move(type), {}, std::move(body));
    builder.memory(sharedMemory());
    return builder;
}

/// How a test selects: lowering threads.
SelectionOptions threads()
{
    auto options = SelectionOptions {};
    options.translation.features = isoline::compiler::compiledFeatures().with(Feature::Threads);
    return options;
}

/// The names of what @p builder's function selects to, lowering threads.
std::vector<std::string_view> selectedNamesOf(ModuleBuilder const& builder)
{
    auto const selected = selectOf(builder, threads());
    return namesOf(*selected->function);
}

/// The value bits of @p value, an I32 or an I64.
uint64_t bitsOf(Value const& value)
{
    if (auto const* i64 = std::get_if<I64>(&value))
        return i64->bits;
    return std::get<I32>(value).bits;
}

// The executed rows (everySelectionRowExecuted): a module of three functions, the carrier's IR rewritten.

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
Outcome expectedOf(ExecutedCase const& row)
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
ModuleBuilder carrierModule(Carried carried)
{
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const i64 = ValueType { isoline::binary::I64 };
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
std::function<void(Function&)> rewriteOf(ExecutedCase const& row)
{
    return [row](Function& function) {
        auto builder = isoline::compiler::intermediate::Builder { function };
        auto const parameters = function.operands(function.block(BlockId { 0 }).parameters);
        auto const operand = parameters.size() > 1 ? parameters[1] : ValueId {};
        auto const toI64 = static_cast<uint64_t>(std::to_underlying(Type::I64));
        if (row.carried == Carried::SharedMemorySize)
        {
            auto const bound = findInstruction(function, [](auto const& instruction, auto immediates) {
                return (instruction.operation == Operation::LoadContext
                        && immediates[0]
                               == std::to_underlying(
                                   isoline::compiler::intermediate::ContextValue::Memory0Bound))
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
std::shared_ptr<isoline::validate::ValidatedModule const> validatedOf(ModuleBuilder const& builder)
{
    auto module = isoline::validate::ValidatedModule::load(
        builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// The executed cases: every read-modify-write at every width, the compare-exchange matching (its expected
/// value's high bits set, which the wrap drops) and not, the store and load at every width, the alignment
/// check passing and trapping, the fence and the size.
std::vector<ExecutedCase> executedCases()
{
    auto cases = std::vector<ExecutedCase> {};
    for (auto const& width: AtomicWidthTable)
    {
        auto const size = uint64_t { width.size };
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

/// The cached agreement of llvm-mc with every sample, tests/encoding/x86_64.golden.
std::set<std::string> goldenLines()
{
    auto stream = std::ifstream { ISOLINE_SOURCE_DIR "/tests/encoding/x86_64.golden" };
    REQUIRE(stream.good());
    auto lines = std::set<std::string> {};
    auto line = std::string {};
    while (std::getline(stream, line))
        lines.insert(line);
    return lines;
}

} // namespace

TEST_CASE("X86Atomics.everyRowEncodesAsLlvmMc")
{
    // Every sample of every atomic row encodes, and its line (bytes, intended text, row) is one llvm-mc
    // agreed to (scripts/check-encodings.py, which wrote the golden): a lock prefix, a 66 F0 pair, a REX of a
    // byte register and rep movsb's implicit operands are each read back as the instruction meant.
    auto const golden = goldenLines();
    for (auto const mnemonic: AtomicMnemonics)
    {
        auto const samples = isoline::compiler::x86_64::samplesFor(mnemonic);
        INFO(isoline::compiler::x86_64::encodingRow(mnemonic).name);
        REQUIRE_FALSE(samples.empty());
        for (auto const& sample: samples)
        {
            auto const line = isoline::compiler::x86_64::sampleLine(sample);
            REQUIRE(line.has_value());
            INFO(*line);
            CHECK(golden.contains(*line));
        }
    }
}

TEST_CASE("X86Atomics.everySelectionRowExecuted")
{
    // Every atomic selection row runs: each case's carrier rewritten into its atomic operation, compiled,
    // called, and its result, its trap and the word it leaves compared with what the operation means; and the
    // cases select every row the atomics added.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    auto hits = std::set<SelectionRowId> {};
    for (auto const& row: executedCases())
    {
        CAPTURE(row.name, std::to_underlying(row.operation), row.size, row.address, row.offset);
        auto const builder = carrierModule(row.carried);
        auto options = SelectionOptions {};
        options.translation.codeIndex = 2;
        options.rewrite = rewriteOf(row);
        auto const selected = selectOf(builder, options);
        for (auto const atomicRow: AtomicRows)
            if (selected->statistics.hitsOf(atomicRow) != 0)
                hits.insert(atomicRow);
        auto created = CompiledInstance::create(validatedOf(builder),
                                                hostConfig(isoline::runtime::ExecutionMode::Production, {}),
                                                {},
                                                rewriteOf(row));
        REQUIRE(created.has_value());
        auto& instance = **created;
        REQUIRE(
            instance
                .call(0, std::array { Value { I32 { .bits = 8 } }, Value { I64 { .bits = InitialWord } } })
                .has_value());
        auto const called = instance.call(2,
                                          std::array { Value { I32 { .bits = row.address } },
                                                       Value { I64 { .bits = row.operand } },
                                                       Value { I64 { .bits = row.replacement } } });
        auto const expected = expectedOf(row);
        if (!expected.result)
        {
            REQUIRE_FALSE(called.has_value());
            auto const* trap = std::get_if<Trap>(&called.error());
            REQUIRE(trap != nullptr);
            CHECK(trap->code == expected.result.error());
        }
        else
        {
            REQUIRE(called.has_value());
            REQUIRE(called->size() == 1);
            CHECK(bitsOf(called->front()) == *expected.result);
        }
        auto const peeked = instance.call(1, std::array { Value { I32 { .bits = 8 } } });
        REQUIRE(peeked.has_value());
        CHECK(bitsOf(peeked->front()) == expected.word);
    }
    for (auto const atomicRow: AtomicRows)
    {
        INFO("row never executed: " << SelectionTable[static_cast<std::size_t>(atomicRow)].name);
        CHECK(hits.contains(atomicRow));
    }
}

TEST_CASE("X86Atomics.storeIsXchg")
{
    // A sequentially consistent store is an xchg (D3), never a plain mov: a mov leaves the store in the store
    // buffer past a later load of another address, which store buffering would then see stale.
    struct Row
    {
        Opcode opcode;
        ValueType value;
        std::string_view form;
        std::string_view plain;
    };
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const i64 = ValueType { isoline::binary::I64 };
    for (auto const& row: { Row { Opcode::I32AtomicStore, i32, "Xchg32MR", "Mov32MR" },
                            Row { Opcode::I64AtomicStore, i64, "Xchg64MR", "Mov64MR" },
                            Row { Opcode::I32AtomicStore16, i32, "Xchg16MR", "Mov16MR" },
                            Row { Opcode::I64AtomicStore8, i64, "Xchg8MR", "Mov8MR" } })
    {
        auto const names =
            selectedNamesOf(sharedModule(FuncType { .params = { i32, row.value }, .results = {} },
                                         code({ localGet(0), localGet(1), atomic(row.opcode) })));
        INFO(joined(names));
        CHECK(std::ranges::contains(names, row.form));
        CHECK_FALSE(std::ranges::contains(names, row.plain));
    }
}

TEST_CASE("X86Atomics.cmpxchg16WrapsExpected")
{
    // i32.atomic.rmw16.cmpxchg_u compares the expected value wrapped to 16 bits (Review Focus 4): the
    // expected value reaches cmpxchg's rax through movzx, which the cmpxchg then reads. (Executed with high
    // bits set by everySelectionRowExecuted's "compare-exchange, equal" cases.)
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const selected =
        selectOf(sharedModule(FuncType { .params = { i32, i32, i32 }, .results = { i32 } },
                              code({ localGet(0),
                                     localGet(1),
                                     localGet(2),
                                     atomic(Opcode::I32AtomicReadModifyWrite16CompareExchangeU) })),
                 threads());
    auto const& function = *selected->function;
    auto const names = namesOf(function);
    INFO(joined(names));
    auto wrap = std::optional<isoline::compiler::machine::VirtualRegister> {};
    auto compared = std::optional<isoline::compiler::machine::VirtualRegister> {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
        {
            auto const& instruction = function.instruction(index);
            auto const operands = function.operands(index);
            auto const virtualOf = [](isoline::compiler::machine::MachineOperand const& operand) {
                return std::get<isoline::compiler::machine::RegisterOperand>(operand).name.virtualRegister();
            };
            if (instruction.opcode == isoline::compiler::x86_64::opcodeOf(Mnemonic::Movzx32R16))
                wrap = virtualOf(operands[0]);
            if (instruction.opcode == isoline::compiler::x86_64::opcodeOf(Mnemonic::Cmpxchg16MR))
                compared = virtualOf(operands[2]);
        }
    REQUIRE(wrap.has_value());
    REQUIRE(compared.has_value());
    CHECK(*wrap == *compared);
}

TEST_CASE("X86Atomics.cmpxchgPinsRax")
{
    // cmpxchg compares with rax and reloads rax: every cmpxchg row's last operand, and the loop's value of
    // what the bytes held, is fixed to rax, read and written, so the allocator places the expected value
    // there and finds the result there.
    auto const rax = isoline::compiler::x86_64::physical(isoline::compiler::x86_64::Gpr::Rax);
    for (auto const& width: AtomicWidthTable)
    {
        INFO(isoline::compiler::x86_64::encodingRow(width.compareExchange).name);
        auto const constraints = isoline::compiler::x86_64::constraintsOf(width.compareExchange);
        REQUIRE(constraints.size() == 3);
        CHECK(constraints[2].fixed == rax.number);
        CHECK(constraints[2].role == isoline::compiler::machine::OperandRole::UseDef);
    }
    auto const loop = isoline::compiler::x86_64::PseudoConstraints<
        isoline::compiler::x86_64::SystemVConvention>::AtomicLoop;
    CHECK(loop[4].fixed == rax.number);
    CHECK(loop[4].role == isoline::compiler::machine::OperandRole::UseDef);
    CHECK(loop[5].role == isoline::compiler::machine::OperandRole::Early);
}

TEST_CASE("X86Atomics.unusedOrUsesLockOr")
{
    // An or whose result no one reads is one lock or in memory; one whose result is read is the cmpxchg loop,
    // which alone returns what the bytes held. So are and and xor, at every width.
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const i64 = ValueType { isoline::binary::I64 };
    struct Row
    {
        Opcode opcode;
        ValueType value;
        std::string_view unused;
        std::string_view compareExchange;
    };
    for (auto const& row: { Row { Opcode::I32AtomicReadModifyWriteOr, i32, "LockOr32MR", "Cmpxchg32MR" },
                            Row { Opcode::I64AtomicReadModifyWriteOr, i64, "LockOr64MR", "Cmpxchg64MR" },
                            Row { Opcode::I32AtomicReadModifyWrite16AndU, i32, "LockAnd16MR", "Cmpxchg16MR" },
                            Row { Opcode::I64AtomicReadModifyWrite8XorU, i64, "LockXor8MR", "Cmpxchg8MR" } })
    {
        auto const type = FuncType { .params = { i32, row.value }, .results = {} };
        auto const unused = selectedNamesOf(
            sharedModule(type, code({ localGet(0), localGet(1), atomic(row.opcode), { 0x1A } })));
        INFO("unused: " << joined(unused));
        CHECK(std::ranges::contains(unused, row.unused));
        CHECK_FALSE(std::ranges::contains(unused, std::string_view { "atomic-loop" }));
        auto const used =
            selectOf(sharedModule(FuncType { .params = { i32, row.value }, .results = { row.value } },
                                  code({ localGet(0), localGet(1), atomic(row.opcode) })),
                     threads());
        auto const usedNames = namesOf(*used->function);
        INFO("used: " << joined(usedNames));
        CHECK(std::ranges::contains(usedNames, std::string_view { "atomic-loop" }));
        CHECK_FALSE(std::ranges::contains(usedNames, row.unused));
        // The loop expands to the operation and lock cmpxchg, back while the bytes changed.
        auto const encoded = isoline::compiler::x86_64::testing::encodedOf(*used);
        auto const traced = namesOf(encoded);
        INFO("encoded: " << joined(traced));
        CHECK(std::ranges::contains(traced, row.compareExchange));
        CHECK(std::ranges::contains(traced, std::string_view { "Jcc.ne" }));
    }
}

TEST_CASE("X86Atomics.atomicPollChargesNoStep")
{
    // The Atomic poll, emitted for a store with a poll observer, charges nothing (PollSiteTable's charge
    // column): it checks the interrupt and leaves the countdown alone, so an observed run takes the steps an
    // unobserved one does. Against the same function compiled without it, it adds one interrupt check and no
    // countdown decrement, nor the borrow's undo.
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const builder = sharedModule(FuncType { .params = { i32 }, .results = { i32 } },
                                      code({ localGet(0), atomic(Opcode::I32AtomicLoad) }));
    auto const encodedNames = [&](isoline::compiler::ObserverPolls observerPolls) {
        auto options = threads();
        options.translation.observerPolls = observerPolls;
        auto const selected = selectOf(builder, options);
        auto const trace = isoline::compiler::x86_64::testing::encodedOf(*selected);
        return namesOf(std::span<isoline::compiler::x86_64::TraceEntry const> { trace });
    };
    auto const observed = encodedNames(isoline::compiler::ObserverPolls::Emitted);
    auto const unobserved = encodedNames(isoline::compiler::ObserverPolls::Omitted);
    INFO("observed: " << joined(observed));
    INFO("unobserved: " << joined(unobserved));
    auto const countOf = [](std::span<std::string_view const> names, std::string_view name) {
        return std::ranges::count(names, name);
    };
    CHECK(countOf(observed, "Cmp8MI") == countOf(unobserved, "Cmp8MI") + 1);
    for (auto const name: std::to_array<std::string_view>({ "Sub64RI8", "Sub64MI8", "Add64RI8", "Add64MI8" }))
    {
        INFO(name);
        CHECK(countOf(observed, name) == countOf(unobserved, name));
    }
}

TEST_CASE("X86Atomics.atomicPollReachesTheObserverChargingNoStep")
{
    // Executed: a loop whose every poll is rewritten into an Atomic one, the loop's back edge in the register
    // form (Pseudo::Poll) and the entry's in the stored form (Pseudo::PollStored). An observed store lends no
    // step, so each poll must still find the slow path, through which the observer sees it; an unobserved one
    // charges none of them, and at a countdown of 0 goes on rather than trapping StepLimitExceeded.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    auto const i32 = ValueType { isoline::binary::I32 };
    auto builder = ModuleBuilder {};
    // (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    builder.type(FuncType { .params = { i32 }, .results = {} })
        .function(
            0, {}, code({ { 0x03, 0x40, 0x20, 0x00, 0x41, 0x01, 0x6B, 0x22, 0x00, 0x0D, 0x00, 0x0B } }));
    auto const module = validatedOf(builder);
    // Every poll rewritten into an Atomic one, or only those of the form Pseudo::Poll takes (the back
    // edge's).
    auto const rewritingPolls = [](std::initializer_list<Operation> polls) {
        return [kinds = std::vector<Operation>(polls)](Function& function) {
            auto rewriter = isoline::compiler::intermediate::Builder { function };
            for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                if (std::ranges::contains(kinds, function.instruction(index).operation))
                    rewriter.replaceImmediates(index,
                                               std::array { static_cast<uint64_t>(
                                                   std::to_underlying(isoline::runtime::PollSite::Atomic)) });
        };
    };
    auto const atomicPolls =
        isoline::execution::testing::IrRewrite { rewritingPolls({ Operation::Poll, Operation::PollStored }) };
    auto const atomicBackEdges =
        isoline::execution::testing::IrRewrite { rewritingPolls({ Operation::Poll }) };
    constexpr auto Iterations = uint32_t { 100 };
    auto const arguments = std::array { Value { I32 { .bits = Iterations } } };
    auto const config = hostConfig(isoline::runtime::ExecutionMode::Production, {});
    // What a run did: whether it returned, and the steps it used.
    struct Run
    {
        bool returned = false;
        uint64_t steps = 0;
    };
    auto const run = [&](isoline::execution::testing::IrRewrite const& rewrite,
                         uint64_t maxSteps,
                         isoline::runtime::testing::PollCounter* observer) {
        auto options = isoline::execution::testing::InstanceOptions { .observer = observer };
        options.limits.maxSteps = maxSteps;
        auto created = CompiledInstance::create(module, config, std::move(options), rewrite);
        REQUIRE(created.has_value());
        auto outcome = Run {};
        outcome.returned = (*created)->call(0, arguments).has_value();
        outcome.steps = (*created)->store().used(isoline::runtime::Limit::Steps);
        return outcome;
    };
    auto const unlimited = std::numeric_limits<uint64_t>::max();

    auto observed = isoline::runtime::testing::PollCounter {};
    REQUIRE(run(atomicPolls, unlimited, &observed).returned);
    // The entry's poll, then one per back edge.
    CHECK(observed.count(isoline::runtime::PollSite::Atomic) == Iterations);
    CHECK(observed.count(isoline::runtime::PollSite::LoopBackEdge) == 0);

    auto const plain = run({}, unlimited, nullptr);
    auto const atomic = run(atomicPolls, unlimited, nullptr);
    REQUIRE(plain.returned);
    REQUIRE(atomic.returned);
    CHECK(atomic.steps + Iterations == plain.steps);
    // A budget of exactly what the entry charges (instantiation takes one too): every back edge's Atomic poll
    // then meets a countdown of 0, and goes on.
    auto const entryOnly = run(atomicBackEdges, unlimited, nullptr);
    REQUIRE(entryOnly.returned);
    REQUIRE(entryOnly.steps >= 1);
    REQUIRE(entryOnly.steps < Iterations);
    auto const exact = run(atomicBackEdges, entryOnly.steps, nullptr);
    CHECK(exact.returned);
    CHECK(exact.steps == entryOnly.steps);
}

TEST_CASE("X86Atomics.sharedCopyIsRepMovsb")
{
    // A shared memory.copy copies by rep movsb inline (D5): memmove's bytes could race another thread's
    // access, the machine's own cannot tear below a byte. Where the destination starts within the source it
    // copies backwards under std, and cld restores the direction flag the ABI wants 0.
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const memoryCopy = Bytes { 0xFC, 0x0A, 0x00, 0x00 };
    auto const selected = selectOf(sharedModule(FuncType { .params = { i32, i32, i32 }, .results = {} },
                                                code({ localGet(0), localGet(1), localGet(2), memoryCopy })),
                                   threads());
    CHECK(selected->statistics.hitsOf(SelectionRowId::SharedCopyMemory) == 1);
    auto const encoding = isoline::compiler::x86_64::testing::encodingOf(*selected);
    auto const names = namesOf(std::span<isoline::compiler::x86_64::TraceEntry const> { encoding.trace });
    INFO(joined(names));
    auto const backwards = std::to_array<std::string_view>({ "Std", "RepMovsb", "Cld" });
    CHECK(isoline::compiler::x86_64::testing::findRun(names, backwards).has_value());
    CHECK(std::ranges::count(names, std::string_view { "RepMovsb" }) == 2);
    CHECK(std::ranges::count(names, std::string_view { "Std" }) == 1);
    // A copy onto itself skips both directions.
    auto const ontoItself = std::to_array<std::string_view>({ "Sub64RR", "Jcc.e", "Cmp64RR", "Jcc.ae" });
    CHECK(isoline::compiler::x86_64::testing::findRun(names, ontoItself).has_value());
    // Its out-of-line path calls the shared helper, never the memmove one: the CopyMemoryTable row's column,
    // which no single-threaded run can tell apart.
    auto calledHelpers = std::vector<int64_t> {};
    for (auto const& entry: encoding.trace)
    {
        if (entry.mnemonic != Mnemonic::Call64M)
            continue;
        auto const decoded =
            isoline::compiler::x86_64::decodeInstruction(std::span { encoding.bytes }.subspan(entry.offset));
        REQUIRE(decoded.has_value());
        auto const* target =
            std::get_if<isoline::compiler::machine::MemoryOperand>(&decoded->explicitOperands().front());
        REQUIRE(target != nullptr);
        calledHelpers.push_back(target->displacement);
    }
    auto const helperAt = [](isoline::compiler::ExecutionStateField field) {
        return static_cast<int64_t>(isoline::compiler::layoutOf(field).offset);
    };
    CHECK(std::ranges::contains(calledHelpers,
                                helperAt(isoline::compiler::ExecutionStateField::SharedCopyStored)));
    CHECK_FALSE(
        std::ranges::contains(calledHelpers, helperAt(isoline::compiler::ExecutionStateField::CopyStored)));

    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    // Executed: an unshared memory's copies rewritten into the shared stub's, a backward one and then a
    // forward one in one call. Had the backward copy left the direction flag set, the forward one would run
    // down from its start and leave other bytes.
    auto const i64 = ValueType { isoline::binary::I64 };
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { i32, i64 }, .results = {} })
        .type(FuncType { .params = { i32 }, .results = { i64 } })
        .type(FuncType { .params = { i32, i32, i32 }, .results = {} })
        .function(0, {}, code({ localGet(0), localGet(1), access(Opcode::I64Store, 0, 0) }))
        .function(1, {}, code({ localGet(0), access(Opcode::I64Load, 0, 0) }))
        .function(2,
                  {},
                  code({ localGet(0),
                         localGet(1),
                         localGet(2),
                         memoryCopy,
                         { 0x41, 16, 0x41, 17 }, // i32.const 16, i32.const 17
                         localGet(2),
                         memoryCopy }))
        .function(2, {}, code({ localGet(0), localGet(1), localGet(2), memoryCopy }))
        .memory(Limits { .min = 2, .max = 2, .addressType = AddressType::I32 });
    auto const rewrite = [](Function& function) {
        auto rewriter = isoline::compiler::intermediate::Builder { function };
        auto const memoryCopyStub =
            static_cast<uint64_t>(std::to_underlying(isoline::compiler::RuntimeStub::MemoryCopy));
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            auto const& instruction = function.instruction(index);
            auto const immediates = function.immediates(instruction.immediates);
            if (instruction.operation != Operation::CallStub || immediates[0] != memoryCopyStub)
                continue;
            auto rewritten = std::vector<uint64_t>(immediates.begin(), immediates.end());
            rewritten[0] = std::to_underlying(isoline::compiler::RuntimeStub::SharedMemoryCopy);
            rewriter.replaceImmediates(index, rewritten);
        }
    };
    auto options = SelectionOptions {};
    options.translation.codeIndex = 2;
    options.rewrite = rewrite;
    CHECK(selectOf(builder, options)->statistics.hitsOf(SelectionRowId::SharedCopyMemory) == 2);
    auto created = CompiledInstance::create(
        validatedOf(builder), hostConfig(isoline::runtime::ExecutionMode::Production, {}), {}, rewrite);
    REQUIRE(created.has_value());
    auto& instance = **created;
    for (auto const& [address, word]:
         { std::pair { 8U, 0x0807'0605'0403'0201ULL }, std::pair { 16U, 0x100F'0E0D'0C0B'0A09ULL } })
        REQUIRE(
            instance.call(0, std::array { Value { I32 { .bits = address } }, Value { I64 { .bits = word } } })
                .has_value());
    // 9 from 8 overlaps the source's end: backwards. 16 from 17 then runs forwards.
    REQUIRE(instance
                .call(2,
                      std::array { Value { I32 { .bits = 9 } },
                                   Value { I32 { .bits = 8 } },
                                   Value { I32 { .bits = 7 } } })
                .has_value());
    auto const peek = [&](uint32_t address) {
        auto const peeked = instance.call(1, std::array { Value { I32 { .bits = address } } });
        REQUIRE(peeked.has_value());
        return bitsOf(peeked->front());
    };
    CHECK(peek(8) == 0x0706'0504'0302'0101ULL);
    CHECK(peek(16) == 0x1010'0F0E'0D0C'0B0AULL);

    // Out of line, through the SharedMemoryCopy helper: a copy past one granule, and one out of bounds.
    auto const copy = [&](uint32_t destination, uint32_t source, uint32_t count) {
        return instance.call(3,
                             std::array { Value { I32 { .bits = destination } },
                                          Value { I32 { .bits = source } },
                                          Value { I32 { .bits = count } } });
    };
    constexpr auto Marker = uint64_t { 0x1122'3344'5566'7788 };
    constexpr auto Long = uint32_t { 70'000 };
    static_assert(Long > isoline::runtime::BulkPollBytes, "more than the inline path's one granule");
    REQUIRE(instance.call(0, std::array { Value { I32 { .bits = Long } }, Value { I64 { .bits = Marker } } })
                .has_value());
    REQUIRE(copy(0, 100, Long).has_value());
    CHECK(peek(Long - 100) == Marker);
    auto const outOfBounds = copy(0, (2 * 65536) - 4, 8);
    REQUIRE_FALSE(outOfBounds.has_value());
    auto const* trap = std::get_if<Trap>(&outOfBounds.error());
    REQUIRE(trap != nullptr);
    CHECK(trap->code == TrapCode::OutOfBoundsMemoryAccess);
}
