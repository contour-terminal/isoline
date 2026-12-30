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
#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::MachineOperand;
    using machine::RegisterName;
    using machine::RegisterOperand;

    /// The value an LL/SC loop stores, or a compare-exchange's wrapped expected value: x16.
    constexpr auto LoopValue = FirstScratch;

    /// The status stlxr writes, 0 on success: w17.
    constexpr auto LoopStatus = SecondScratch;

    [[nodiscard]] MachineOperand reg(GeneralRegister general) noexcept
    {
        return RegisterOperand { .name = RegisterName::of(physical(general)) };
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

    /// What an LL/SC loop's slots are (machine/ExpansionInterpreter.hpp's trait): the pseudo's operands, x16
    /// and w17 its scratch registers, the zero register, its width's compare top bit, and its forms by its
    /// width and operation (none for a compare-exchange): a form's own Mnemonic, or the one its ExclusiveForm
    /// takes from AtomicWidthTable and AtomicOperationTable.
    class ExclusiveLoopTrait
    {
      public:
        ExclusiveLoopTrait(std::span<MachineOperand const> operands,
                           AtomicWidthForms const& width,
                           std::optional<binary::AtomicOperation> const& operation) noexcept:
            _operands { operands },
            _width { &width },
            // The operation's row, not the optional itself: GCC 14 at -O3 reports a compare-exchange's
            // empty optional copied here as maybe-uninitialized.
            _operationForms { operation ? &atomicOperationForms(*operation) : nullptr }
        {
        }

        [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

        [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
        {
            ISOLINE_PRECONDITION(role == machine::ExpansionRole::Scratch && index < 2); // its scratch alone
            return reg(index == 0 ? LoopValue : LoopStatus);
        }

        [[nodiscard]] MachineOperand zero() const noexcept { return reg(GeneralRegister::Zero); }

        [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
        {
            // ExclusiveImmediate::CompareTopBit, the only one.
            ISOLINE_PRECONDITION(static_cast<ExclusiveImmediate>(which) == ExclusiveImmediate::CompareTopBit);
            return _width->zeroExtendTopBit;
        }

        /// @return The Mnemonic of @p form.
        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            if (!machine::isExpansionTableForm(form))
                return static_cast<Mnemonic>(form);
            auto const isDoubleword = _width->registers == OperandWidth::X64;
            switch (static_cast<ExclusiveForm>(form - machine::ExpansionTableFormBase))
            {
                case ExclusiveForm::Load: return _width->exclusiveLoad;
                case ExclusiveForm::Store: return _width->exclusiveStore;
                case ExclusiveForm::Compare: return isDoubleword ? Mnemonic::SubsX : Mnemonic::SubsW;
                case ExclusiveForm::Operation: {
                    ISOLINE_PRECONDITION(_operationForms != nullptr); // a read-modify-write's
                    auto const step =
                        isDoubleword ? _operationForms->exclusiveX : _operationForms->exclusiveW;
                    ISOLINE_INVARIANT(step.has_value()); // ExclusiveLoop::Operation: not an exchange
                    return *step;
                } // uncovered(case-return-brace)
            }
            ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch)
            return Mnemonic::Brk;     // uncovered(exhaustive-switch)
        }

      private:
        std::span<MachineOperand const> _operands;
        AtomicWidthForms const* _width;
        AtomicOperationForms const* _operationForms; ///< The operation's forms; none for a compare-exchange.
    };

    /// The loop @p pseudo of @p operands expands into: by its operation (an exchange stores its operand as it
    /// is) or by its width (a narrow compare-exchange wraps the expected value first).
    [[nodiscard]] ExclusiveLoop exclusiveLoopOf(Pseudo pseudo,
                                                AtomicWidthForms const& width,
                                                std::optional<binary::AtomicOperation> operation) noexcept
    {
        if (pseudo == Pseudo::ExclusiveReadModifyWrite)
            return operation == binary::AtomicOperation::Exchange ? ExclusiveLoop::Exchange
                                                                  : ExclusiveLoop::Operation;
        return width.zeroExtendTopBit != 0 ? ExclusiveLoop::NarrowCompare : ExclusiveLoop::Compare;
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

void expandExclusiveLoop(IAssembler& assembler, Pseudo pseudo, std::span<MachineOperand const> operands)
{
    // Operands: the result, the address, the value or expected value, the operation or replacement, the width
    // and the memory operand.
    Require((pseudo == Pseudo::ExclusiveReadModifyWrite || pseudo == Pseudo::ExclusiveCompareExchange)
            && operands.size() == 6);
    auto const& width =
        atomicWidthForms(static_cast<uint64_t>(std::get<machine::Immediate>(operands[4]).value));
    auto const operation = pseudo == Pseudo::ExclusiveReadModifyWrite
                               ? std::optional { static_cast<binary::AtomicOperation>(
                                     std::get<machine::Immediate>(operands[3]).value) }
                               : std::nullopt;
    auto const trait = ExclusiveLoopTrait { operands, width, operation };
    machine::visitIndexed<ExclusiveLoopTable.size()>(
        std::to_underlying(exclusiveLoopOf(pseudo, width, operation)),
        [&]<std::size_t Row>() { expandCompiled<ExclusiveLoopSteps<Row>>(assembler, trait); });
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
