// SPDX-License-Identifier: Apache-2.0
// x86-64's atomics of a shared memory (the threads proposal, D3): their encoding rows read back by llvm-mc's
// cached agreement, their selection rows' shapes, and every row executed. Compiled code refuses threads until
// every target selects them (CompilerFeatureTable's Threads row), so the executed rows are reached by
// rewriting a plain module's IR into the atomic operations before selection (IrRewrite): on x86-64 an atomic
// of an unshared memory runs as it does on a shared one, one agent observing it.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <fstream>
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
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/EncodingSamples.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/execution/testing/AtomicCases.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/LoopCases.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/Validator.hpp>

using isoline::Feature;
using isoline::binary::AddressType;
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
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Operation;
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
using isoline::execution::testing::atomics::bitsOf;
using isoline::execution::testing::atomics::carrierModule;
using isoline::execution::testing::atomics::executedCases;
using isoline::execution::testing::atomics::rewriteOf;
using isoline::execution::testing::atomics::runExecutedCase;
using isoline::execution::testing::atomics::validatedOf;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// Every encoding row the atomics added: what llvm-mc's agreement must hold.
constexpr auto AtomicMnemonics = std::to_array<Mnemonic>({
    Mnemonic::Xadd64MR,
    Mnemonic::Xadd32MR,
    Mnemonic::Xadd16MR,
    Mnemonic::Xadd8MR,
    Mnemonic::Cmpxchg64MR,
    Mnemonic::Cmpxchg32MR,
    Mnemonic::Cmpxchg16MR,
    Mnemonic::Cmpxchg8MR,
    Mnemonic::Xchg64MR,
    Mnemonic::Xchg32MR,
    Mnemonic::Xchg16MR,
    Mnemonic::Xchg8MR,
    Mnemonic::LockAnd64MR,
    Mnemonic::LockAnd32MR,
    Mnemonic::LockAnd16MR,
    Mnemonic::LockAnd8MR,
    Mnemonic::LockOr64MR,
    Mnemonic::LockOr32MR,
    Mnemonic::LockOr16MR,
    Mnemonic::LockOr8MR,
    Mnemonic::LockXor64MR,
    Mnemonic::LockXor32MR,
    Mnemonic::LockXor16MR,
    Mnemonic::LockXor8MR,
    Mnemonic::LockAdd64MR,
    Mnemonic::LockAdd32MR,
    Mnemonic::LockAdd16MR,
    Mnemonic::LockAdd8MR,
    Mnemonic::LockSub64MR,
    Mnemonic::LockSub32MR,
    Mnemonic::LockSub16MR,
    Mnemonic::LockSub8MR,
    Mnemonic::LockAdd64MI8,
    Mnemonic::LockAdd32MI8,
    Mnemonic::LockAdd16MI8,
    Mnemonic::LockAdd8MI,
    Mnemonic::LockSub64MI8,
    Mnemonic::LockSub32MI8,
    Mnemonic::LockSub16MI8,
    Mnemonic::LockSub8MI,
    Mnemonic::LockAnd64MI8,
    Mnemonic::LockAnd32MI8,
    Mnemonic::LockAnd16MI8,
    Mnemonic::LockAnd8MI,
    Mnemonic::LockOr64MI8,
    Mnemonic::LockOr32MI8,
    Mnemonic::LockOr16MI8,
    Mnemonic::LockOr8MI,
    Mnemonic::LockXor64MI8,
    Mnemonic::LockXor32MI8,
    Mnemonic::LockXor16MI8,
    Mnemonic::LockXor8MI,
    Mnemonic::Mfence,
    Mnemonic::RepMovsb,
    // An unshared memory's read-modify-write in memory, without lock (the forms the integer ALU lacked).
    Mnemonic::Add16MR,
    Mnemonic::Add8MR,
    Mnemonic::Add16MI8,
    Mnemonic::Add8MI,
    Mnemonic::Sub16MR,
    Mnemonic::Sub8MR,
    Mnemonic::Sub16MI8,
    Mnemonic::Sub8MI,
    Mnemonic::And64MR,
    Mnemonic::And32MR,
    Mnemonic::And16MR,
    Mnemonic::And8MR,
    Mnemonic::And64MI8,
    Mnemonic::And32MI8,
    Mnemonic::And16MI8,
    Mnemonic::And8MI,
    Mnemonic::Or64MR,
    Mnemonic::Or32MR,
    Mnemonic::Or16MR,
    Mnemonic::Or8MR,
    Mnemonic::Or64MI8,
    Mnemonic::Or32MI8,
    Mnemonic::Or16MI8,
    Mnemonic::Or8MI,
    Mnemonic::Xor64MR,
    Mnemonic::Xor32MR,
    Mnemonic::Xor16MR,
    Mnemonic::Xor8MR,
    Mnemonic::Xor64MI8,
    Mnemonic::Xor32MI8,
    Mnemonic::Xor16MI8,
    Mnemonic::Xor8MI,
});

/// Every selection row the atomics added.
constexpr auto AtomicRows = std::to_array<SelectionRowId>({
    SelectionRowId::CheckAlignment,
    SelectionRowId::AtomicLoad,
    SelectionRowId::AtomicStore,
    SelectionRowId::AtomicUnusedReadModifyWriteImmediate,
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
ModuleBuilder sharedModule(FuncType const& type, Bytes body)
{
    auto builder = isoline::compiler::translation::testing::oneFunction(type, {}, std::move(body));
    builder.memory(sharedMemory());
    return builder;
}

/// A module of an unshared memory and one function of @p type and @p body.
ModuleBuilder unsharedModule(FuncType const& type, Bytes body)
{
    auto builder = isoline::compiler::translation::testing::oneFunction(type, {}, std::move(body));
    auto memory = sharedMemory();
    memory.sharing = Sharing::Unshared;
    builder.memory(memory);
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
        auto const builder = carrierModule(row.carried);
        auto options = SelectionOptions {};
        options.translation.codeIndex = 2;
        options.rewrite = rewriteOf(row);
        auto const selected = selectOf(builder, options);
        for (auto const atomicRow: AtomicRows)
            if (selected->statistics.hitsOf(atomicRow) != 0)
                hits.insert(atomicRow);
        runExecutedCase(row, hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    }
    // The cases' operands are parameters: a constant's row runs in unusedConstantOperandsExecuted, which
    // compiles the same operations of constants from WebAssembly (and Selector.everyRowIsExercised selects
    // it).
    for (auto const atomicRow: AtomicRows)
    {
        if (atomicRow == SelectionRowId::AtomicUnusedReadModifyWriteImmediate)
            continue;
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

TEST_CASE("X86Atomics.constantAddressShape")
{
    // The passes fold a constant address's alignment check (FoldConstants): aligned, no test is left and the
    // access at address 0 takes the memory's base as its operand, [base], with no lea; misaligned, the
    // function is a trap, with neither a test nor the access. A dynamic index keeps its test.
    struct Row
    {
        std::string_view name;
        std::optional<int32_t> address; ///< The constant address; none for the parameter.
        bool hasTest;                   ///< Whether a test of the address's low bits is selected.
        bool hasAccess;                 ///< Whether the lock xadd is.
    };
    auto const i32 = ValueType { isoline::binary::I32 };
    for (auto const& row: { Row { "constant, aligned", 0, false, true },
                            Row { "constant, misaligned", 6, false, false },
                            Row { "dynamic", std::nullopt, true, true } })
    {
        INFO(row.name);
        auto const index = row.address ? isoline::binary::testing::i32Const(*row.address) : localGet(0);
        auto const builder = sharedModule(FuncType { .params = { i32 }, .results = { i32 } },
                                          code({ index,
                                                 isoline::binary::testing::i32Const(1),
                                                 atomic(Opcode::I32AtomicReadModifyWriteAdd) }));
        auto options = threads();
        options.optimization = isoline::compiler::x86_64::testing::Optimization::Passes;
        auto const names = namesOf(*selectOf(builder, options)->function);
        INFO(joined(names));
        CHECK(std::ranges::contains(names, std::string_view { "Test32RI" }) == row.hasTest);
        CHECK(std::ranges::contains(names, std::string_view { "Xadd32MR" }) == row.hasAccess);
        // A dynamic index's check computes its address; a constant one's is the base itself.
        if (row.address)
            CHECK_FALSE(std::ranges::contains(names, std::string_view { "Lea64RM" }));
    }
}

TEST_CASE("X86Atomics.constantAddressesExecuted")
{
    // Atomics of a constant address compiled with the passes, which fold the alignment check, and run: the
    // aligned ones access their bytes, the misaligned ones trap UnalignedAtomic (AtomicCases.hpp).
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    for (auto const& row: isoline::execution::testing::atomics::constantAddressCases())
        isoline::execution::testing::atomics::runConstantAddressCase(
            row,
            hostConfig(isoline::runtime::ExecutionMode::Production, {}),
            isoline::execution::testing::atomics::Execution::Runs);
}

TEST_CASE("X86Atomics.cmpxchg16WrapsExpected")
{
    // i32.atomic.rmw16.cmpxchg_u compares the expected value wrapped to 16 bits (Review Focus 4): the
    // expected value reaches cmpxchg's rax through movzx into rax, which the cmpxchg then reads. (Executed
    // with high bits set by everySelectionRowExecuted's "compare-exchange, equal" cases.)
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
    // The movzx writes rax itself, and the cmpxchg right after it reads and writes it: no copy between.
    auto const rax = isoline::compiler::x86_64::physical(isoline::compiler::x86_64::Gpr::Rax);
    auto const registerOf = [](isoline::compiler::machine::MachineOperand const& operand) {
        return std::get<isoline::compiler::machine::RegisterOperand>(operand);
    };
    auto previous = std::optional<uint32_t> {};
    auto isChecked = false;
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
        {
            if (function.instruction(index).opcode
                == isoline::compiler::x86_64::opcodeOf(Mnemonic::Cmpxchg16MR))
            {
                REQUIRE(previous.has_value());
                REQUIRE(function.instruction(*previous).opcode
                        == isoline::compiler::x86_64::opcodeOf(Mnemonic::Movzx32R16));
                auto const wrap = registerOf(function.operands(*previous)[0]);
                CHECK(wrap.name.physicalRegister() == rax);
                CHECK(wrap.role == isoline::compiler::machine::OperandRole::Def);
                auto const compared = registerOf(function.operands(index)[2]);
                CHECK(compared.name.physicalRegister() == rax);
                CHECK(compared.role == isoline::compiler::machine::OperandRole::UseDef);
                isChecked = true;
            }
            previous = index;
        }
    CHECK(isChecked);
    // Allocated: the movzx into rax, the cmpxchg, at most one move of the result out (none where the result
    // stays in rax); no copy into rax.
    auto const encoded = namesOf(isoline::compiler::x86_64::testing::encodedOf(*selected));
    INFO(joined(encoded));
    auto const at = std::ranges::find(encoded, std::string_view { "Cmpxchg16MR" });
    REQUIRE(at != encoded.end());
    REQUIRE(at != encoded.begin());
    REQUIRE(std::next(at) != encoded.end());
    CHECK(*std::prev(at) == "Movzx32R16");
    CHECK(*std::next(at) != "Mov32RR");
    if (*std::next(at) == "Mov64RR")
        CHECK((std::next(at, 2) == encoded.end() || *std::next(at, 2) != "Mov64RR"));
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
    auto const loop =
        isoline::compiler::x86_64::PseudoConstraints<isoline::compiler::x86_64::SystemVConvention>::Table
            [std::to_underlying(isoline::compiler::x86_64::Pseudo::AtomicLoop)];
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

TEST_CASE("X86Atomics.unusedResultsLockInMemory")
{
    // A read-modify-write whose result no one reads is one locked instruction in memory: an add or a sub too,
    // which need no xadd's register copy (nor a sub its neg); of an imm8 where its operand is a constant that
    // sign-extends from one at the width, so that no register holds it. A read result keeps lock xadd.
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const i64 = ValueType { isoline::binary::I64 };
    struct Row
    {
        Opcode opcode;
        ValueType value;
        std::optional<int64_t> constant; ///< The operand's constant; none for a parameter.
        std::string_view form;
    };
    auto const constOf = [](ValueType type, int64_t value) {
        return type == ValueType { isoline::binary::I32 }
                   ? isoline::binary::testing::i32Const(static_cast<int32_t>(value))
                   : isoline::binary::testing::i64Const(value);
    };
    for (auto const& row: {
             Row { Opcode::I32AtomicReadModifyWriteAdd, i32, std::nullopt, "LockAdd32MR" },
             Row { Opcode::I64AtomicReadModifyWriteSub, i64, std::nullopt, "LockSub64MR" },
             Row { Opcode::I32AtomicReadModifyWrite8AddU, i32, std::nullopt, "LockAdd8MR" },
             Row { Opcode::I32AtomicReadModifyWrite16SubU, i32, std::nullopt, "LockSub16MR" },
             Row { Opcode::I32AtomicReadModifyWriteAdd, i32, 1, "LockAdd32MI8" },
             Row { Opcode::I32AtomicReadModifyWriteAdd, i32, -128, "LockAdd32MI8" },
             Row { Opcode::I32AtomicReadModifyWriteAdd, i32, 128, "LockAdd32MR" },
             Row { Opcode::I64AtomicReadModifyWriteSub, i64, 127, "LockSub64MI8" },
             Row { Opcode::I64AtomicReadModifyWriteOr, i64, -1, "LockOr64MI8" },
             Row { Opcode::I64AtomicReadModifyWrite32AndU, i64, 0xFFFF'FF80, "LockAnd32MI8" },
             Row { Opcode::I32AtomicReadModifyWrite16XorU, i32, 0xFF80, "LockXor16MI8" },
             Row { Opcode::I32AtomicReadModifyWrite16XorU, i32, 0x80, "LockXor16MR" },
             Row { Opcode::I32AtomicReadModifyWrite8AddU, i32, 255, "LockAdd8MI" },
         })
    {
        CAPTURE(row.form, row.constant.value_or(0));
        auto const params =
            row.constant ? std::vector<ValueType> { i32 } : std::vector<ValueType> { i32, row.value };
        auto const operand = row.constant ? constOf(row.value, *row.constant) : localGet(1);
        auto const selected =
            selectOf(sharedModule(FuncType { .params = params, .results = {} },
                                  code({ localGet(0), operand, atomic(row.opcode), { 0x1A } })),
                     threads());
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::contains(names, row.form));
        for (auto const absent:
             { "Xadd32MR", "Xadd64MR", "Xadd16MR", "Xadd8MR", "Neg32R", "Neg64R", "atomic-loop" })
            CHECK_FALSE(std::ranges::contains(names, std::string_view { absent }));
        if (row.form.contains("MI"))
        {
            // The constant folded into the instruction: nothing materializes it.
            CHECK(selected->statistics.hitsOf(SelectionRowId::AtomicUnusedReadModifyWriteImmediate) == 1);
            CHECK(selected->statistics.hitsOf(SelectionRowId::I32Const) == 0);
            CHECK(selected->statistics.hitsOf(SelectionRowId::I64Const) == 0);
        }
    }
    // A read result keeps lock xadd, its constant in a register.
    auto const used = selectOf(sharedModule(FuncType { .params = { i32 }, .results = { i32 } },
                                            code({ localGet(0),
                                                   isoline::binary::testing::i32Const(1),
                                                   atomic(Opcode::I32AtomicReadModifyWriteAdd) })),
                               threads());
    auto const usedNames = namesOf(*used->function);
    INFO(joined(usedNames));
    CHECK(std::ranges::contains(usedNames, std::string_view { "Xadd32MR" }));
    CHECK_FALSE(std::ranges::contains(usedNames, std::string_view { "LockAdd32MI8" }));
}

TEST_CASE("X86Atomics.unsharedReadModifyWritesFoldInMemory")
{
    // An unshared memory's read-modify-write, translated to a load, an operation and a store of one address,
    // is one plain instruction in memory, without lock: of a register, or of an imm8 where the operand is a
    // constant that sign-extends from one at the width. A read result, or a load or a write between, keeps
    // the three.
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const i64 = ValueType { isoline::binary::I64 };
    auto const constOf = [](ValueType type, int64_t value) {
        return type == ValueType { isoline::binary::I32 }
                   ? isoline::binary::testing::i32Const(static_cast<int32_t>(value))
                   : isoline::binary::testing::i64Const(value);
    };
    struct Row
    {
        Opcode opcode;
        ValueType value;
        std::optional<int64_t> constant; ///< The operand's constant; none for a parameter.
        std::string_view form;
    };
    for (auto const& row: {
             Row { Opcode::I32AtomicReadModifyWriteAdd, i32, std::nullopt, "Add32MR" },
             Row { Opcode::I64AtomicReadModifyWriteSub, i64, std::nullopt, "Sub64MR" },
             Row { Opcode::I32AtomicReadModifyWrite8AddU, i32, std::nullopt, "Add8MR" },
             Row { Opcode::I32AtomicReadModifyWrite16SubU, i32, std::nullopt, "Sub16MR" },
             Row { Opcode::I64AtomicReadModifyWrite32AndU, i64, std::nullopt, "And32MR" },
             Row { Opcode::I64AtomicReadModifyWriteOr, i64, std::nullopt, "Or64MR" },
             Row { Opcode::I32AtomicReadModifyWriteXor, i32, std::nullopt, "Xor32MR" },
             Row { Opcode::I32AtomicReadModifyWriteAdd, i32, 1, "Add32MI8" },
             Row { Opcode::I32AtomicReadModifyWriteAdd, i32, -128, "Add32MI8" },
             Row { Opcode::I32AtomicReadModifyWriteAdd, i32, 128, "Add32MR" },
             Row { Opcode::I64AtomicReadModifyWriteSub, i64, 127, "Sub64MI8" },
             Row { Opcode::I64AtomicReadModifyWriteOr, i64, -1, "Or64MI8" },
             Row { Opcode::I64AtomicReadModifyWrite32AndU, i64, 0xFFFF'FF80, "And32MI8" },
             Row { Opcode::I32AtomicReadModifyWrite16XorU, i32, 0xFF80, "Xor16MI8" },
             Row { Opcode::I32AtomicReadModifyWrite16XorU, i32, 0x80, "Xor16MR" },
             Row { Opcode::I32AtomicReadModifyWrite8AddU, i32, 255, "Add8MI" },
         })
    {
        CAPTURE(row.form, row.constant.value_or(0));
        auto const params =
            row.constant ? std::vector<ValueType> { i32 } : std::vector<ValueType> { i32, row.value };
        auto const operand = row.constant ? constOf(row.value, *row.constant) : localGet(1);
        auto const selected =
            selectOf(unsharedModule(FuncType { .params = params, .results = {} },
                                    code({ localGet(0), operand, atomic(row.opcode), { 0x1A } })),
                     threads());
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::contains(names, row.form));
        CHECK(selected->statistics.hitsOf(SelectionRowId::Store) == 0);
        CHECK(selected->statistics.hitsOf(SelectionRowId::Load) == 0);
        CHECK_FALSE(
            std::ranges::any_of(names, [](std::string_view name) { return name.starts_with("Lock"); }));
        if (row.form.contains("MI"))
        {
            // The constant folded into the instruction: nothing materializes it.
            CHECK(selected->statistics.hitsOf(SelectionRowId::StoreReadModifyWriteImmediate) == 1);
            CHECK(selected->statistics.hitsOf(SelectionRowId::I32Const) == 0);
            CHECK(selected->statistics.hitsOf(SelectionRowId::I64Const) == 0);
        }
        else
            CHECK(selected->statistics.hitsOf(SelectionRowId::StoreReadModifyWrite) == 1);
    }
    // What keeps the load, the operation and the store apart.
    auto const kept = [&](std::string_view name, FuncType const& type, Bytes body) {
        CAPTURE(name);
        auto const selected = selectOf(unsharedModule(type, std::move(body)), threads());
        INFO(joined(namesOf(*selected->function)));
        CHECK(selected->statistics.hitsOf(SelectionRowId::StoreReadModifyWrite) == 0);
        CHECK(selected->statistics.hitsOf(SelectionRowId::StoreReadModifyWriteImmediate) == 0);
    };
    // A read result: the load has a second use.
    kept("a read result",
         FuncType { .params = { i32 }, .results = { i32 } },
         code({ localGet(0),
                isoline::binary::testing::i32Const(1),
                atomic(Opcode::I32AtomicReadModifyWriteAdd) }));
    // Plain WebAssembly's loads and stores, the store given the load's address as one would be once their
    // checks merge: m[p] += 1 folds as the unshared atomic does; a store to another address, a load of
    // another width, or a store between the load and the store keep the three apart.
    using isoline::compiler::translation::testing::access;
    auto const sharedAddress = [](isoline::compiler::intermediate::Function& function) {
        auto load = std::optional<uint32_t> {};
        auto store = std::optional<uint32_t> {};
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const index:
                 function.block(isoline::compiler::intermediate::BlockId { block }).instructions)
            {
                auto const operation = function.instruction(index).operation;
                if (operation == isoline::compiler::intermediate::Operation::Load && !load)
                    load = index;
                if (operation == isoline::compiler::intermediate::Operation::Store)
                    store = index;
            }
        REQUIRE(load.has_value());
        REQUIRE(store.has_value());
        function.operands(function.instruction(*store).operands)[0] =
            function.operands(function.instruction(*load).operands)[0];
    };
    enum class Address : uint8_t
    {
        Own,    ///< The store's own check.
        Loaded, ///< The load's.
    };
    auto const plain = [&](std::string_view name, Address address, Bytes body) {
        CAPTURE(name);
        auto options = threads();
        if (address == Address::Loaded)
            options.rewrite = sharedAddress;
        auto const selected = selectOf(
            unsharedModule(FuncType { .params = { i32, i32 }, .results = {} }, std::move(body)), options);
        INFO(joined(namesOf(*selected->function)));
        return selected->statistics.hitsOf(SelectionRowId::StoreReadModifyWriteImmediate);
    };
    auto const one = isoline::binary::testing::i32Const(1);
    auto const add = Bytes { 0x6A };
    CHECK(plain("m[p] += 1",
                Address::Loaded,
                code({ localGet(0),
                       localGet(0),
                       access(Opcode::I32Load, 0, 0),
                       one,
                       add,
                       access(Opcode::I32Store, 0, 0) }))
          == 1);
    CHECK(plain("another address",
                Address::Own,
                code({ localGet(0),
                       localGet(0),
                       access(Opcode::I32Load, 0, 0),
                       one,
                       add,
                       access(Opcode::I32Store, 0, 4) }))
          == 0);
    CHECK(plain("another width",
                Address::Loaded,
                code({ localGet(0),
                       localGet(0),
                       access(Opcode::I32Load8U, 0, 0),
                       one,
                       add,
                       access(Opcode::I32Store, 0, 0) }))
          == 0);
    // An if of an empty body: what follows it is another block's.
    auto const nextBlock = code({ localGet(1), { 0x04, 0x40, 0x0B } });
    CHECK(plain("an operation in the block before",
                Address::Loaded,
                code({ localGet(0),
                       localGet(0),
                       access(Opcode::I32Load, 0, 0),
                       one,
                       add,
                       nextBlock,
                       access(Opcode::I32Store, 0, 0) }))
          == 0);
    CHECK(plain("a load in the block before",
                Address::Loaded,
                code({ localGet(0),
                       localGet(0),
                       access(Opcode::I32Load, 0, 0),
                       nextBlock,
                       one,
                       add,
                       access(Opcode::I32Store, 0, 0) }))
          == 0);
    CHECK(plain("an operation of a parameter",
                Address::Own,
                code({ localGet(0), localGet(1), one, add, access(Opcode::I32Store, 0, 0) }))
          == 0);
    CHECK(plain("a store between",
                Address::Loaded,
                code({ localGet(0),
                       localGet(0),
                       access(Opcode::I32Load, 0, 0),
                       localGet(1),
                       one,
                       access(Opcode::I32Store, 0, 0),
                       one,
                       add,
                       access(Opcode::I32Store, 0, 0) }))
          == 0);
    // An exchange has no operation; a compare-exchange a select.
    kept("an exchange",
         FuncType { .params = { i32, i32 }, .results = {} },
         code({ localGet(0), localGet(1), atomic(Opcode::I32AtomicReadModifyWriteExchange), { 0x1A } }));
}

TEST_CASE("X86Atomics.inMemoryImmediateOf")
{
    // The imm8 a constant stands as at each width: the byte itself for a byte; for a wider access the value
    // wrapped to the width, only where it sign-extends from a byte.
    using isoline::compiler::x86_64::inMemoryImmediateOf;
    struct Row
    {
        uint64_t value;
        uint64_t size;
        std::optional<int64_t> imm8;
    };
    for (auto const& row: std::to_array<Row>({
             { 0x80, 1, -128 },
             { 0x12C, 1, 0x2C },
             { 0xFFFF'FFFF'FFFF'FFFF, 1, -1 },
             { 0x7F, 2, 127 },
             { 0x80, 2, std::nullopt },
             { 0xFF80, 2, -128 },
             { 0x1'FF80, 2, -128 },
             { 0xFF7F, 2, std::nullopt },
             { 0xFFFF'FFFF, 4, -1 },
             { 0x8000'0000, 4, std::nullopt },
             { 0xFFFF'FFFF'0000'0001, 4, 1 },
             { 0xFFFF'FFFF, 8, std::nullopt },
             { 0xFFFF'FFFF'FFFF'FF80, 8, -128 },
             { 0x7F, 8, 127 },
         }))
    {
        CAPTURE(row.value, row.size);
        CHECK(inMemoryImmediateOf(row.value, row.size) == row.imm8);
    }
}

TEST_CASE("X86Atomics.unusedConstantOperandsExecuted")
{
    // A read-modify-write of a constant, its result dropped, at every width and operation, compiled with the
    // passes and run: the word holds what a register operand would have left (AtomicCases.hpp).
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    for (auto const& row: isoline::execution::testing::atomics::constantOperandCases())
        isoline::execution::testing::atomics::runConstantOperandCase(
            row,
            hostConfig(isoline::runtime::ExecutionMode::Production, {}),
            isoline::execution::testing::atomics::Execution::Runs);
}

TEST_CASE("X86Atomics.loopsExecuted")
{
    // Loops whose shape the code generator changes (latches before their headers, a counter's branch on its
    // own flags, hoisted constants within the register budget, an unshared memory's read-modify-writes),
    // compiled with the passes and run: each returns what it computes (LoopCases.hpp).
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    for (auto const& row: isoline::execution::testing::loops::loopCases())
        isoline::execution::testing::loops::runLoopCase(
            row,
            hostConfig(isoline::runtime::ExecutionMode::Production, {}),
            isoline::execution::testing::atomics::Execution::Runs);
}

TEST_CASE("X86Atomics.loopCountersBranchOnTheirOwnFlags")
{
    // A counter's sub (or add) sets ZF by its result, so the branch on it that follows needs no test of its
    // own (ConditionFlags::ZeroOfCondition): no test r32, r32 right after an add, sub, and, or or xor of the
    // same register. The loop's back edge is its jcc, the latch before the header
    // (machine::latchesBeforeHeaders()): no jmp jumps back within the body but the latches a case keeps
    // (LoopCase::backwardJumps). Every loop case, compiled for x86-64 on any host.
    auto const config = isoline::execution::testing::configFor(
        isoline::compiler::machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
    for (auto const& row: isoline::execution::testing::loops::loopCases())
    {
        CAPTURE(row.name);
        auto const compiled = isoline::execution::testing::compileModule(
            *isoline::execution::testing::moduleOf(row.module), config);
        REQUIRE(compiled.has_value());
        auto const& compiledCode = (*compiled)->compiled();
        auto const code = std::as_bytes(std::span { compiledCode.code });
        auto offset = uint64_t { compiledCode.functionOffsets.front() };
        auto previous = std::string {};
        auto redundantTests = 0;
        auto backwardJumps = uint32_t { 0 };
        while (offset < code.size())
        {
            auto const instruction = isoline::compiler::x86_64::disassembleAt(code, offset);
            REQUIRE(instruction.has_value());
            auto const& text = instruction->text;
            if (text == "ret")
                break;
            if (text.starts_with("test ") && !previous.empty())
            {
                // test esi, esi after sub esi, 1: the register both name. A test of the register against an
                // immediate (test esi, 1: an and with a constant, folded) asks something else.
                auto const tested = text.substr(5, text.find(',') - 5);
                auto const testsItself = text.substr(text.find(',') + 2) == tested;
                for (auto const mnemonic: { "add ", "sub ", "and ", "or ", "xor " })
                    if (testsItself && previous.starts_with(mnemonic)
                        && previous.substr(std::string_view { mnemonic }.size()).starts_with(tested + ","))
                        ++redundantTests;
            }
            if (text.starts_with("jmp ") && instruction->target && *instruction->target < offset)
                ++backwardJumps;
            previous = text;
            offset += instruction->length;
        }
        CHECK(redundantTests == 0);
        CHECK(backwardJumps == row.backwardJumps);
    }
}

TEST_CASE("X86Atomics.backEdgePollsLoadTheFlagOnce")
{
    // A loop's back-edge poll loads the step word at an address a register holds
    // (Operation::InterruptFlagAddress): mov rax, qword ptr [reg] and a
    // sub of it, once per poll. A loop that calls nothing
    // leaves the address with its constants (HoistLoopConstants), so no mov from the execution state's flag
    // field ([r15], its first) stays between its header and its back edge; a loop around a call hoists
    // nothing, and loads it where it polls. In Production code that call covers the back edge, which tests no
    // flag at all (#42 item 1).
    static_assert(isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::InterruptFlag).offset
                  == 0);
    using isoline::runtime::ExecutionMode;
    struct Row
    {
        std::string_view name;
        ExecutionMode mode;       ///< The compile's mode.
        std::size_t addressLoads; ///< mov reg, qword ptr [r15] within the loop.
        std::size_t wordLoads;    ///< mov rax, qword ptr [reg], then sub countdown, rax, within the loop.
    };
    auto const cases = isoline::execution::testing::loops::loopCases();
    for (auto const& row:
         std::to_array<Row>({ { "counting down", ExecutionMode::Production, 0, 1 },
                              { "a window of atomic words", ExecutionMode::Production, 0, 1 },
                              { "a loop around a call", ExecutionMode::Deterministic, 1, 1 },
                              { "a loop around a call", ExecutionMode::Production, 0, 0 } }))
    {
        CAPTURE(row.name, row.mode);
        auto const config = isoline::execution::testing::configFor(
            isoline::compiler::machine::Architecture::X64, row.mode, {});
        auto const found =
            std::ranges::find(cases, row.name, &isoline::execution::testing::loops::LoopCase::name);
        REQUIRE(found != cases.end());
        auto const compiled = isoline::execution::testing::compileModule(
            *isoline::execution::testing::moduleOf(found->module), config);
        REQUIRE(compiled.has_value());
        auto const& compiledCode = (*compiled)->compiled();
        auto const code = std::as_bytes(std::span { compiledCode.code });
        auto offset = uint64_t { compiledCode.functionOffsets.front() };
        // Each instruction up to the ret, and the loop: from the target of the one backward jcc to it.
        auto texts = std::vector<std::pair<uint64_t, std::string>> {};
        auto loop = std::optional<std::pair<uint64_t, uint64_t>> {};
        while (offset < code.size())
        {
            auto const instruction = isoline::compiler::x86_64::disassembleAt(code, offset);
            REQUIRE(instruction.has_value());
            if (instruction->text == "ret")
                break;
            if (instruction->text.starts_with("j") && !instruction->text.starts_with("jmp ")
                && instruction->target && *instruction->target < offset)
                loop = std::pair { *instruction->target, offset };
            texts.emplace_back(offset, instruction->text);
            offset += instruction->length;
        }
        REQUIRE(loop.has_value());
        auto listing = std::string {};
        auto addressLoads = std::size_t { 0 };
        auto wordLoads = std::size_t { 0 };
        auto previous = std::string_view {};
        for (auto const& [at, text]: texts)
        {
            if (at < loop->first || at > loop->second)
                continue;
            listing += text + "; ";
            if (text.starts_with("mov ") && text.ends_with("qword ptr [r15]"))
                ++addressLoads;
            if (previous.starts_with("mov rax, qword ptr [") && text.starts_with("sub ")
                && text.ends_with(", rax"))
                ++wordLoads;
            previous = text;
        }
        INFO(listing);
        CHECK(addressLoads == row.addressLoads);
        CHECK(wordLoads == row.wordLoads);
    }
}

TEST_CASE("X86Atomics.atomicPollChargesNoStep")
{
    // The Atomic poll, emitted for a store with a poll observer, charges nothing (PollSiteTable's charge
    // column): it checks the interrupt and leaves the countdown alone, so an observed run takes the steps an
    // unobserved one does. Against the same function compiled without it, it adds one comparison of the
    // countdown with the step word (cmp, jbe) and no subtraction, nor its undo.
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
    CHECK(countOf(observed, "Jcc.be") == countOf(unobserved, "Jcc.be") + 1);
    CHECK(countOf(observed, "Cmp64RR") == countOf(unobserved, "Cmp64RR") + 1);
    for (auto const name: std::to_array<std::string_view>(
             { "Sub64RI8", "Sub64MI8", "Sub64RR", "Add64RI8", "Add64MI8", "Add64RR", "Cmp8MI" }))
    {
        INFO(name);
        CHECK(countOf(observed, name) == countOf(unobserved, name));
    }
}

TEST_CASE("X86Atomics.backwardSharedCopyPassesTheHostsArguments")
{
    // rep movsb's (rdi, rsi, rcx) moved into the host's (destination, source, count) before the backward
    // kernel's call: System V's are rdi and rsi already, Win64's rcx is the count's own register, moved
    // first.
    using isoline::compiler::x86_64::Gpr;
    using Move = std::pair<Gpr, Gpr>; // (to, from)
    struct Row
    {
        isoline::compiler::machine::OperatingSystemAbi abi;
        std::vector<Move> moves;
    };
    auto const rows = std::to_array<Row>({
        { .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV,
          .moves = { { Gpr::Rdx, Gpr::Rcx } } },
        { .abi = isoline::compiler::machine::OperatingSystemAbi::Windows,
          .moves = { { Gpr::R8, Gpr::Rcx }, { Gpr::Rcx, Gpr::Rdi }, { Gpr::Rdx, Gpr::Rsi } } },
    });
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const memoryCopy = Bytes { 0xFC, 0x0A, 0x00, 0x00 };
    auto const kernelAt = static_cast<int64_t>(
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::SharedCopyBytes).offset);
    for (auto const& row: rows)
    {
        CAPTURE(std::to_underlying(row.abi));
        auto options = threads();
        options.abi = row.abi;
        auto const selected =
            selectOf(sharedModule(FuncType { .params = { i32, i32, i32 }, .results = {} },
                                  code({ localGet(0), localGet(1), localGet(2), memoryCopy })),
                     options);
        auto const encoding = isoline::compiler::x86_64::testing::encodingOf(*selected);
        auto const decodedAt = [&](std::size_t index) {
            auto decoded = isoline::compiler::x86_64::decodeInstruction(
                std::span { encoding.bytes }.subspan(encoding.trace[index].offset));
            REQUIRE(decoded.has_value());
            return *decoded;
        };
        auto const call = std::ranges::find_if(
            std::views::iota(std::size_t { 0 }, encoding.trace.size()), [&](std::size_t index) {
                if (encoding.trace[index].mnemonic != Mnemonic::Call64M)
                    return false;
                auto const decoded = decodedAt(index);
                auto const* target = std::get_if<isoline::compiler::machine::MemoryOperand>(
                    &decoded.explicitOperands().front());
                return target != nullptr && target->displacement == kernelAt;
            });
        REQUIRE(call != std::views::iota(std::size_t { 0 }, encoding.trace.size()).end());
        REQUIRE(*call > row.moves.size());
        auto const first = *call - row.moves.size();
        CHECK(encoding.trace[first - 1].mnemonic != Mnemonic::Mov64RR);
        for (auto const& [index, move]: core::views::enumerate(row.moves))
        {
            CAPTURE(index);
            REQUIRE(encoding.trace[first + index].mnemonic == Mnemonic::Mov64RR);
            auto const decoded = decodedAt(first + index);
            auto const operands = decoded.explicitOperands();
            auto const registerOf = [&](std::size_t slot) {
                return std::get<isoline::compiler::machine::RegisterOperand>(operands[slot])
                    .name.physicalRegister();
            };
            CHECK(registerOf(0) == isoline::compiler::x86_64::physical(move.first));
            CHECK(registerOf(1) == isoline::compiler::x86_64::physical(move.second));
        }
    }
}

TEST_CASE("X86Atomics.sharedCopyIsRepMovsb")
{
    // A shared memory.copy copies by rep movsb inline (D5): memmove's bytes could race another thread's
    // access, the machine's own cannot tear below a byte. Where the destination starts within the source it
    // calls the vector kernel (sharedCopyBytes), which copies from the end down: a backward rep movsb under
    // std has no fast-string microcode and moves about a byte a cycle.
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const memoryCopy = Bytes { 0xFC, 0x0A, 0x00, 0x00 };
    auto const selected = selectOf(sharedModule(FuncType { .params = { i32, i32, i32 }, .results = {} },
                                                code({ localGet(0), localGet(1), localGet(2), memoryCopy })),
                                   threads());
    CHECK(selected->statistics.hitsOf(SelectionRowId::SharedCopyMemory) == 1);
    auto const encoding = isoline::compiler::x86_64::testing::encodingOf(*selected);
    auto const names = namesOf(std::span<isoline::compiler::x86_64::TraceEntry const> { encoding.trace });
    INFO(joined(names));
    CHECK(std::ranges::count(names, std::string_view { "RepMovsb" }) == 1);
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
    // Its backward copy calls the shared kernel, never memmove.
    CHECK(std::ranges::contains(calledHelpers,
                                helperAt(isoline::compiler::ExecutionStateField::SharedCopyBytes)));
    CHECK_FALSE(
        std::ranges::contains(calledHelpers, helperAt(isoline::compiler::ExecutionStateField::CopyBytes)));

    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    // Executed: an unshared memory's copies rewritten into the shared stub's, a backward one and then a
    // forward one in one call.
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

TEST_CASE("X86Atomics.fillCallsTheFillInline")
{
    // memory.fill of a 32-bit memory checks its one granule inline and calls the fill at the host's tier
    // directly (ExecutionState::sharedFillBytes, the fill kernel, for a shared memory; fillBytes for an
    // unshared one), the byte zero-extended into the second argument; anything else takes the stub out of
    // line, on the stored operands. Never the other kind of memory's helpers.
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const memoryFill = Bytes { 0xFC, 0x0B, 0x00 };
    auto const body = code({ localGet(0), localGet(1), localGet(2), memoryFill });
    auto const type = FuncType { .params = { i32, i32, i32 }, .results = {} };
    auto const helperAt = [](isoline::compiler::ExecutionStateField field) {
        return static_cast<int64_t>(isoline::compiler::layoutOf(field).offset);
    };
    using isoline::compiler::ExecutionStateField;
    struct Row
    {
        std::string_view name;
        bool shared;
        SelectionRowId row;
        ExecutionStateField fill;
        ExecutionStateField stored;
        ExecutionStateField otherFill;
        ExecutionStateField otherStored;
    };
    for (auto const& row: { Row { "shared",
                                  true,
                                  SelectionRowId::SharedFillMemory,
                                  ExecutionStateField::SharedFillBytes,
                                  ExecutionStateField::SharedFillStored,
                                  ExecutionStateField::FillBytes,
                                  ExecutionStateField::FillStored },
                            Row { "unshared",
                                  false,
                                  SelectionRowId::FillMemory,
                                  ExecutionStateField::FillBytes,
                                  ExecutionStateField::FillStored,
                                  ExecutionStateField::SharedFillBytes,
                                  ExecutionStateField::SharedFillStored } })
    {
        CAPTURE(row.name);
        auto const selected =
            selectOf(row.shared ? sharedModule(type, body) : unsharedModule(type, body), threads());
        CHECK(selected->statistics.hitsOf(row.row) == 1);
        auto const encoding = isoline::compiler::x86_64::testing::encodingOf(*selected);
        auto calledHelpers = std::vector<int64_t> {};
        for (auto const& entry: encoding.trace)
        {
            if (entry.mnemonic != Mnemonic::Call64M)
                continue;
            auto const decoded = isoline::compiler::x86_64::decodeInstruction(
                std::span { encoding.bytes }.subspan(entry.offset));
            REQUIRE(decoded.has_value());
            auto const* target =
                std::get_if<isoline::compiler::machine::MemoryOperand>(&decoded->explicitOperands().front());
            REQUIRE(target != nullptr);
            calledHelpers.push_back(target->displacement);
        }
        CHECK(std::ranges::count(calledHelpers, helperAt(row.fill)) == 1);
        CHECK(std::ranges::count(calledHelpers, helperAt(row.stored)) == 1);
        CHECK_FALSE(std::ranges::contains(calledHelpers, helperAt(row.otherFill)));
        CHECK_FALSE(std::ranges::contains(calledHelpers, helperAt(row.otherStored)));
        auto const names = namesOf(std::span<isoline::compiler::x86_64::TraceEntry const> { encoding.trace });
        INFO(joined(names));
        CHECK(std::ranges::contains(names, std::string_view { "Movzx32R8" }));
    }
}

namespace
{

/// An atomic @p opcode of memory 0 at @p offset, naturally aligned.
Bytes atomicAt(Opcode opcode, uint32_t offset)
{
    auto const alignment = isoline::binary::naturalAlignmentOf(opcode).value_or(0);
    return code({ opcodeBytes(opcode), encodeU32(alignment), encodeU32(offset) });
}

/// The instructions of @p function named @p name, by their indices.
std::vector<uint32_t> instructionsNamed(isoline::compiler::machine::MachineFunction const& function,
                                        std::string_view name)
{
    auto found = std::vector<uint32_t> {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
            if (isoline::compiler::x86_64::testing::opcodeName(function.instruction(index).opcode) == name)
                found.push_back(index);
    return found;
}

} // namespace

TEST_CASE("X86Atomics.alignmentCheckAddsTheOffsetsLowBits")
{
    // checkAlignment (StepRows.def's CheckAlignment) tests the effective address's low bits: the offset's low
    // bits added to the index where they are not zero (lea), the sum's low bits tested (test #span-1), and a
    // trap of UnalignedAtomic where any is set. A byte is always aligned.
    struct Row
    {
        Opcode opcode;   ///< A load of a dynamic address.
        ValueType value; ///< Its result type.
        uint32_t offset; ///< Its offset immediate.
        uint64_t span;   ///< Its width.
    };
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const i64 = ValueType { isoline::binary::I64 };
    auto const immediateOf = [](isoline::compiler::machine::MachineOperand const& operand) {
        return std::get<isoline::compiler::machine::Immediate>(operand).value;
    };
    for (auto const& row: std::to_array<Row>({
             { Opcode::I32AtomicLoad, i32, 0, 4 },
             { Opcode::I32AtomicLoad, i32, 4, 4 },
             { Opcode::I32AtomicLoad, i32, 6, 4 },
             { Opcode::I32AtomicLoad16U, i32, 1, 2 },
             { Opcode::I64AtomicLoad, i64, 4, 8 },
             { Opcode::I64AtomicLoad, i64, 16, 8 },
             { Opcode::I32AtomicLoad8U, i32, 3, 1 },
         }))
    {
        CAPTURE(isoline::binary::opcodeInfo(row.opcode).text, row.offset);
        auto const selected = selectOf(sharedModule(FuncType { .params = { i32 }, .results = { row.value } },
                                                    code({ localGet(0), atomicAt(row.opcode, row.offset) })),
                                       threads());
        auto const& function = *selected->function;
        INFO(joined(namesOf(function)));
        auto const low = row.offset % row.span;
        auto const adds = instructionsNamed(function, "Lea32RM");
        CHECK(adds.size() == (low != 0 ? 1U : 0U));
        for (auto const add: adds)
            CHECK(std::cmp_equal(
                std::get<isoline::compiler::machine::MemoryOperand>(function.operands(add)[1]).displacement,
                low));
        auto const tests = instructionsNamed(function, "Test32RI");
        REQUIRE(tests.size() == (row.span > 1 ? 1U : 0U));
        for (auto const test: tests)
            CHECK(immediateOf(function.operands(test)[1]) == static_cast<int64_t>(row.span - 1));
        auto const unalignedTraps =
            std::ranges::count_if(instructionsNamed(function, "trap-if"), [&](uint32_t const trap) {
                return immediateOf(function.operands(trap)[1])
                       == static_cast<int64_t>(
                           std::to_underlying(isoline::runtime::TrapCode::UnalignedAtomic));
            });
        CHECK(unalignedTraps == (row.span > 1 ? 1 : 0));
    }
}

TEST_CASE("X86Atomics.readModifyWriteResultWidths")
{
    // xadd and xchg write their register at the access's width: a narrow one its low bytes alone, so that its
    // result is wrapped right after (movzx); a 32-bit one zero-extends the register and a 64-bit one writes
    // it whole, so that theirs is the register as it is, with no move of it after.
    struct Row
    {
        Opcode opcode;         ///< A read-modify-write whose result is used.
        ValueType value;       ///< Its value type.
        std::string_view form; ///< Its locked instruction.
        std::string_view wrap; ///< The wrap that follows it; none if empty.
    };
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const i64 = ValueType { isoline::binary::I64 };
    for (auto const& row: std::to_array<Row>({
             { Opcode::I32AtomicReadModifyWrite8AddU, i32, "Xadd8MR", "Movzx32R8" },
             { Opcode::I32AtomicReadModifyWrite16ExchangeU, i32, "Xchg16MR", "Movzx32R16" },
             { Opcode::I32AtomicReadModifyWriteAdd, i32, "Xadd32MR", "" },
             { Opcode::I64AtomicReadModifyWrite32AddU, i64, "Xadd32MR", "" },
             { Opcode::I64AtomicReadModifyWriteExchange, i64, "Xchg64MR", "" },
             { Opcode::I64AtomicReadModifyWriteSub, i64, "Xadd64MR", "" },
         }))
    {
        CAPTURE(isoline::binary::opcodeInfo(row.opcode).text);
        auto const names =
            selectedNamesOf(sharedModule(FuncType { .params = { i32, row.value }, .results = { row.value } },
                                         code({ localGet(0), localGet(1), atomic(row.opcode) })));
        INFO(joined(names));
        auto const at = std::ranges::find(names, row.form);
        REQUIRE(at != names.end());
        REQUIRE(std::next(at) != names.end());
        auto const after = *std::next(at);
        if (row.wrap.empty())
            CHECK_FALSE((after == "Mov32RR" || after == "Mov64RR"));
        else
            CHECK(after == row.wrap);
    }
}

TEST_CASE("X86Atomics.loopRetriesItsCompareExchange")
{
    // and, or and xor have no locked form that gives the old value: a loop copies what the bytes held,
    // computes into the copy, and lock cmpxchg writes it where the bytes still hold the old value; jne back
    // to the copy where another agent wrote them in between, which reloaded the old value.
    struct Row
    {
        Opcode opcode;              ///< A read-modify-write whose result is used.
        ValueType value;            ///< Its value type.
        std::string_view operation; ///< The loop's operation.
        std::string_view exchange;  ///< Its compare-exchange.
    };
    auto const i32 = ValueType { isoline::binary::I32 };
    auto const i64 = ValueType { isoline::binary::I64 };
    for (auto const& row: std::to_array<Row>({
             { Opcode::I32AtomicReadModifyWrite8AndU, i32, "And32RR", "Cmpxchg8MR" },
             { Opcode::I32AtomicReadModifyWriteOr, i32, "Or32RR", "Cmpxchg32MR" },
             { Opcode::I64AtomicReadModifyWriteXor, i64, "Xor64RR", "Cmpxchg64MR" },
         }))
    {
        CAPTURE(isoline::binary::opcodeInfo(row.opcode).text);
        auto selected =
            selectOf(sharedModule(FuncType { .params = { i32, row.value }, .results = { row.value } },
                                  code({ localGet(0), localGet(1), atomic(row.opcode) })),
                     threads());
        auto const encoded = namesOf(isoline::compiler::x86_64::testing::encodedOf(*selected));
        INFO(joined(encoded));
        auto const loop =
            std::to_array<std::string_view>({ "Mov64RR", row.operation, row.exchange, "Jcc.ne" });
        CHECK(isoline::compiler::x86_64::testing::findRun(encoded, loop).has_value());
    }
}
