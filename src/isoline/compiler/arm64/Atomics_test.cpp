// SPDX-License-Identifier: Apache-2.0
// arm64's atomics (P21 Task 17): FEAT_LSE's single instructions where the CPU has them, an LL/SC loop of
// ldaxr and stlxr everywhere else, each loop one pseudo-instruction expanded after register allocation so
// that nothing lands inside its exclusive pair. The loops run where the host runs arm64 code (natively, or
// under qemu-user: scripts/arm64-cross.sh --cpu cortex-a53 for a CPU without FEAT_LSE).

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/AtomicCases.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/LoopCases.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/platform/testing/ExecutableCode.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

namespace arm64 = isoline::compiler::arm64;
using arm64::GeneralRegister;
using arm64::Mnemonic;
using arm64::Pseudo;
using isoline::binary::AtomicOperation;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::Immediate;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::execution::testing::atomics::carrierModule;
using isoline::execution::testing::atomics::executedCases;
using isoline::execution::testing::atomics::rewriteOf;
using isoline::execution::testing::atomics::runExecutedCase;
using isoline::execution::testing::atomics::validatedOf;
using isoline::execution::testing::atomics::wrapped;
using isoline::platform::testing::FirstFunctionOffset;

namespace
{

/// @p reg as an operand.
[[nodiscard]] MachineOperand general(GeneralRegister reg)
{
    return MachineOperand { RegisterOperand { .name = RegisterName::of(arm64::physical(reg)) } };
}

/// @p value as an operand.
[[nodiscard]] MachineOperand immediate(int64_t value)
{
    return MachineOperand { Immediate { .value = value } };
}

/// @p code's bytes, as verifyExclusivePairs() reads them.
[[nodiscard]] std::vector<uint8_t> bytesOf(isoline::compiler::machine::CodeBuffer const& code)
{
    auto const bytes = code.bytes();
    return { bytes.begin(), bytes.end() };
}

/// The LL/SC loop of @p pseudo with @p operands, expanded alone: its words.
[[nodiscard]] std::vector<uint8_t> loopOf(Pseudo pseudo, std::initializer_list<MachineOperand> operands)
{
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto assembler = arm64::BufferAssembler { buffer, {}, arena };
    arm64::expandExclusiveLoop(assembler, pseudo, std::span { operands.begin(), operands.size() });
    REQUIRE(buffer.resolve().has_value());
    return bytesOf(buffer);
}

/// The memory operand an exclusive pseudo-instruction's ldaxr and stlxr access: [@p base], no displacement.
[[nodiscard]] MachineOperand addressIn(GeneralRegister base)
{
    return MachineOperand { isoline::compiler::machine::MemoryOperand {
        .base = RegisterName::of(arm64::physical(base)) } };
}

/// The hex text of @p bytes.
[[nodiscard]] std::string hexOf(std::span<uint8_t const> bytes)
{
    auto text = std::string {};
    for (auto const byte: bytes)
        text += std::format("{:02x}", byte);
    return text;
}

/// Each LL/SC loop the expansion makes, by its operation (or compare-exchange) and width, with two register
/// assignments, as hex: what expandExclusiveLoop() emitted before its body became ExpansionSteps (#539).
[[nodiscard]] std::vector<std::string> exclusiveLoopTexts()
{
    using isoline::binary::AtomicOperation;
    auto texts = std::vector<std::string> {};
    struct Assignment
    {
        GeneralRegister result;
        GeneralRegister address;
        GeneralRegister first;
        GeneralRegister second;
    };
    for (auto const assignment:
         { Assignment { GeneralRegister::X0, GeneralRegister::X1, GeneralRegister::X2, GeneralRegister::X3 },
           Assignment {
               GeneralRegister::X9, GeneralRegister::X20, GeneralRegister::X5, GeneralRegister::X11 } })
    {
        for (auto const bytes: { 1, 2, 4, 8 })
        {
            for (auto const operation: { AtomicOperation::Add,
                                         AtomicOperation::Sub,
                                         AtomicOperation::And,
                                         AtomicOperation::Or,
                                         AtomicOperation::Xor,
                                         AtomicOperation::Exchange })
                texts.push_back(hexOf(loopOf(Pseudo::ExclusiveReadModifyWrite,
                                             { general(assignment.result),
                                               general(assignment.address),
                                               general(assignment.first),
                                               immediate(std::to_underlying(operation)),
                                               immediate(bytes),
                                               addressIn(assignment.address) })));
            texts.push_back(hexOf(loopOf(Pseudo::ExclusiveCompareExchange,
                                         { general(assignment.result),
                                           general(assignment.address),
                                           general(assignment.first),
                                           general(assignment.second),
                                           immediate(bytes),
                                           addressIn(assignment.address) })));
        }
    }
    return texts;
}

/// The word of @p mnemonic with @p operands.
[[nodiscard]] std::vector<uint8_t> wordOf(Mnemonic mnemonic, std::initializer_list<MachineOperand> operands)
{
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto assembler = arm64::BufferAssembler { buffer, {}, arena };
    assembler.emit(mnemonic, std::span { operands.begin(), operands.size() });
    return bytesOf(buffer);
}

/// One LL/SC loop as a function of AAPCS64, (address, value or expected, replacement) → what memory held:
/// the pseudo-instruction expanded with x3 its result, x0 the address, x1 and x2 its values, sealed
/// FirstFunctionOffset into its mapping, as every sealed test function is (UBSan's function check reads the
/// 8 bytes before an indirect call's target, which must lie in the mapping).
class ExclusiveLoop
{
  public:
    /// The read-modify-write @p operation of @p bytes.
    ExclusiveLoop(AtomicOperation operation, uint64_t bytes):
        ExclusiveLoop(Pseudo::ExclusiveReadModifyWrite,
                      { general(GeneralRegister::X3),
                        general(GeneralRegister::X0),
                        general(GeneralRegister::X1),
                        immediate(std::to_underlying(operation)),
                        immediate(static_cast<int64_t>(bytes)),
                        addressIn(GeneralRegister::X0) })
    {
    }

    /// The compare-exchange of @p bytes.
    explicit ExclusiveLoop(uint64_t bytes):
        ExclusiveLoop(Pseudo::ExclusiveCompareExchange,
                      { general(GeneralRegister::X3),
                        general(GeneralRegister::X0),
                        general(GeneralRegister::X1),
                        general(GeneralRegister::X2),
                        immediate(static_cast<int64_t>(bytes)),
                        addressIn(GeneralRegister::X0) })
    {
    }

    /// Runs the loop on @p address.
    uint64_t operator()(void* address, uint64_t value, uint64_t replacement = 0) const
    {
        using Function = uint64_t (*)(void*, uint64_t, uint64_t);
        auto const function = reinterpret_cast<Function>(reinterpret_cast<std::uintptr_t>(entry()));
        return function(address, value, replacement);
    }

    /// The loop's first instruction, where operator() calls.
    [[nodiscard]] std::byte const* entry() const noexcept
    {
        return _sealed->code().subspan(FirstFunctionOffset).data();
    }

    /// The sealed code, from its mapping's first byte: the bytes before entry() and the loop's.
    [[nodiscard]] std::span<std::byte const> sealed() const noexcept { return _sealed->code(); }

    /// Context-synchronizes the calling thread, so a thread other than its builder may run the loop.
    void synchronizeThisThread() const noexcept { _sealed->synchronizeThisThread(); }

  private:
    ExclusiveLoop(Pseudo pseudo, std::initializer_list<MachineOperand> operands)
    {
        auto code = std::vector<std::byte>(FirstFunctionOffset, std::byte { 0 });
        auto const append = [&](std::vector<uint8_t> const& words) {
            std::ranges::copy(std::as_bytes(std::span { words }), std::back_inserter(code));
        };
        append(loopOf(pseudo, operands));
        append(wordOf(
            Mnemonic::OrrX,
            { general(GeneralRegister::X0), general(GeneralRegister::Zero), general(GeneralRegister::X3) }));
        append(wordOf(Mnemonic::Ret, {}));
        auto sealed = isoline::execution::testing::systemCodeMemory().seal({ .code = code });
        REQUIRE(sealed.has_value());
        (*sealed)->synchronizeThisThread();
        _sealed = std::move(*sealed);
    }

    std::unique_ptr<isoline::execution::ISealedCode> _sealed;
};

/// What @p operation writes, @p old and @p value its operands.
[[nodiscard]] constexpr uint64_t applied(AtomicOperation operation, uint64_t old, uint64_t value) noexcept
{
    switch (operation)
    {
        case AtomicOperation::Add: return old + value;
        case AtomicOperation::Sub: return old - value;
        case AtomicOperation::And: return old & value;
        case AtomicOperation::Or: return old | value;
        case AtomicOperation::Xor: return old ^ value;
        case AtomicOperation::Exchange: return value;
        default: return old;
    }
}

/// Every read-modify-write operation.
constexpr auto ReadModifyWrites = std::to_array({ AtomicOperation::Add,
                                                  AtomicOperation::Sub,
                                                  AtomicOperation::And,
                                                  AtomicOperation::Or,
                                                  AtomicOperation::Xor,
                                                  AtomicOperation::Exchange });

/// Every width.
constexpr auto Widths = std::to_array<uint64_t>({ 1, 2, 4, 8 });

/// Whether the host runs arm64 code; the tests that execute skip where it does not.
[[nodiscard]] bool runsArm64() noexcept
{
    return isoline::execution::testing::hostRuns(Architecture::Arm64);
}

/// Every selection row the atomics added.
constexpr auto AtomicRows = std::to_array<arm64::SelectionRowId>({
    arm64::SelectionRowId::CheckAlignment,
    arm64::SelectionRowId::AtomicLoad,
    arm64::SelectionRowId::AtomicStore,
    arm64::SelectionRowId::AtomicReadModifyWriteLse,
    arm64::SelectionRowId::AtomicReadModifyWrite,
    arm64::SelectionRowId::AtomicCompareExchangeLse,
    arm64::SelectionRowId::AtomicCompareExchange,
    arm64::SelectionRowId::Fence,
    arm64::SelectionRowId::SharedMemorySize,
});

/// The options selecting a module of the threads proposal for @p features.
[[nodiscard]] arm64::testing::SelectionOptions threadsFor(CpuFeatures features)
{
    auto options = arm64::testing::SelectionOptions { .features = features };
    options.translation.features = isoline::compiler::compiledFeatures().with(isoline::Feature::Threads);
    return options;
}

/// A module whose function keeps @p live i64 values live across a read-modify-write and a narrow
/// compare-exchange: more than arm64 has registers for.
[[nodiscard]] std::string pressureModule(int live)
{
    auto locals = std::string {};
    auto sets = std::string {};
    auto sum = std::string { "(local.get 2)" };
    for (auto const index: std::views::iota(0, live))
    {
        locals += " i64";
        sets += std::format("(local.set {} (i64.mul (local.get 1) (i64.const {})))\n", index + 2, index + 3);
        if (index > 0)
            sum = std::format("(i64.add {} (local.get {}))", sum, index + 2);
    }
    return std::format(R"((module (memory 1 1 shared)
  (func (param i32 i64) (result i64) (local{})
    {}
    (drop (i64.atomic.rmw.add (local.get 0) (local.get 1)))
    (drop (i32.atomic.rmw8.cmpxchg_u (local.get 0) (i32.const 1) (i32.const 2)))
    {}))
)",
                       locals,
                       sets,
                       sum);
}

/// The words @p selected encodes to: allocated, lowered and encoded as Arm64Target::encode() does.
[[nodiscard]] std::vector<uint32_t> encodedWordsOf(std::unique_ptr<arm64::testing::Selected> selected)
{
    auto const target = arm64::testing::targetOf(arm64::testing::descriptionOf({}));
    auto allocationArena = isoline::compiler::testing::AllocationArena { selected->translated->memory };
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    auto const frame = allocator.allocate(*selected->function,
                                          target,
                                          selected->translated->module->frameCost(0),
                                          arm64::testing::neverInterrupted,
                                          *allocationArena);
    REQUIRE(frame.has_value());
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto const labels = std::array { buffer.createLabel(), buffer.createLabel() };
    REQUIRE(target
                .encode(*selected->function,
                        *frame,
                        isoline::compiler::machine::ModuleLabels { .functions = std::span { labels }.first(1),
                                                                   .trapExit = labels[1] },
                        buffer,
                        arm64::testing::neverInterrupted)
                .has_value());
    auto const code = std::as_bytes(buffer.bytes());
    auto words = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, code.size() / 4))
        words.push_back(arm64::codeWordAt(code, index * 4));
    return words;
}

/// The polls of some encoded code, and how many of them charge a step.
struct PollCounts
{
    std::size_t polls = 0;   ///< The poll fast paths, of a countdown in a register or stored.
    std::size_t charged = 0; ///< Those that take a step from their countdown.
};

/// The polls of @p words (the fast paths of the polls' rows of ExpansionRows.def), their countdown in a
/// register or stored.
[[nodiscard]] PollCounts pollCountsOf(std::span<uint32_t const> words)
{
    auto const isAt = [&](std::size_t index, Mnemonic mnemonic) {
        return index < words.size() && arm64::mnemonicOfWord(words[index]) == mnemonic;
    };
    constexpr auto Zero = uint32_t { 31 };
    auto counts = PollCounts {};
    for (auto const index: std::views::iota(std::size_t { 2 }, words.size()))
    {
        if (!isAt(index - 2, Mnemonic::LdrX))
            continue;
        // The countdown in a register: the step word subtracted from it, into xzr where nothing is charged,
        // b.ls.
        if (isAt(index - 1, Mnemonic::SubsX) && isAt(index, Mnemonic::BCond)
            && (words[index] & 0xFU) == std::to_underlying(arm64::ConditionCode::LowerOrSame))
        {
            ++counts.polls;
            counts.charged += (words[index - 1] & 0x1FU) != Zero ? 1 : 0;
        }
        // Stored: the interrupt byte tested, then the countdown loaded, tested and decremented.
        if (!isAt(index - 1, Mnemonic::LdrB) || !isAt(index, Mnemonic::CbnzW)
            || !isAt(index + 2, Mnemonic::CbzX))
            continue;
        ++counts.polls;
        auto const countdown = words[index + 2] & 0x1FU;
        auto const decrement = index + 3;
        if (isAt(decrement, Mnemonic::SubImmediateX) && (words[decrement] & 0x1FU) == countdown
            && ((words[decrement] >> 5) & 0x1FU) == countdown && ((words[decrement] >> 10) & 0xFFFU) == 1)
            ++counts.charged;
    }
    return counts;
}

} // namespace

TEST_CASE("Arm64Expansion.exclusiveLoopBodyEmitsTheOldBytes")
{
    // Printed from expandExclusiveLoop() before its loops became ExpansionSteps: per assignment, per width
    // (1, 2, 4, 8), add, sub, and, or, xor, exchange, then the compare-exchange.
    constexpr auto OldBytes = std::to_array<std::string_view>({
        "20fc5f081000020b30fc1108b1ffff35",
        "20fc5f081000024b30fc1108b1ffff35",
        "20fc5f081000020a30fc1108b1ffff35",
        "20fc5f081000022a30fc1108b1ffff35",
        "20fc5f081000024a30fc1108b1ffff35",
        "20fc5f0822fc1108d1ffff35",
        "501c005320fc5f081f00106b600000545f3f03d50300001423fc110851ffff35",
        "20fc5f481000020b30fc1148b1ffff35",
        "20fc5f481000024b30fc1148b1ffff35",
        "20fc5f481000020a30fc1148b1ffff35",
        "20fc5f481000022a30fc1148b1ffff35",
        "20fc5f481000024a30fc1148b1ffff35",
        "20fc5f4822fc1148d1ffff35",
        "503c005320fc5f481f00106b600000545f3f03d50300001423fc114851ffff35",
        "20fc5f881000020b30fc1188b1ffff35",
        "20fc5f881000024b30fc1188b1ffff35",
        "20fc5f881000020a30fc1188b1ffff35",
        "20fc5f881000022a30fc1188b1ffff35",
        "20fc5f881000024a30fc1188b1ffff35",
        "20fc5f8822fc1188d1ffff35",
        "20fc5f881f00026b600000545f3f03d50300001423fc118851ffff35",
        "20fc5fc81000028b30fc11c8b1ffff35",
        "20fc5fc8100002cb30fc11c8b1ffff35",
        "20fc5fc81000028a30fc11c8b1ffff35",
        "20fc5fc8100002aa30fc11c8b1ffff35",
        "20fc5fc8100002ca30fc11c8b1ffff35",
        "20fc5fc822fc11c8d1ffff35",
        "20fc5fc81f0002eb600000545f3f03d50300001423fc11c851ffff35",
        "89fe5f083001050b90fe1108b1ffff35",
        "89fe5f083001054b90fe1108b1ffff35",
        "89fe5f083001050a90fe1108b1ffff35",
        "89fe5f083001052a90fe1108b1ffff35",
        "89fe5f083001054a90fe1108b1ffff35",
        "89fe5f0885fe1108d1ffff35",
        "b01c005389fe5f083f01106b600000545f3f03d5030000148bfe110851ffff35",
        "89fe5f483001050b90fe1148b1ffff35",
        "89fe5f483001054b90fe1148b1ffff35",
        "89fe5f483001050a90fe1148b1ffff35",
        "89fe5f483001052a90fe1148b1ffff35",
        "89fe5f483001054a90fe1148b1ffff35",
        "89fe5f4885fe1148d1ffff35",
        "b03c005389fe5f483f01106b600000545f3f03d5030000148bfe114851ffff35",
        "89fe5f883001050b90fe1188b1ffff35",
        "89fe5f883001054b90fe1188b1ffff35",
        "89fe5f883001050a90fe1188b1ffff35",
        "89fe5f883001052a90fe1188b1ffff35",
        "89fe5f883001054a90fe1188b1ffff35",
        "89fe5f8885fe1188d1ffff35",
        "89fe5f883f01056b600000545f3f03d5030000148bfe118851ffff35",
        "89fe5fc83001058b90fe11c8b1ffff35",
        "89fe5fc8300105cb90fe11c8b1ffff35",
        "89fe5fc83001058a90fe11c8b1ffff35",
        "89fe5fc8300105aa90fe11c8b1ffff35",
        "89fe5fc8300105ca90fe11c8b1ffff35",
        "89fe5fc885fe11c8d1ffff35",
        "89fe5fc83f0105eb600000545f3f03d5030000148bfe11c851ffff35",
    });
    auto const texts = exclusiveLoopTexts();
    REQUIRE(texts.size() == OldBytes.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, texts.size()))
    {
        INFO(index);
        CHECK(texts[index] == OldBytes[index]);
    }
}

TEST_CASE("Arm64Atomics.everyRowEncodesAsLlvmMc")
{
    // Every atomic row is in the cached agreement with llvm-mc (tests/encoding/arm64.golden, which
    // Arm64Encoder.matchesTheCachedAgreement checks line by line and the oracle refreshes): its word
    // disassembled as the text it is meant to be.
    auto stream = std::ifstream { ISOLINE_SOURCE_DIR "/tests/encoding/arm64.golden" };
    REQUIRE(stream.is_open());
    auto rows = std::vector<std::string> {};
    for (auto line = std::string {}; std::getline(stream, line);)
    {
        // hex, intended text, row, and `aliased` for a row read with its aliases.
        auto const row = line.find('\t', line.find('\t') + 1) + 1;
        rows.push_back(line.substr(row, line.find('\t', row) - row));
    }
    constexpr auto Atomic = std::to_array<std::string_view>({
        "Ldar",
        "Stlr",
        "Ldaxr",
        "Stlxr",
        "Ldaddal",
        "Ldclral",
        "Ldsetal",
        "Ldeoral",
        "Swpal",
        "Casal",
    });
    auto atomicRows = 0;
    for (auto const index: std::views::iota(std::size_t { 0 }, arm64::MnemonicCount))
    {
        auto const name = arm64::EncodingTable[index].name;
        auto const isAtomic =
            std::ranges::any_of(Atomic, [&](auto prefix) { return name.starts_with(prefix); })
            || name == "Clrex" || name == "DmbIsh";
        if (!isAtomic)
            continue;
        INFO(name);
        ++atomicRows;
        CHECK(std::ranges::contains(rows, name));
    }
    // ldar, stlr, ldaxr, stlxr, five read-modify-writes and casal at four widths each, clrex and dmb ish.
    CHECK(atomicRows == (10 * 4) + 2);
}

TEST_CASE("Arm64Atomics.everySelectionRowExecuted")
{
    // Every atomic selection row runs, once with FEAT_LSE's rows and once with their LL/SC baselines: each
    // case's carrier rewritten into its atomic operation (execution/testing/AtomicCases.hpp), selected,
    // compiled through Arm64Target::encode() on every host, and where the host runs arm64 code called, its
    // result, its trap and the word it leaves compared with what the operation means. The LSE run needs a CPU
    // with FEAT_LSE (qemu's max, Apple Silicon); cortex-a53 runs the baselines alone.
    auto const lse = CpuFeatures {}.with(CpuFeature::Lse);
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    auto hits = std::set<arm64::SelectionRowId> {};
    auto executed = 0;
    auto executedWithLse = std::size_t { 0 };
    for (auto const features: { CpuFeatures {}, lse })
    {
        auto const executes = runsArm64() && host.containsAll(features);
        auto const config = isoline::execution::testing::configFor(
            Architecture::Arm64, isoline::runtime::ExecutionMode::Production, features);
        for (auto const& row: executedCases())
        {
            CAPTURE(
                features.contains(CpuFeature::Lse), row.name, std::to_underlying(row.operation), row.size);
            auto const builder = carrierModule(row.carried);
            auto options = arm64::testing::SelectionOptions { .features = features,
                                                              .frame = arm64::testing::FrameRewrite::None };
            options.translation.codeIndex = 2;
            options.rewrite = rewriteOf(row);
            auto const selected = arm64::testing::selectOf(builder, options);
            for (auto const atomicRow: AtomicRows)
                if (selected->statistics.hitsOf(atomicRow) != 0)
                    hits.insert(atomicRow);
            if (executes)
            {
                runExecutedCase(row, config);
                ++executed;
                if (features.contains(CpuFeature::Lse))
                    ++executedWithLse;
            }
            else
                CHECK(isoline::execution::testing::compileModule(
                          *validatedOf(builder), config, nullptr, nullptr, rewriteOf(row))
                          .has_value());
        }
    }
    for (auto const atomicRow: AtomicRows)
    {
        INFO("row never selected: " << arm64::SelectionTable[std::to_underlying(atomicRow)].name);
        CHECK(hits.contains(atomicRow));
    }
    // On an arm64 host the baselines run at least.
    CHECK((executed > 0) == runsArm64());
    // Where the host has FEAT_LSE, its half ran every case too, not compiled them alone.
    if (runsArm64() && host.contains(CpuFeature::Lse))
        REQUIRE(executedWithLse == executedCases().size());
}

TEST_CASE("Arm64Atomics.lseRowsNeedLse")
{
    // Every LSE row requires FEAT_LSE and is followed by its operation's LL/SC baseline, which requires
    // nothing; so a CPU without FEAT_LSE never selects an instruction it would fault on.
    auto const lse = CpuFeatures {}.with(CpuFeature::Lse);
    auto lseRows = 0;
    for (auto const& row: arm64::SelectionTable)
    {
        if (row.root != isoline::compiler::intermediate::Operation::AtomicReadModifyWrite
            && row.root != isoline::compiler::intermediate::Operation::AtomicCompareExchange)
            continue;
        INFO(row.name);
        if (row.requirement == lse)
        {
            ++lseRows;
            auto const& next = arm64::SelectionTable[std::to_underlying(row.row) + 1];
            CHECK(next.root == row.root);
            CHECK(next.requirement == CpuFeatures {});
            CHECK(next.emitter.forms == arm64::FormTable::None);
            CHECK(row.emitter.forms != arm64::FormTable::None);
        }
        else
            CHECK(row.requirement == CpuFeatures {});
    }
    CHECK(lseRows == 2);
    // Selected: the LL/SC pseudo-instructions without FEAT_LSE, its instructions with it.
    auto const bytes = arm64::testing::bytesOf(pressureModule(1));
    auto const baseline = arm64::testing::namesOf(*arm64::testing::selectOf(bytes, threadsFor({}))->function);
    CHECK(std::ranges::contains(baseline, std::string_view { "ExclusiveReadModifyWrite" }));
    CHECK(std::ranges::contains(baseline, std::string_view { "ExclusiveCompareExchange" }));
    CHECK_FALSE(std::ranges::contains(baseline, std::string_view { "LdaddalX" }));
    CHECK_FALSE(std::ranges::contains(baseline, std::string_view { "CasalB" }));
    auto const withLse = arm64::testing::namesOf(*arm64::testing::selectOf(bytes, threadsFor(lse))->function);
    CHECK(std::ranges::contains(withLse, std::string_view { "LdaddalX" }));
    CHECK(std::ranges::contains(withLse, std::string_view { "CasalB" }));
    CHECK_FALSE(std::ranges::contains(withLse, std::string_view { "ExclusiveReadModifyWrite" }));
    CHECK_FALSE(std::ranges::contains(withLse, std::string_view { "ExclusiveCompareExchange" }));
}

TEST_CASE("Arm64Atomics.constantAddressShape")
{
    // The passes fold a constant address's alignment check (FoldConstants): aligned, no tst is left and the
    // access takes the memory's base as its [Xn], with no add or sub of #0 to copy it; misaligned, the
    // function is a trap, with neither a tst nor the access. A dynamic index keeps its tst. With FEAT_LSE and
    // with the LL/SC loop alike.
    struct Row
    {
        std::string_view name;
        std::string_view index; ///< The address operand.
        bool hasTest;           ///< Whether a tst of the address's low bits is selected.
        bool hasAccess;         ///< Whether the read-modify-write is.
    };
    auto const lse = CpuFeatures {}.with(CpuFeature::Lse);
    for (auto const features: { CpuFeatures {}, lse })
        for (auto const& row: { Row { "constant, aligned", "(i32.const 0)", false, true },
                                Row { "constant, misaligned", "(i32.const 2)", false, false },
                                Row { "dynamic", "(local.get 0)", true, true } })
        {
            CAPTURE(row.name, features.contains(CpuFeature::Lse));
            auto const bytes =
                arm64::testing::bytesOf(std::format("(module (memory 1 1 shared) (func (param i32) (result "
                                                    "i32) (i32.atomic.rmw.add {} (i32.const 1))))",
                                                    row.index));
            auto options = threadsFor(features);
            options.optimization = arm64::testing::Optimization::Passes;
            auto const names = arm64::testing::namesOf(*arm64::testing::selectOf(bytes, options)->function);
            auto listing = std::string {};
            for (auto const name: names)
                listing += std::format("{} ", name);
            INFO(listing);
            CHECK(std::ranges::contains(names, std::string_view { "AndsImmediateW" }) == row.hasTest);
            CHECK((std::ranges::contains(names, std::string_view { "LdaddalW" })
                   || std::ranges::contains(names, std::string_view { "ExclusiveReadModifyWrite" }))
                  == row.hasAccess);
            // A dynamic index's checked pointer is moved back by its bias; a constant one's is the base.
            if (row.index.starts_with("(i32.const"))
            {
                CHECK_FALSE(std::ranges::contains(names, std::string_view { "AddImmediateX" }));
                CHECK_FALSE(std::ranges::contains(names, std::string_view { "SubImmediateX" }));
            }
        }
}

TEST_CASE("Arm64Atomics.constantAddressesExecuted")
{
    // Atomics of a constant address compiled with the passes, which fold the alignment check, with FEAT_LSE
    // and without, and where the host runs them called: the aligned ones access their bytes, the misaligned
    // ones trap UnalignedAtomic (AtomicCases.hpp).
    using isoline::execution::testing::atomics::Execution;
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    for (auto const features: { CpuFeatures {}, CpuFeatures {}.with(CpuFeature::Lse) })
    {
        auto const executes =
            runsArm64() && host.containsAll(features) ? Execution::Runs : Execution::CompileOnly;
        auto const config = isoline::execution::testing::configFor(
            Architecture::Arm64, isoline::runtime::ExecutionMode::Production, features);
        for (auto const& row: isoline::execution::testing::atomics::constantAddressCases())
            isoline::execution::testing::atomics::runConstantAddressCase(row, config, executes);
    }
}

TEST_CASE("Arm64Atomics.loopsExecuted")
{
    // Loops whose shape the code generator changes (latches before their headers, hoisted constants within
    // the register budget, an unshared memory's read-modify-writes), with FEAT_LSE and without, compiled with
    // the passes and, where the host runs them, called: each returns what it computes (LoopCases.hpp).
    using isoline::execution::testing::atomics::Execution;
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    for (auto const features: { CpuFeatures {}, CpuFeatures {}.with(CpuFeature::Lse) })
    {
        auto const executes =
            runsArm64() && host.containsAll(features) ? Execution::Runs : Execution::CompileOnly;
        auto const config = isoline::execution::testing::configFor(
            Architecture::Arm64, isoline::runtime::ExecutionMode::Production, features);
        for (auto const& row: isoline::execution::testing::loops::loopCases())
            isoline::execution::testing::loops::runLoopCase(row, config, executes);
    }
}

TEST_CASE("Arm64Atomics.loopsEndInTheirOwnBranch")
{
    // A loop's latch lies before its header (machine::latchesBeforeHeaders()): the counter's cbnz is the back
    // edge, so no b jumps back within the body but the latches a case keeps (LoopCase::backwardJumps; one
    // jumps forward into the loop, once per entry), and no conditional branch is followed by a b, but for a
    // poll's b.ls where the poll is a kept latch's last work: its slow path comes back to that b, so the two
    // are no branch and its inverse (docs/superpowers/specs/2026-12-30-back-edge-poll-design.md). Out-of-line
    // paths after the body's ret return by a b of their own and are not the loop's.
    auto const config = isoline::execution::testing::configFor(Architecture::Arm64,
                                                               isoline::runtime::ExecutionMode::Production,
                                                               CpuFeatures {}.with(CpuFeature::Lse));
    for (auto const& row: isoline::execution::testing::loops::loopCases())
    {
        CAPTURE(row.name);
        auto const compiled = isoline::execution::testing::compileModule(
            *isoline::execution::testing::moduleOf(row.module), config);
        REQUIRE(compiled.has_value());
        auto const& compiledCode = (*compiled)->compiled();
        auto const words =
            std::as_bytes(std::span { compiledCode.code }).subspan(compiledCode.functionOffsets.front());
        auto const wordAt = [&](std::size_t at) {
            auto word = uint32_t { 0 };
            for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
                word |= std::to_integer<uint32_t>(words[at + byte]) << (8 * byte);
            return word;
        };
        auto const isB = [](uint32_t word) {
            return (word & 0xFC00'0000U) == 0x1400'0000U;
        };
        auto const isConditional = [](uint32_t word) {
            return (word & 0x7E00'0000U) == 0x3400'0000U || (word & 0xFF00'0010U) == 0x5400'0000U;
        };
        auto const isPollBranch = [&](std::size_t index) { // subs xN, xN, x16, then b.ls
            auto const subtraction = index == 0 ? 0U : wordAt(4 * (index - 1));
            return (wordAt(4 * index) & 0xFF00'001FU) == 0x5400'0009U
                   && (subtraction & 0xFFFF'FC00U) == 0xEB10'0000U
                   && (subtraction & 0x1FU) == ((subtraction >> 5) & 0x1FU);
        };
        auto const isRet = [](uint32_t word) {
            return word == 0xD65F'03C0U || word == 0xD65F'0BFFU;
        };
        auto backwardBs = uint32_t { 0 };
        auto conditionalThenB = 0;
        for (auto const index: std::views::iota(std::size_t { 0 }, words.size() / 4))
        {
            auto const word = wordAt(4 * index);
            if (isRet(word))
                break;
            if (isB(word) && (word & 0x0200'0000U) != 0)
                ++backwardBs;
            if (index != 0 && isB(word) && isConditional(wordAt(4 * (index - 1))) && !isPollBranch(index - 1))
                ++conditionalThenB;
        }
        CHECK(backwardBs == row.backwardJumps);
        CHECK(conditionalThenB == 0);
    }
}

TEST_CASE("Arm64Atomics.backEdgePollsLoadTheFlagOnce")
{
    // A loop's back-edge poll loads the step word at an address a register holds
    // (Operation::InterruptFlagAddress): ldr x16, [xN], N not x16. A loop that calls nothing leaves the
    // address with its constants (HoistLoopConstants), so no ldr from the execution state's flag field stays
    // between its header and its back edge; a loop around a call hoists nothing, and loads it where it polls.
    // In Production code that call covers the back edge, which tests no flag at all (#42 item 1).
    using isoline::runtime::ExecutionMode;
    struct Row
    {
        std::string_view name;
        ExecutionMode mode;       ///< The compile's mode.
        std::size_t addressLoads; ///< ldr xN, [x28, #InterruptFlag] within the loop.
        std::size_t flagLoads;    ///< ldr x16, [xN] within the loop.
    };
    auto const cases = isoline::execution::testing::loops::loopCases();
    constexpr auto FlagWord =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::InterruptFlag).offset / 8;
    for (auto const& row:
         std::to_array<Row>({ { "counting down", ExecutionMode::Production, 0, 1 },
                              { "a window of atomic words", ExecutionMode::Production, 0, 1 },
                              { "a loop around a call", ExecutionMode::Deterministic, 1, 1 },
                              { "a loop around a call", ExecutionMode::Production, 0, 0 } }))
    {
        CAPTURE(row.name, row.mode);
        auto const config = isoline::execution::testing::configFor(
            Architecture::Arm64, row.mode, CpuFeatures {}.with(CpuFeature::Lse));
        auto const found =
            std::ranges::find(cases, row.name, &isoline::execution::testing::loops::LoopCase::name);
        REQUIRE(found != cases.end());
        auto const compiled = isoline::execution::testing::compileModule(
            *isoline::execution::testing::moduleOf(found->module), config);
        REQUIRE(compiled.has_value());
        auto const& compiledCode = (*compiled)->compiled();
        auto const bytes =
            std::as_bytes(std::span { compiledCode.code }).subspan(compiledCode.functionOffsets.front());
        auto words = std::vector<uint32_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size() / 4))
        {
            auto word = uint32_t { 0 };
            for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
                word |= std::to_integer<uint32_t>(bytes[(4 * index) + byte]) << (8 * byte);
            if (word == 0xD65F'03C0U || word == 0xD65F'0BFFU) // ret, retaa
                break;
            words.push_back(word);
        }
        // The loop: from the target of the one backward cbz, cbnz or b.cond to it.
        auto loop = std::optional<std::pair<std::size_t, std::size_t>> {};
        for (auto const [at, word]: core::views::enumerate(words))
        {
            auto const compareBranch = (word & 0x7E00'0000U) == 0x3400'0000U;
            auto const conditional = (word & 0xFF00'0010U) == 0x5400'0000U;
            auto const displacement = std::bit_cast<int32_t>((word >> 5) << 13) >> 13; // imm19, signed
            if ((compareBranch || conditional) && displacement < 0)
                loop = std::pair { static_cast<std::size_t>(static_cast<int64_t>(at) + displacement),
                                   static_cast<std::size_t>(at) };
        }
        REQUIRE(loop.has_value());
        auto const body = std::span { words }.subspan(loop->first, loop->second - loop->first + 1);
        auto const isAddressLoad = [&](uint32_t word) { // ldr xN, [x28, #InterruptFlag]
            return (word & 0xFFC0'03E0U) == (0xF940'0000U | (28U << 5))
                   && ((word >> 10) & 0xFFFU) == FlagWord;
        };
        auto const isFlagLoad = [](uint32_t word) { // ldr x16, [xN], N not x16
            return (word & 0xFFFF'FC1FU) == 0xF940'0010U && ((word >> 5) & 0x1FU) != 16;
        };
        auto const addressLoads = static_cast<std::size_t>(std::ranges::count_if(body, isAddressLoad));
        auto const flagLoads = static_cast<std::size_t>(std::ranges::count_if(body, isFlagLoad));
        CHECK(addressLoads == row.addressLoads);
        CHECK(flagLoads == row.flagLoads);
    }
}

TEST_CASE("Arm64Atomics.llscReadModifyWritesMatchTheirOperation")
{
    if (!runsArm64())
        SKIP("the host runs no arm64 code");
    constexpr auto Initial = uint64_t { 0x8899'AABB'CCDD'EEFF };
    constexpr auto Value = uint64_t { 0x0123'4567'89AB'CDEF };
    for (auto const operation: ReadModifyWrites)
        for (auto const bytes: Widths)
        {
            INFO(std::to_underlying(operation) << " of " << bytes << " bytes");
            auto const loop = ExclusiveLoop { operation, bytes };
            auto memory = std::array<uint64_t, 2> { Initial, Initial };
            // The result is what memory held, zero-extended; the bytes past the width are untouched.
            CHECK(loop(memory.data(), Value) == wrapped(Initial, bytes));
            auto const written = wrapped(applied(operation, Initial, Value), bytes);
            CHECK(memory[0] == ((Initial & ~wrapped(~uint64_t { 0 }, bytes)) | written));
            CHECK(memory[1] == Initial);
        }
}

TEST_CASE("Arm64Atomics.llscCmpxchg8WrapsExpected")
{
    // i32.atomic.rmw8.cmpxchg_u compares memory with the expected value wrapped to its width: an expected
    // value with bits past the byte still matches. casalb compares the low byte itself; the LL/SC loop's
    // subs compares whole registers, so its uxtb is what wraps.
    if (!runsArm64())
        SKIP("the host runs no arm64 code");
    for (auto const bytes: Widths)
    {
        INFO(bytes << " bytes");
        auto const loop = ExclusiveLoop { bytes };
        constexpr auto Held = uint64_t { 0x8899'AABB'CCDD'EE2A };
        constexpr auto Replacement = uint64_t { 0x1122'3344'5566'7777 };
        auto memory = Held;
        // The expected value's bits past the width are not compared.
        auto const expected = wrapped(Held, bytes) | (bytes == 8 ? 0 : ~wrapped(~uint64_t { 0 }, bytes));
        CHECK(loop(&memory, expected, Replacement) == wrapped(Held, bytes));
        CHECK(memory == ((Held & ~wrapped(~uint64_t { 0 }, bytes)) | wrapped(Replacement, bytes)));
        // A mismatch writes nothing, and still gives what memory held.
        memory = Held;
        CHECK(loop(&memory, Held + 1, Replacement) == wrapped(Held, bytes));
        CHECK(memory == Held);
    }
}

TEST_CASE("Arm64Atomics.exclusiveLoopEntryLiesPastItsMappingStart")
{
    // A caller built with UBSan's function check (-fsanitize=function) reads the 8 bytes before an indirect
    // call's target. A loop whose entry is its mapping's first byte has the check read the page before the
    // mapping, which nothing keeps mapped: the call faults wherever that page is a hole.
    auto const loop = ExclusiveLoop { AtomicOperation::Add, 8 };
    auto const before = loop.sealed().first(static_cast<std::size_t>(loop.entry() - loop.sealed().data()));
    CHECK(before.size() >= sizeof(uint64_t));
    CHECK(std::ranges::all_of(before, [](std::byte byte) { return byte == std::byte { 0 }; }));
}

TEST_CASE("Arm64Atomics.llscLoopRetriesOnContention", "[threading]")
{
    // Four threads add to one doubleword and subtract from the word beside it in the same granule: every
    // stlxr another thread's store defeats retries, so no update is lost. Bounded: a loop that livelocks (the
    // bug this hunts) fails the case by name at the deadline, its threads detached with the state they share,
    // rather than hanging into the suite's timeout.
    if (!runsArm64())
        SKIP("the host runs no arm64 code");
    static constexpr auto Threads = 4;
    static constexpr auto Rounds = 20'000;
    constexpr auto Deadline = std::chrono::seconds { 60 };
    // What the threads share, kept alive by each of them should the case give up on them. The loops are built
    // here, on the main thread: their construction asserts, and Catch2's assertions are not thread-safe.
    struct Shared
    {
        alignas(16) std::array<uint64_t, 2> memory {};
        ExclusiveLoop add { AtomicOperation::Add, 8 };
        ExclusiveLoop sub { AtomicOperation::Sub, 4 };
        std::atomic<bool> start { false };
        std::atomic<int> finished { 0 };
    };
    auto const shared = std::make_shared<Shared>();
    auto threads = std::vector<std::thread> {};
    for ([[maybe_unused]] auto const thread: std::views::iota(0, Threads))
        threads.emplace_back([shared] {
            auto const& add = shared->add;
            auto const& sub = shared->sub;
            add.synchronizeThisThread();
            sub.synchronizeThisThread();
            while (!shared->start.load())
                std::this_thread::yield();
            for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
            {
                (void) add(shared->memory.data(), 1);
                (void) sub(shared->memory.data() + 1, 3);
            }
            shared->finished.fetch_add(1);
        });
    shared->start.store(true);
    auto const until = std::chrono::steady_clock::now() + Deadline;
    while (shared->finished.load() < Threads && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
    if (shared->finished.load() < Threads)
    {
        for (auto& thread: threads)
            thread.detach();
        FAIL("an LL/SC loop did not finish within the deadline: it livelocks");
    }
    for (auto& thread: threads)
        thread.join();
    constexpr auto Updates = uint64_t { Threads } * uint64_t { Rounds };
    CHECK(shared->memory[0] == Updates);
    // The word wraps below 0, and the word above it is untouched.
    CHECK(shared->memory[1] == wrapped(uint64_t { 0 } - (3 * Updates), 4));
}

TEST_CASE("Arm64Atomics.llscLoopIsOnePseudo")
{
    // Under more live values than registers, each LL/SC loop is still one instruction through register
    // allocation (its spills and reloads around it, never within), with a result apart from its inputs and
    // the scratch pair; expanded, its exclusive pair holds its own instructions alone.
    auto selected = arm64::testing::selectOf(arm64::testing::bytesOf(pressureModule(40)), threadsFor({}));
    auto const names = arm64::testing::namesOf(*selected->function);
    CHECK(std::ranges::count(names, std::string_view { "ExclusiveReadModifyWrite" }) == 1);
    CHECK(std::ranges::count(names, std::string_view { "ExclusiveCompareExchange" }) == 1);
    for (auto const name: { "LdaxrB", "LdaxrX", "StlxrB", "StlxrX" })
        CHECK_FALSE(std::ranges::contains(names, std::string_view { name }));
    auto const target = arm64::testing::targetOf(arm64::testing::descriptionOf({}));
    auto& function = *selected->function;
    auto allocationArena = isoline::compiler::testing::AllocationArena { selected->translated->memory };
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    auto const frame = allocator.allocate(function,
                                          target,
                                          selected->translated->module->frameCost(0),
                                          arm64::testing::neverInterrupted,
                                          *allocationArena);
    REQUIRE(frame.has_value());
    // Under the pressure, values wait outside the registers: in their slots, or as the constants the
    // multiplications read, emitted again where they are reloaded (LocationKind::Constant).
    auto reloads = std::size_t { 0 };
    auto slotReloads = std::size_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        for (auto const& move: function.movesBefore(index))
        {
            reloads += move.from.kind == isoline::compiler::machine::LocationKind::Constant ? 1U : 0U;
            slotReloads += move.from.kind == isoline::compiler::machine::LocationKind::Slot ? 1U : 0U;
        }
    INFO(slotReloads << " reloads from slots, " << reloads << " constants emitted again");
    CHECK(reloads + slotReloads > 0);
    REQUIRE(isoline::compiler::machine::verifyAllocatedMachineFunction(function, target).has_value());
    auto loops = 0;
    for (auto const& instruction: arm64::testing::instructionsOf(function))
    {
        if (instruction.name != "ExclusiveReadModifyWrite" && instruction.name != "ExclusiveCompareExchange")
            continue;
        ++loops;
        auto const registerOf = [&](std::size_t index) {
            return std::get<RegisterOperand>(instruction.operands[index]).name;
        };
        auto const inputs =
            instruction.name == "ExclusiveCompareExchange" ? std::size_t { 4 } : std::size_t { 3 };
        for (auto const input: std::views::iota(std::size_t { 1 }, inputs))
            CHECK(registerOf(0) != registerOf(input));
        for (auto const scratch: { GeneralRegister::X16, GeneralRegister::X17 })
            CHECK(registerOf(0) != RegisterName::of(arm64::physical(scratch)));
        auto arena = std::pmr::monotonic_buffer_resource {};
        auto buffer = isoline::compiler::machine::CodeBuffer { arena };
        auto assembler = arm64::BufferAssembler { buffer, {}, arena };
        arm64::expandExclusiveLoop(assembler,
                                   instruction.name == "ExclusiveCompareExchange"
                                       ? Pseudo::ExclusiveCompareExchange
                                       : Pseudo::ExclusiveReadModifyWrite,
                                   instruction.operands);
        REQUIRE(buffer.resolve().has_value());
        CHECK(arm64::verifyExclusivePairs(bytesOf(buffer)).has_value());
    }
    CHECK(loops == 2);
}

TEST_CASE("Arm64Atomics.atomicPollChargesNoStep")
{
    // The Atomic poll, emitted for a store with a poll observer, charges nothing (PollSiteTable's charge
    // column): it checks the interrupt and still tests the countdown (b.ls to the slow path, the only route
    // by which an observed store's lease of 0 reaches the observer), but never decrements it. Against the
    // same function compiled without it, it adds one poll (ldr, subs into xzr, b.ls) and no charged one.
    // Executed on an arm64 host: Contract.atomicPollReachesTheObserverChargingNoStep.
    auto const bytes = arm64::testing::bytesOf(R"((module (memory 1 1 shared)
  (func (param i32) (result i32) (i32.atomic.load (local.get 0)))))");
    auto const pollsOf = [&](isoline::compiler::ObserverPolls observerPolls) {
        auto options = threadsFor({});
        options.frame = arm64::testing::FrameRewrite::None;
        options.translation.mode = isoline::runtime::ExecutionMode::Deterministic;
        options.translation.observerPolls = observerPolls;
        auto const words = encodedWordsOf(arm64::testing::selectOf(bytes, options));
        return pollCountsOf(words);
    };
    auto const observed = pollsOf(isoline::compiler::ObserverPolls::Emitted);
    auto const unobserved = pollsOf(isoline::compiler::ObserverPolls::Omitted);
    // The entry's poll, the control: it charges.
    CHECK(unobserved.polls == 1);
    CHECK(unobserved.charged == 1);
    CHECK(observed.polls == unobserved.polls + 1);
    CHECK(observed.charged == unobserved.charged);
}

TEST_CASE("Verifier.refusesSpillInsideExclusivePair")
{
    // The check encode() runs over each function's words: an exclusive pair holds its loop's own
    // instructions alone, since any other memory access (a spill, a reload) may clear the monitor and make
    // the loop retry forever.
    auto const loop = loopOf(Pseudo::ExclusiveReadModifyWrite,
                             { general(GeneralRegister::X3),
                               general(GeneralRegister::X0),
                               general(GeneralRegister::X1),
                               immediate(std::to_underlying(AtomicOperation::Add)),
                               immediate(8),
                               addressIn(GeneralRegister::X0) });
    CHECK(arm64::verifyExclusivePairs(loop).has_value());
    auto const exchange = loopOf(Pseudo::ExclusiveCompareExchange,
                                 { general(GeneralRegister::X3),
                                   general(GeneralRegister::X0),
                                   general(GeneralRegister::X1),
                                   general(GeneralRegister::X2),
                                   immediate(1),
                                   addressIn(GeneralRegister::X0) });
    CHECK(arm64::verifyExclusivePairs(exchange).has_value());
    auto const spill = wordOf(Mnemonic::StrX,
                              { general(GeneralRegister::X5),
                                MachineOperand { isoline::compiler::machine::MemoryOperand {
                                    .base = RegisterName::of(arm64::physical(GeneralRegister::StackPointer)),
                                    .displacement = 8 } } });
    REQUIRE(spill.size() == 4);
    SECTION("a spill after the ldaxr")
    {
        auto spilled = loop;
        spilled.insert(spilled.begin() + 4, spill.begin(), spill.end());
        auto const verified = arm64::verifyExclusivePairs(spilled);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 4);
    }
    SECTION("a spill outside the pair")
    {
        auto spilled = spill;
        spilled.insert(spilled.end(), loop.begin(), loop.end());
        spilled.insert(spilled.end(), spill.begin(), spill.end());
        CHECK(arm64::verifyExclusivePairs(spilled).has_value());
    }
    SECTION("an ldaxr never closed")
    {
        auto const open = std::vector<uint8_t>(loop.begin(), loop.begin() + 4);
        auto const verified = arm64::verifyExclusivePairs(open);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 0);
    }
    SECTION("an ldaxr inside an open pair")
    {
        auto nested = std::vector<uint8_t>(loop.begin(), loop.begin() + 4);
        nested.insert(nested.end(), loop.begin(), loop.end());
        auto const verified = arm64::verifyExclusivePairs(nested);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 4);
    }
    SECTION("a word of no row inside a pair")
    {
        // Data, say: it decodes to no row, so it is no loop's own.
        auto const data = std::vector<uint8_t>(4);
        REQUIRE_FALSE(arm64::mnemonicOfWord(0).has_value());
        auto broken = loop;
        broken.insert(broken.begin() + 4, data.begin(), data.end());
        auto const verified = arm64::verifyExclusivePairs(broken);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 4);
    }
    SECTION("an stlxr never opened")
    {
        auto const stray = std::vector<uint8_t>(loop.begin() + 8, loop.end());
        CHECK_FALSE(arm64::verifyExclusivePairs(stray).has_value());
    }
    // The compare-exchange's mismatch exit, clrex and then b, stands inside its pair; either alone does not.
    // Its words: uxtb, ldaxrb, subs, b.eq, clrex, b, stlxrb, cbnz.
    auto const clrex = std::vector<uint8_t>(exchange.begin() + 16, exchange.begin() + 20);
    auto const branch = std::vector<uint8_t>(exchange.begin() + 20, exchange.begin() + 24);
    // A b of @p words from itself: the mismatch exit's, retargeted.
    auto const branchOf = [&](int32_t words) {
        auto bytes = branch;
        auto const word = (uint32_t { bytes[0] } | (uint32_t { bytes[1] } << 8U)
                           | (uint32_t { bytes[2] } << 16U) | (uint32_t { bytes[3] } << 24U))
                          & ~0x03FF'FFFFU;
        auto const encoded = word | (static_cast<uint32_t>(words) & 0x03FF'FFFFU);
        for (auto const index: std::views::iota(0U, 4U))
            bytes[index] = static_cast<uint8_t>(encoded >> (index * 8U));
        return bytes;
    };
    SECTION("a b inside a pair, not after clrex")
    {
        auto broken = loop;
        broken.insert(broken.begin() + 4, branch.begin(), branch.end());
        auto const verified = arm64::verifyExclusivePairs(broken);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 4);
    }
    SECTION("a clrex inside a pair, not followed by b")
    {
        auto broken = loop;
        broken.insert(broken.begin() + 4, clrex.begin(), clrex.end());
        auto const verified = arm64::verifyExclusivePairs(broken);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 8);
    }
    SECTION("a mismatch exit's b landing inside its pair")
    {
        // ldaxrb at 4, the b at 20, stlxrb at 24: the b's imm26 retargeted, in words from the b.
        auto const retargeted = [&](int32_t words) {
            auto bytes = exchange;
            std::ranges::copy(branchOf(words), bytes.begin() + 20);
            return arm64::verifyExclusivePairs(bytes);
        };
        CHECK(retargeted(3).has_value());        // past the cbnz: the emitted exit
        CHECK(retargeted(-5).has_value());       // the uxtb before the pair
        for (auto const words: { 1, 0, -1, -4 }) // the stlxrb, the b itself, the clrex, the ldaxrb
        {
            CAPTURE(words);
            auto const verified = retargeted(words);
            REQUIRE_FALSE(verified.has_value());
            CHECK(verified.error().offset == 20);
        }
    }
    // ldaxrb at 0, then clrex and b twice, at 4, 8, 12 and 16, then stlxrb at 20.
    auto const twoExits = [&](int32_t first, int32_t second) {
        auto words = std::vector<uint8_t>(exchange.begin() + 4, exchange.begin() + 8);
        for (auto const exit: { first, second })
        {
            words.insert(words.end(), clrex.begin(), clrex.end());
            auto const b = branchOf(exit);
            words.insert(words.end(), b.begin(), b.end());
        }
        words.insert(words.end(), exchange.begin() + 24, exchange.begin() + 28);
        return arm64::verifyExclusivePairs(words);
    };
    SECTION("two exits of a pair, the later one landing inside it")
    {
        // Both past the stlxrb verify; the second on it is refused, though the first lands past it: the
        // nearest forward target is the one judged.
        CHECK(twoExits(4, 3).has_value());
        auto const verified = twoExits(4, 1);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 16);
    }
    SECTION("two exits of a pair landing on its stlxr")
    {
        // The first exit found is the one reported.
        auto const verified = twoExits(3, 1);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 8);
    }
    SECTION("two compare-exchange loops in a row")
    {
        // Each pair's exit is its own: the first's, landing past the first pair, says nothing of the second.
        auto twice = exchange;
        twice.insert(twice.end(), exchange.begin(), exchange.end());
        CHECK(arm64::verifyExclusivePairs(twice).has_value());
        // The second's exit retargeted onto its own stlxrb (at 32 + 24, the b at 32 + 20): refused.
        auto const inside = branchOf(1);
        std::ranges::copy(inside, twice.begin() + 32 + 20);
        auto const verified = arm64::verifyExclusivePairs(twice);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().offset == 32 + 20);
    }
    SECTION("a compare-exchange loop, then a loop with no exit")
    {
        // The second pair has no exit of its own, so it is judged by none: not by the first pair's, which
        // its stlxrb closed (that exit lands at 32, before the second pair's stlxr at 32 + 8).
        auto both = exchange;
        both.insert(both.end(), loop.begin(), loop.end());
        CHECK(arm64::verifyExclusivePairs(both).has_value());
    }
    SECTION("clrex and b outside a pair")
    {
        auto outside = clrex;
        outside.insert(outside.end(), branch.begin(), branch.end());
        outside.insert(outside.end(), branch.begin(), branch.end());
        outside.insert(outside.end(), loop.begin(), loop.end());
        CHECK(arm64::verifyExclusivePairs(outside).has_value());
    }
}

TEST_CASE("Arm64Atomics.compareExchangeSuccessRunsNoClrex")
{
    // The LL/SC compare-exchange clears the monitor only where a mismatch leaves it open: the match branches
    // over the clrex and its b to the stlxr, and a success falls out of the cbnz past both, so that it runs
    // ldaxr, subs, b.eq, stlxr and cbnz alone.
    auto const loop = loopOf(Pseudo::ExclusiveCompareExchange,
                             { general(GeneralRegister::X3),
                               general(GeneralRegister::X0),
                               general(GeneralRegister::X1),
                               general(GeneralRegister::X2),
                               immediate(4),
                               addressIn(GeneralRegister::X0) });
    auto words = std::vector<uint32_t> {};
    for (auto const at: std::views::iota(std::size_t { 0 }, loop.size() / 4)
                            | std::views::transform([](auto i) { return i * 4; }))
        words.push_back(uint32_t { loop[at] } | (uint32_t { loop[at + 1] } << 8U)
                        | (uint32_t { loop[at + 2] } << 16U) | (uint32_t { loop[at + 3] } << 24U));
    auto names = std::vector<Mnemonic> {};
    for (auto const word: words)
    {
        auto const mnemonic = arm64::mnemonicOfWord(word);
        REQUIRE(mnemonic.has_value());
        names.push_back(*mnemonic);
    }
    CHECK(names
          == std::vector { Mnemonic::LdaxrW,
                           Mnemonic::SubsW,
                           Mnemonic::BCond,
                           Mnemonic::Clrex,
                           Mnemonic::B,
                           Mnemonic::StlxrW,
                           Mnemonic::CbnzW });
    REQUIRE(words.size() == 7);
    // Each branch's target, in words from the loop's start: imm19 at bit 5 (b.cond, cbnz), imm26 (b).
    auto const targetOf = [&](std::size_t index, unsigned bits, unsigned shift) {
        auto const field = (words[index] >> shift) & ((1U << bits) - 1U);
        auto const signedField =
            static_cast<int64_t>(field) - ((field >> (bits - 1U)) != 0 ? (int64_t { 1 } << bits) : 0);
        return static_cast<int64_t>(index) + signedField;
    };
    CHECK((words[2] & 0xFU) == std::to_underlying(arm64::ConditionCode::Equal));
    CHECK(targetOf(2, 19, 5) == 5); // b.eq to the stlxr
    CHECK(targetOf(4, 26, 0) == 7); // the mismatch's b past the loop
    CHECK(targetOf(6, 19, 5) == 0); // cbnz back to the ldaxr
}

namespace
{

/// The rows @p code's words decode to, one per word.
[[nodiscard]] std::vector<Mnemonic> mnemonicsOf(std::span<uint8_t const> code)
{
    auto mnemonics = std::vector<Mnemonic> {};
    for (auto const at: std::views::iota(std::size_t { 0 }, code.size() / 4)
                            | std::views::transform([](std::size_t index) { return index * 4; }))
    {
        auto const mnemonic =
            arm64::mnemonicOfWord(uint32_t { code[at] } | (uint32_t { code[at + 1] } << 8U)
                                  | (uint32_t { code[at + 2] } << 16U) | (uint32_t { code[at + 3] } << 24U));
        REQUIRE(mnemonic.has_value());
        mnemonics.push_back(*mnemonic);
    }
    return mnemonics;
}

/// @p names, one line, for a failure's message.
[[nodiscard]] std::string listingOf(std::span<std::string_view const> names)
{
    auto listing = std::string {};
    for (auto const name: names)
        listing += std::format("{} ", name);
    return listing;
}

/// One width of an atomic read-modify-write: its WebAssembly spelling and its exclusive pair.
struct AtomicWidthRow
{
    uint64_t bytes;          ///< 1, 2, 4 or 8.
    std::string_view value;  ///< The value type its instructions take and give.
    std::string_view prefix; ///< Its read-modify-writes' spelling before the operation.
    std::string_view suffix; ///< After it: a narrow one zero-extends.
    std::size_t lseColumn;   ///< Its column of a FEAT_LSE row: B, H, W, X.
    Mnemonic exclusiveLoad;  ///< The LL/SC loop's ldaxr.
    Mnemonic exclusiveStore; ///< Its stlxr.
};

/// Every width, narrowest first.
constexpr auto AtomicWidthRows = std::to_array<AtomicWidthRow>({
    { 1, "i32", "i32.atomic.rmw8", "_u", 0, Mnemonic::LdaxrB, Mnemonic::StlxrB },
    { 2, "i32", "i32.atomic.rmw16", "_u", 1, Mnemonic::LdaxrH, Mnemonic::StlxrH },
    { 4, "i32", "i32.atomic.rmw", "", 2, Mnemonic::LdaxrW, Mnemonic::StlxrW },
    { 8, "i64", "i64.atomic.rmw", "", 3, Mnemonic::LdaxrX, Mnemonic::StlxrX },
});

/// What one read-modify-write lowers to, written out apart from Lowering.hpp's AtomicOperationTable.
struct ReadModifyWriteLoweringRow
{
    AtomicOperation operation;           ///< The read-modify-write.
    std::string_view name;               ///< Its WebAssembly spelling.
    std::array<std::string_view, 4> lse; ///< Its FEAT_LSE instruction at 1, 2, 4 and 8 bytes.
    std::array<std::string_view, 2>
        lseOperand; ///< What its operand becomes first, at W and X; none if empty.
    std::optional<std::array<Mnemonic, 2>> step; ///< Its LL/SC loop's operation at W and X; none for xchg.
};

/// Every read-modify-write: sub adds the negated operand, and clears the complemented one.
constexpr auto ReadModifyWriteLoweringRows = std::to_array<ReadModifyWriteLoweringRow>({
    { AtomicOperation::Add,
      "add",
      { "LdaddalB", "LdaddalH", "LdaddalW", "LdaddalX" },
      {},
      std::array { Mnemonic::AddW, Mnemonic::AddX } },
    { AtomicOperation::Sub,
      "sub",
      { "LdaddalB", "LdaddalH", "LdaddalW", "LdaddalX" },
      { "SubW", "SubX" },
      std::array { Mnemonic::SubW, Mnemonic::SubX } },
    { AtomicOperation::And,
      "and",
      { "LdclralB", "LdclralH", "LdclralW", "LdclralX" },
      { "OrnW", "OrnX" },
      std::array { Mnemonic::AndW, Mnemonic::AndX } },
    { AtomicOperation::Or,
      "or",
      { "LdsetalB", "LdsetalH", "LdsetalW", "LdsetalX" },
      {},
      std::array { Mnemonic::OrrW, Mnemonic::OrrX } },
    { AtomicOperation::Xor,
      "xor",
      { "LdeoralB", "LdeoralH", "LdeoralW", "LdeoralX" },
      {},
      std::array { Mnemonic::EorW, Mnemonic::EorX } },
    { AtomicOperation::Exchange, "xchg", { "SwpalB", "SwpalH", "SwpalW", "SwpalX" }, {}, std::nullopt },
});

} // namespace

TEST_CASE("Arm64Atomics.readModifyWriteSequences")
{
    // Every read-modify-write at every width, as a host that runs no arm64 code checks it: with FEAT_LSE its
    // one instruction at the width, after the operand's negation (sub) or complement (and) at W or X width;
    // without, its LL/SC loop expanded alone: ldaxr, the operation into x16 at W or X width (none for an
    // exchange), stlxr, and cbnz back.
    auto const lse = CpuFeatures {}.with(CpuFeature::Lse);
    for (auto const& operation: ReadModifyWriteLoweringRows)
        for (auto const& width: AtomicWidthRows)
        {
            CAPTURE(operation.name, width.bytes);
            auto const registerColumn = width.bytes == 8 ? std::size_t { 1 } : std::size_t { 0 };
            auto const bytes = arm64::testing::bytesOf(
                std::format("(module (memory 1 1 shared) (func (param i32 {0}) (result {0}) "
                            "({1}.{2}{3} (local.get 0) (local.get 1))))",
                            width.value,
                            width.prefix,
                            operation.name,
                            width.suffix));
            auto const selected = arm64::testing::selectOf(bytes, threadsFor(lse));
            auto const names = arm64::testing::namesOf(*selected->function);
            INFO(listingOf(names));
            auto expected = std::vector<std::string_view> {};
            if (!operation.lseOperand[registerColumn].empty())
                expected.push_back(operation.lseOperand[registerColumn]);
            expected.push_back(operation.lse[width.lseColumn]);
            CHECK_FALSE(std::ranges::search(names, expected).empty());
            auto loop = std::vector { width.exclusiveLoad };
            if (operation.step)
                loop.push_back((*operation.step)[registerColumn]);
            loop.push_back(width.exclusiveStore);
            loop.push_back(Mnemonic::CbnzW);
            CHECK(mnemonicsOf(loopOf(Pseudo::ExclusiveReadModifyWrite,
                                     { general(GeneralRegister::X3),
                                       general(GeneralRegister::X0),
                                       general(GeneralRegister::X1),
                                       immediate(std::to_underlying(operation.operation)),
                                       immediate(static_cast<int64_t>(width.bytes)),
                                       addressIn(GeneralRegister::X0) }))
                  == loop);
        }
}

TEST_CASE("Arm64Atomics.compareExchangeSequences")
{
    // A compare-exchange at every width, as a host that runs no arm64 code checks it: with FEAT_LSE the
    // expected value copied into the result by orr, which casal at the width then compares and overwrites;
    // without, its LL/SC loop expanded alone: a narrow expected value wrapped into x16 by ubfm, ldaxr, subs
    // at W or X width, b.eq to the stlxr, the mismatch's clrex and b out, stlxr, and cbnz back.
    auto const lse = CpuFeatures {}.with(CpuFeature::Lse);
    constexpr auto CompareAndSwaps =
        std::to_array<std::string_view>({ "CasalB", "CasalH", "CasalW", "CasalX" });
    for (auto const& width: AtomicWidthRows)
    {
        CAPTURE(width.bytes);
        auto const bytes = arm64::testing::bytesOf(
            std::format("(module (memory 1 1 shared) (func (param i32 {0} {0}) (result {0}) "
                        "({1}.cmpxchg{2} (local.get 0) (local.get 1) (local.get 2))))",
                        width.value,
                        width.prefix,
                        width.suffix));
        auto const selected = arm64::testing::selectOf(bytes, threadsFor(lse));
        auto const names = arm64::testing::namesOf(*selected->function);
        INFO(listingOf(names));
        CHECK_FALSE(
            std::ranges::search(
                names, std::to_array({ std::string_view { "OrrX" }, CompareAndSwaps[width.lseColumn] }))
                .empty());
        auto loop = std::vector<Mnemonic> {};
        if (width.bytes < 4)
            loop.push_back(Mnemonic::UbfmW);
        std::ranges::copy(std::to_array({ width.exclusiveLoad,
                                          width.bytes == 8 ? Mnemonic::SubsX : Mnemonic::SubsW,
                                          Mnemonic::BCond,
                                          Mnemonic::Clrex,
                                          Mnemonic::B,
                                          width.exclusiveStore,
                                          Mnemonic::CbnzW }),
                          std::back_inserter(loop));
        CHECK(mnemonicsOf(loopOf(Pseudo::ExclusiveCompareExchange,
                                 { general(GeneralRegister::X3),
                                   general(GeneralRegister::X0),
                                   general(GeneralRegister::X1),
                                   general(GeneralRegister::X2),
                                   immediate(static_cast<int64_t>(width.bytes)),
                                   addressIn(GeneralRegister::X0) }))
              == loop);
    }
}

TEST_CASE("Arm64Atomics.alignmentCheckAddsTheOffsetsLowBits")
{
    // checkAlignment() tests the effective address's low bits, as a host that runs no arm64 code checks it:
    // the offset's low bits added to the index at W width where they are not zero (add #low), the sum's low
    // bits tested (ands wzr, #span-1), and a trap of UnalignedAtomic where any is set. A byte is always
    // aligned.
    struct Row
    {
        std::string_view instruction; ///< A load of a dynamic address.
        std::string_view value;       ///< Its result type.
        uint64_t offset;              ///< Its offset immediate.
        uint64_t span;                ///< Its width.
    };
    auto const immediateOf = [](MachineOperand const& operand) {
        return std::get<Immediate>(operand).value;
    };
    for (auto const& row: std::to_array<Row>({
             { "i32.atomic.load", "i32", 0, 4 },
             { "i32.atomic.load", "i32", 4, 4 },
             { "i32.atomic.load", "i32", 6, 4 },
             { "i32.atomic.load16_u", "i32", 1, 2 },
             { "i64.atomic.load", "i64", 4, 8 },
             { "i64.atomic.load", "i64", 16, 8 },
             { "i32.atomic.load8_u", "i32", 3, 1 },
         }))
    {
        CAPTURE(row.instruction, row.offset);
        auto const bytes = arm64::testing::bytesOf(std::format(
            "(module (memory 1 1 shared) (func (param i32) (result {}) ({} offset={} (local.get 0))))",
            row.value,
            row.instruction,
            row.offset));
        auto const selected = arm64::testing::selectOf(bytes, threadsFor({}));
        auto const instructions = arm64::testing::instructionsOf(*selected->function);
        auto names = std::vector<std::string_view> {};
        for (auto const& instruction: instructions)
            names.push_back(instruction.name);
        INFO(listingOf(names));
        auto const named = [&](std::string_view name) {
            return instructions
                   | std::views::filter([name](auto const& instruction) { return instruction.name == name; });
        };
        auto const low = row.offset % row.span;
        auto const adds = std::ranges::to<std::vector>(named("AddImmediateW"));
        CHECK(adds.size() == (low != 0 ? 1U : 0U));
        for (auto const& add: adds)
            CHECK(immediateOf(add.operands[2]) == static_cast<int64_t>(low));
        auto const tests = std::ranges::to<std::vector>(named("AndsImmediateW"));
        REQUIRE(tests.size() == (row.span > 1 ? 1U : 0U));
        for (auto const& test: tests)
            CHECK(immediateOf(test.operands[2]) == static_cast<int64_t>(row.span - 1));
        auto const unalignedTraps = std::ranges::count_if(named("TrapIf"), [&](auto const& trap) {
            return immediateOf(trap.operands[1])
                   == static_cast<int64_t>(std::to_underlying(isoline::runtime::TrapCode::UnalignedAtomic));
        });
        CHECK(unalignedTraps == (row.span > 1 ? 1 : 0));
    }
}

TEST_CASE("Contract.Arm64Atomics.operationFormsOfACompareExchange", "[.contract]")
{
    // A compare-exchange has no read-modify-write forms: its row would lie one past AtomicOperationTable's
    // end.
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = arm64::atomicOperationForms(AtomicOperation::CompareExchange);
    FAIL("SURVIVED: the read-modify-write forms of a compare-exchange");
}

TEST_CASE("Arm64Expansion.exclusiveLoopRowsHoldTheirSteps")
{
    // Every exclusive loop's steps hold one ldaxr, then one stlxr, then the branch that tries again where the
    // store failed.
    for (auto const& row: arm64::ExclusiveLoopTable)
    {
        INFO(std::to_underlying(row.pseudo));
        using isoline::compiler::machine::ExpansionAccess;
        using isoline::compiler::machine::ExpansionStep;
        using isoline::compiler::machine::ExpansionStepKind;
        auto const steps = row.used();
        CHECK(std::ranges::count(steps, ExpansionAccess::LoadExclusive, &ExpansionStep::access) == 1);
        CHECK(std::ranges::count(steps, ExpansionAccess::StoreExclusive, &ExpansionStep::access) == 1);
        auto const load = std::ranges::find(steps, ExpansionAccess::LoadExclusive, &ExpansionStep::access);
        auto const store =
            std::ranges::find(load, steps.end(), ExpansionAccess::StoreExclusive, &ExpansionStep::access);
        REQUIRE(store != steps.end());
        CHECK(std::ranges::find(store, steps.end(), ExpansionStepKind::BranchTo, &ExpansionStep::kind)
              != steps.end());
    }
}
