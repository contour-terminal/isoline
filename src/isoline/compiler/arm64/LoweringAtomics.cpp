// SPDX-License-Identifier: Apache-2.0
// arm64's atomics (P21 Task 17): the selection-time sequences of Lowering.hpp's atomics section, the LL/SC
// loops' expansion after register allocation, and the check of the emitted code that no exclusive pair holds
// anything but its loop's own instructions.
#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::RegisterClass;
    using machine::RegisterName;
    using machine::RegisterOperand;
    using machine::VirtualRegister;

    /// The value an LL/SC loop stores, or a compare-exchange's wrapped expected value: x16.
    constexpr auto LoopValue = FirstScratch;

    /// The status stlxr writes, 0 on success: w17.
    constexpr auto LoopStatus = SecondScratch;

    [[nodiscard]] MachineOperand immediate(int64_t value) noexcept
    {
        return machine::Immediate { .value = value };
    }

    [[nodiscard]] MachineOperand reg(GeneralRegister general) noexcept
    {
        return RegisterOperand { .name = RegisterName::of(physical(general)) };
    }

    /// The zero register, read or written (a comparison's discarded result).
    [[nodiscard]] MachineOperand zeroRegister(machine::OperandRole role) noexcept
    {
        return RegisterOperand { .name = RegisterName::of(physical(GeneralRegister::Zero)), .role = role };
    }

    /// The [Xn] of @p access, a fault site where it may fault: the countdown named to the block's trap sites
    /// recorded with it (Writer::trapCountdownName()), as a plain access's (indexedAccess()).
    [[nodiscard]] MachineOperand accessOf(Writer const& writer, AtomicAccess const& access)
    {
        auto operand = std::get<MemoryOperand>(writer.at(access.address));
        if (access.faultMode == FaultMode::MayFault)
        {
            operand.faultMode = FaultMode::MayFault;
            operand.memory = access.memory;
            operand.countdown = writer.trapCountdownName();
        }
        return operand;
    }

    /// The row of read-modify-write operation @p operation in AtomicOperationTable: Add is its first.
    [[nodiscard]] std::size_t operationIndexOf(binary::AtomicOperation operation) noexcept
    {
        return std::to_underlying(operation) - std::to_underlying(binary::AtomicOperation::Add);
    }

    static_assert(
        [] {
            for (auto const index: std::views::iota(std::size_t { 0 }, AtomicOperationTable.size()))
                if (std::to_underlying(AtomicOperationTable[index].operation)
                    != std::to_underlying(binary::AtomicOperation::Add) + index)
                    return false;
            return AtomicOperationTable.back().operation == binary::AtomicOperation::Exchange;
        }(),
        "AtomicOperationTable must hold one row per read-modify-write operation, Add to Exchange, in order");

    static_assert(
        [] {
            for (auto const index: std::views::iota(std::size_t { 0 }, AtomicWidthTable.size()))
                if (AtomicWidthTable[index].bytes != std::size_t { 1 } << index)
                    return false;
            return AtomicWidthTable.size() == 4;
        }(),
        "AtomicWidthTable must hold the widths 1, 2, 4 and 8, in order");

    /// Whether an instruction may stand inside an exclusive pair, as its LL/SC loop's own.
    enum class ExclusiveRole : uint8_t
    {
        Outside,  ///< Never inside a pair: a load, a store, a call, any other branch, any other row.
        Opens,    ///< ldaxr: the pair's start.
        Closes,   ///< stlxr: the pair's end.
        Within,   ///< The loops' operations, their compare and its conditional branch.
        Abandons, ///< clrex: the compare-exchange's mismatch exit, which clears the monitor and then Leaves.
        Leaves,   ///< b: only right after Abandons, out of the pair; the words after it are the pair's still,
                  ///< reached by the conditional branch with the monitor open.
    };

    /// One row of the instructions an exclusive pair admits.
    struct ExclusiveRoleRow
    {
        Mnemonic mnemonic;  ///< The row.
        ExclusiveRole role; ///< What it may do in a pair.
    };

    /// Every row that opens, closes or may stand inside an exclusive pair: what expandExclusiveLoop() emits
    /// between ldaxr and stlxr, and nothing else.
    constexpr auto ExclusiveRoleTable = std::to_array<ExclusiveRoleRow>({
        { .mnemonic = Mnemonic::LdaxrB, .role = ExclusiveRole::Opens },
        { .mnemonic = Mnemonic::LdaxrH, .role = ExclusiveRole::Opens },
        { .mnemonic = Mnemonic::LdaxrW, .role = ExclusiveRole::Opens },
        { .mnemonic = Mnemonic::LdaxrX, .role = ExclusiveRole::Opens },
        { .mnemonic = Mnemonic::StlxrB, .role = ExclusiveRole::Closes },
        { .mnemonic = Mnemonic::StlxrH, .role = ExclusiveRole::Closes },
        { .mnemonic = Mnemonic::StlxrW, .role = ExclusiveRole::Closes },
        { .mnemonic = Mnemonic::StlxrX, .role = ExclusiveRole::Closes },
        { .mnemonic = Mnemonic::AddW, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::AddX, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::SubW, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::SubX, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::AndW, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::AndX, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::OrrW, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::OrrX, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::EorW, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::EorX, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::SubsW, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::SubsX, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::BCond, .role = ExclusiveRole::Within },
        { .mnemonic = Mnemonic::Clrex, .role = ExclusiveRole::Abandons },
        { .mnemonic = Mnemonic::B, .role = ExclusiveRole::Leaves },
    });

    /// What @p mnemonic may do in an exclusive pair.
    [[nodiscard]] ExclusiveRole exclusiveRoleOf(Mnemonic mnemonic) noexcept
    {
        auto const found = std::ranges::find(ExclusiveRoleTable, mnemonic, &ExclusiveRoleRow::mnemonic);
        return found == ExclusiveRoleTable.end() ? ExclusiveRole::Outside : found->role;
    }

    /// What @p word may do in an exclusive pair, by the row it decodes to.
    [[nodiscard]] ExclusiveRole exclusiveRoleOfWord(uint32_t word) noexcept
    {
        // A word of no row (data, say) is no loop's own: Outside.
        return mnemonicOfWord(word).transform(exclusiveRoleOf).value_or(ExclusiveRole::Outside);
    }

    /// Whether @p word opens or closes an exclusive pair: an ldaxr's or an stlxr's pattern; Outside for any
    /// other word.
    [[nodiscard]] ExclusiveRole pairEndOfWord(uint32_t word) noexcept
    {
        for (auto const& row: ExclusiveRoleTable)
        {
            auto const& pattern = RowPatterns[std::to_underlying(row.mnemonic)];
            if ((row.role == ExclusiveRole::Opens || row.role == ExclusiveRole::Closes)
                && (word & pattern.mask) == pattern.value)
                return row.role;
        }
        return ExclusiveRole::Outside;
    }

    /// Where the b in @p word at byte @p at lands, in bytes from the code's start: its imm26 counts words.
    [[nodiscard]] int64_t branchTargetOf(uint32_t word, std::size_t at) noexcept
    {
        constexpr auto Immediate26Shift = 6U; // the bits above imm26, shifted out and back to sign-extend it
        constexpr auto WordBytes = int64_t { 4 };
        auto const words = static_cast<int32_t>(word << Immediate26Shift) >> Immediate26Shift;
        return static_cast<int64_t>(at) + (int64_t { words } * WordBytes);
    }

    /// A b leaving an open pair: where it stands and where it lands.
    struct PairExit
    {
        std::size_t at = 0; ///< The b's offset.
        int64_t target = 0; ///< Its target's offset.
    };

    /// The LL/SC read-modify-write loop: ldaxr into the result, the operation into x16 (the operand itself
    /// for an exchange), stlxr of x16 with its status in w17, and back while it failed.
    void expandReadModifyWrite(IAssembler& assembler, std::span<MachineOperand const> operands)
    {
        Require(operands.size() == 6);
        auto const& result = operands[0];
        auto const& memory = operands[5];
        auto const& value = operands[2];
        auto const operation =
            static_cast<binary::AtomicOperation>(std::get<machine::Immediate>(operands[3]).value);
        auto const& forms =
            atomicWidthForms(static_cast<uint64_t>(std::get<machine::Immediate>(operands[4]).value));
        auto const& row = atomicOperationForms(operation);
        auto const step = forms.registers == OperandWidth::X64 ? row.exclusiveX : row.exclusiveW;
        auto const loop = assembler.label();
        assembler.bind(loop);
        assembler.emit(forms.exclusiveLoad, std::to_array({ result, memory }));
        auto stored = value;
        if (step)
        {
            assembler.emit(*step, std::to_array({ reg(LoopValue), result, value }));
            stored = reg(LoopValue);
        }
        assembler.emit(forms.exclusiveStore, std::to_array({ reg(LoopStatus), stored, memory }));
        assembler.branchTo(Mnemonic::CbnzW,
                           std::to_array({ reg(LoopStatus), MachineOperand { machine::LabelOperand {} } }),
                           loop);
    }

    /// The LL/SC compare-exchange loop: the expected value wrapped to the width into x16 (uxtb, uxth), then
    /// ldaxr into the result and its compare with x16; on a match stlxr of the replacement with its status
    /// in w17, and back while it failed; on a mismatch clrex, for the monitor the ldaxr left open, and out.
    /// The match branches over the mismatch exit, so that a success runs no clrex and no branch past it.
    void expandCompareExchange(IAssembler& assembler, std::span<MachineOperand const> operands)
    {
        Require(operands.size() == 6);
        auto const& result = operands[0];
        auto const& memory = operands[5];
        auto const& expected = operands[2];
        auto const& replacement = operands[3];
        auto const& forms =
            atomicWidthForms(static_cast<uint64_t>(std::get<machine::Immediate>(operands[4]).value));
        auto const isDoubleword = forms.registers == OperandWidth::X64;
        auto compared = expected;
        if (forms.zeroExtendTopBit != 0)
        {
            assembler.emit(
                Mnemonic::UbfmW,
                std::to_array({ reg(LoopValue), expected, immediate(0), immediate(forms.zeroExtendTopBit) }));
            compared = reg(LoopValue);
        }
        auto const loop = assembler.label();
        auto const store = assembler.label();
        auto const exit = assembler.label();
        assembler.bind(loop);
        assembler.emit(forms.exclusiveLoad, std::to_array({ result, memory }));
        assembler.emit(isDoubleword ? Mnemonic::SubsX : Mnemonic::SubsW,
                       std::to_array({ reg(GeneralRegister::Zero), result, compared }));
        // b.eq: Equal is condition 0, as eq's encoding is, so its operand is the immediate 0.
        assembler.branchTo(Mnemonic::BCond,
                           std::to_array({ immediate(std::to_underlying(ConditionCode::Equal)),
                                           MachineOperand { machine::LabelOperand {} } }),
                           store);
        assembler.emit(Mnemonic::Clrex, std::span<MachineOperand const> {});
        assembler.branchTo(Mnemonic::B, std::to_array({ MachineOperand { machine::LabelOperand {} } }), exit);
        assembler.bind(store);
        assembler.emit(forms.exclusiveStore, std::to_array({ reg(LoopStatus), replacement, memory }));
        assembler.branchTo(Mnemonic::CbnzW,
                           std::to_array({ reg(LoopStatus), MachineOperand { machine::LabelOperand {} } }),
                           loop);
        assembler.bind(exit);
    }
} // namespace

AtomicWidthForms const& atomicWidthForms(uint64_t bytes) noexcept
{
    ISOLINE_PRECONDITION(std::has_single_bit(bytes) && bytes <= 8);
    return AtomicWidthTable[static_cast<std::size_t>(std::countr_zero(bytes))];
}

AtomicOperationForms const& atomicOperationForms(binary::AtomicOperation operation) noexcept
{
    auto const index = operationIndexOf(operation);
    // Judged by the out-of-process death tests (Contract.Arm64Atomics.*): an operation past the table aborts.
    ISOLINE_PRECONDITION(operation >= binary::AtomicOperation::Add && index < AtomicOperationTable.size());
    return AtomicOperationTable[index];
}

void checkAlignment(Writer const& writer, VirtualRegister index, uint64_t offset, uint64_t span)
{
    Require(std::has_single_bit(span) && span <= 8);
    if (span == 1)
        return;
    // (index + offset) mod span is (index + offset mod span) mod span: the offset's low bits alone are added,
    // at W width, whose low bits an X index shares.
    auto const mask = span - 1;
    auto tested = index;
    if (auto const low = offset & mask; low != 0)
    {
        tested = writer.create(RegisterClass::General);
        writer.emit(
            Mnemonic::AddImmediateW,
            { writer.def(tested), writer.use(index), immediate(static_cast<int64_t>(low)), immediate(0) });
    }
    writer.emit(Mnemonic::AndsImmediateW,
                { zeroRegister(machine::OperandRole::Def),
                  writer.use(tested),
                  immediate(static_cast<int64_t>(mask)) });
    trapIf(writer, ConditionCode::NotEqual, runtime::TrapCode::UnalignedAtomic);
}

void atomicLoad(Writer const& writer, AtomicAccess const& access, VirtualRegister result)
{
    writer.emit(atomicWidthForms(access.bytes).acquireLoad, { writer.def(result), accessOf(writer, access) });
}

void atomicStore(Writer const& writer, AtomicAccess const& access, VirtualRegister value)
{
    writer.emit(atomicWidthForms(access.bytes).releaseStore, { writer.use(value), accessOf(writer, access) });
}

void atomicReadModifyWrite(Writer const& writer,
                           AtomicAccess const& access,
                           binary::AtomicOperation operation,
                           AtomicInstructions instructions,
                           VirtualRegister value,
                           VirtualRegister result)
{
    auto const& forms = atomicWidthForms(access.bytes);
    if (instructions == AtomicInstructions::Exclusive)
    {
        writer.emit(Pseudo::ExclusiveReadModifyWrite,
                    { writer.early(result),
                      writer.use(access.address),
                      writer.use(value),
                      immediate(std::to_underlying(operation)),
                      immediate(static_cast<int64_t>(access.bytes)),
                      accessOf(writer, access) });
        return;
    }
    auto const& row = atomicOperationForms(operation);
    auto const isDoubleword = forms.registers == OperandWidth::X64;
    auto operand = value;
    if (row.lseTransform)
    {
        // −v is sub from the zero register, ~v orn of it: the low bytes a narrow form takes are those of the
        // full-width result.
        operand = writer.create(RegisterClass::General);
        writer.emit((*row.lseTransform)[isDoubleword ? 1 : 0],
                    { writer.def(operand), zeroRegister(machine::OperandRole::Use), writer.use(value) });
    }
    writer.emit(row.lse[static_cast<std::size_t>(std::countr_zero(access.bytes))],
                { writer.use(operand), writer.def(result), accessOf(writer, access) });
}

void atomicCompareExchange(Writer const& writer,
                           AtomicAccess const& access,
                           AtomicInstructions instructions,
                           VirtualRegister expected,
                           VirtualRegister replacement,
                           VirtualRegister result)
{
    auto const& forms = atomicWidthForms(access.bytes);
    if (instructions == AtomicInstructions::Exclusive)
    {
        writer.emit(Pseudo::ExclusiveCompareExchange,
                    { writer.early(result),
                      writer.use(access.address),
                      writer.use(expected),
                      writer.use(replacement),
                      immediate(static_cast<int64_t>(access.bytes)),
                      accessOf(writer, access) });
        return;
    }
    // casal compares memory with its first register's low bytes and leaves in it what memory held: a copy of
    // the expected value, which becomes the result.
    writer.emit(Mnemonic::OrrX,
                { writer.def(result), zeroRegister(machine::OperandRole::Use), writer.use(expected) });
    writer.emit(forms.compareAndSwap,
                { writer.useDef(result), writer.use(replacement), accessOf(writer, access) });
}

void expandExclusiveLoop(IAssembler& assembler, Pseudo pseudo, std::span<MachineOperand const> operands)
{
    Require(pseudo == Pseudo::ExclusiveReadModifyWrite || pseudo == Pseudo::ExclusiveCompareExchange);
    if (pseudo == Pseudo::ExclusiveReadModifyWrite)
        expandReadModifyWrite(assembler, operands);
    else
        expandCompareExchange(assembler, operands);
}

std::expected<void, ExclusivePairFailure> verifyExclusivePairs(std::span<uint8_t const> code)
{
    return verifyExclusivePairs(code, [](std::size_t) { return std::optional<int64_t> {}; });
}

std::expected<void, ExclusivePairFailure> verifyExclusivePairs(
    std::span<uint8_t const> code, std::function<std::optional<int64_t>(std::size_t)> const& targetOf)
{
    constexpr auto WordBytes = std::size_t { 4 };
    auto open = std::optional<uint64_t> {};
    auto isAbandoned = false; // the word before was an open pair's clrex, so this one must leave
    // The open pair's b with the nearest forward target: it must land beyond the stlxr that closes the pair,
    // which is not known until then. A backward one is judged at once.
    auto nearestExit = std::optional<PairExit> {};
    for (auto const offset: std::views::iota(std::size_t { 0 }, code.size() / WordBytes))
    {
        auto const at = offset * WordBytes;
        auto const word = uint32_t { code[at] } | (uint32_t { code[at + 1] } << 8U)
                          | (uint32_t { code[at + 2] } << 16U) | (uint32_t { code[at + 3] } << 24U);
        // Outside a pair only an ldaxr or an stlxr matters: their rows' patterns alone are matched, so that
        // the whole decode runs only within a pair.
        auto const role = open ? exclusiveRoleOfWord(word) : pairEndOfWord(word);
        auto const failure = std::unexpected { ExclusivePairFailure { .offset = at } };
        if (isAbandoned != (role == ExclusiveRole::Leaves))
            return failure;
        isAbandoned = role == ExclusiveRole::Abandons;
        switch (role)
        {
            case ExclusiveRole::Opens:
                if (open)
                    return failure;
                open = at;
                break;
            case ExclusiveRole::Closes:
                if (!open)
                    return failure;
                if (nearestExit && std::cmp_less_equal(nearestExit->target, at))
                    return std::unexpected { ExclusivePairFailure { .offset = nearestExit->at } };
                open.reset();
                nearestExit.reset();
                break;
            case ExclusiveRole::Leaves: {
                // Out of the pair: before its ldaxr, or beyond its stlxr. Landing inside it would run the
                // pair's rest with the monitor cleared, where the stlxr always fails and the loop never ends.
                auto const target = targetOf(at).value_or(branchTargetOf(word, at));
                if (std::cmp_greater_equal(target, *open) && std::cmp_less_equal(target, at))
                    return failure;
                if (std::cmp_greater(target, at) && (!nearestExit || target < nearestExit->target))
                    nearestExit = PairExit { .at = at, .target = target };
                break;
            }
            case ExclusiveRole::Within:
            case ExclusiveRole::Abandons: break;
            case ExclusiveRole::Outside:
                if (open)
                    return failure;
                break;
        }
    }
    if (open)
        return std::unexpected { ExclusivePairFailure { .offset = *open } };
    return {};
}

} // namespace isoline::compiler::arm64
