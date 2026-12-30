// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's pseudo-instruction bodies as post-allocation steps (#528's E8, machine/ExpansionSteps.hpp), rows of
// ExpansionRows.def: the LL/SC retry loops of the exclusive read-modify-write and compare-exchange (P21 Task
// 17), which the register allocator sees as one instruction each, the traps that name their subject
// (TrapIfSubject, TrapIfZeroSubject; #541's E21: their sites out-of-line sections), and the traps and the
// switch
// (#541's L1) with the shared trap site they branch to (TrapSiteBody), and the polls with their slow paths
// (#541's L2). The loops' forms come of
// the pseudo's width and operation immediates through AtomicWidthTable and AtomicOperationTable
// (ExclusiveForm), so no row names a width; expandSteps() interprets them, and verifyExclusivePairs() still
// checks the code they make.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/HostAdapterTable.hpp>
#include <isoline/compiler/machine/Routines.hpp>

namespace isoline::compiler::arm64
{

/// A form of an exclusive loop's table (machine::expansionTableForm()): chosen by its pseudo's width
/// (immediate 4) and, for a read-modify-write, its operation (immediate 3).
enum class ExclusiveForm : uint8_t
{
    Load,      ///< The width's ldaxr (AtomicWidthForms::exclusiveLoad).
    Store,     ///< Its stlxr (AtomicWidthForms::exclusiveStore).
    Operation, ///< The operation at the width's registers (AtomicOperationForms::exclusiveW, exclusiveX).
    Compare,   ///< subs at the width's registers: a compare-exchange's compare of what it read.
};

/// An immediate of an exclusive loop's table (machine::ExpansionSlot::TableImmediate).
enum class ExclusiveImmediate : uint8_t
{
    CompareTopBit, ///< The top bit a narrow compare keeps (AtomicWidthForms::zeroExtendTopBit: uxtb's 7).
};

/// Which loop an exclusive pseudo expands into, by its operands.
enum class ExclusiveLoop : uint8_t
{
    Operation,     ///< A read-modify-write of an operation: the operation's result stored.
    Exchange,      ///< An exchange: the operand stored as it is.
    Compare,       ///< A compare-exchange of a word or a doubleword: the expected value compared as it is.
    NarrowCompare, ///< A compare-exchange of a byte or a halfword: the expected value wrapped to it first.
};

/// An immediate of a trap site's table (machine::ExpansionSlot::TableImmediate), computed of its pseudo's
/// code.
enum class TrapSiteImmediate : uint8_t
{
    PendingWordLow,  ///< PendingAbrupt's first word's low halfword (machine::pendingTrapWord()), its subject
                     ///< present.
    PendingWordHigh, ///< Its high halfword.
    /// PendingAbrupt's first word of a shared trap site's code, no subject present (TrapSiteBody, #541's L1):
    /// one halfword (Arm64Expansion.absentPendingWordsAreOneHalfword).
    PendingWordAbsent,
};

/// A form of a trap's table (machine::expansionTableForm()), chosen by its pseudo's operands (#541's L1).
enum class TrapForm : uint8_t
{
    ZeroTest, ///< TrapIfZero's cbz at its register's width (its immediate 2): cbz w or cbz x.
};

/// A form of a switch's table, chosen by its count of targets (its immediate 1, #541's L1): the instructions
/// that make the count in x17, as expandConstant() synthesizes it (synthesizeConstant(), of 32 bits).
enum class SwitchForm : uint8_t
{
    CountFirst,  ///< Its first instruction: movz, movn or orr.
    CountSecond, ///< Its second, where it takes two (machine::ExpansionFact::SwitchCountWide): movk.
};

/// An operand of a switch's table (machine::ExpansionSlot::TableOperand), made of its count or its
/// registers.
enum class SwitchOperand : uint8_t
{
    CountFirstValue,  ///< The count's first instruction's second operand: a halfword, or the zero register.
    CountFirstShift,  ///< Its third: a halfword's shift in halfwords, or the logical immediate.
    CountSecondValue, ///< The second instruction's second operand.
    CountSecondShift, ///< Its third.
    /// The jump table's entry [x17, w16, uxtw #2]: the target's 32-bit displacement from the table.
    Entry,
};

/// An immediate of a poll's table (machine::ExpansionSlot::TableImmediate), computed of its pseudo's site
/// (#541's L2).
enum class PollImmediate : uint8_t
{
    Site, ///< Its runtime::PollSite: PollSlow's word.
};

/// An operand of a poll's table (machine::ExpansionSlot::TableOperand), made of its registers.
enum class PollOperand : uint8_t
{
    StepWord,      ///< The interrupter's step word, [flag]: at a Poll's flag operand's register.
    InterruptByte, ///< The step word's interrupt byte, [x16, #7]: at the address a stored poll loaded.
};

/// A form of a frame's table (#541's L3, FrameRows.def): the first instruction that makes a number past what
/// an arithmetic immediate reaches in x17, as expandConstant() synthesizes it (synthesizeConstant()).
enum class FrameForm : uint8_t
{
    CostFirst,  ///< The frame's cost's: movz, movn or orr.
    FrameFirst, ///< The frame's bytes'.
};

/// A form of a stack allocation's table (Pseudo::AllocateStack's and the frame's own), past FrameForm's.
enum class AllocationForm : uint8_t
{
    PagesFirst = 0x10, ///< The first instruction that makes the probe's count of pages in x17.
};

/// An immediate of a frame's table, computed of the function's frame and hardening.
enum class FrameImmediate : uint8_t
{
    Signing,    ///< The frame description's ReturnAddressSigning.
    EntrySite,  ///< runtime::PollSite::FunctionEntry: the entry poll's PollSlow word.
    PoppedLow,  ///< The low halfword of the bytes a return pops.
    PoppedHigh, ///< Their high halfword.
};

/// An operand of a frame's table: a memory operand of its fixed registers, or a synthesized instruction's.
enum class FrameOperand : uint8_t
{
    PushRecord,      ///< [sp, #-pushed]!: the frame record's push with the save area.
    PushedRecord,    ///< [sp], #pushed: its pop.
    PushKept,        ///< [sp, #-kept]!: the entry poll's slow path's own frame record.
    KeptRecord,      ///< [sp], #kept: its pop.
    AtInterruptByte, ///< [x16, #7]: the interrupt byte of the step word whose address the entry poll loaded.
    ContextSlot,     ///< [x29, #slot]: the frame's context slot (contextSlot()).
    CostFirstValue,  ///< The cost's first instruction's second operand.
    CostFirstShift,  ///< Its third.
    FrameFirstValue, ///< The frame's bytes' first instruction's second operand.
    FrameFirstShift, ///< Its third.
};

/// An operand of a stack allocation's table, past FrameOperand's.
enum class AllocationOperand : uint8_t
{
    PagesFirstValue = 0x10, ///< The page count's first instruction's second operand.
    PagesFirstShift,        ///< Its third.
    AtAddress,              ///< [x16]: the page the probe touches.
};

/// A form of a stack parameter's load (Pseudo::LoadIncoming*).
enum class IncomingForm : uint8_t
{
    Load, ///< Its slot class's: ldr x, ldr d or ldr q.
};

/// An immediate of a stack parameter's load, of its slot's offset from sp.
enum class IncomingImmediate : uint8_t
{
    Low,  ///< Its low halfword, where its address is made whole.
    High, ///< Its bits from 12 on where the address is made in two parts, its high halfword where it is made
          ///< whole.
};

/// An operand of a stack parameter's load.
enum class IncomingOperand : uint8_t
{
    Slot, ///< Its slot: [sp, #offset], [x16, #low] or [x16].
};

/// A form of a constant's table (Pseudo::MoveConstant): its synthesis' instructions.
enum class ConstantForm : uint8_t
{
    First, ///< The first: movz, movn or orr.
    Rest,  ///< Every other: movk, at the constant's width.
};

/// An operand of a constant's table.
enum class ConstantOperand : uint8_t
{
    FirstValue, ///< The first instruction's second operand: a halfword, or the zero register.
    FirstShift, ///< Its third: the halfword's shift, or the logical immediate.
};

/// A form of a call's table (#541's L4), an element's (its trait's elementForm()).
enum class CallForm : uint8_t
{
    LoadSlot,  ///< The load of an element's type's slot: ldr x, d or q.
    StoreSlot, ///< Its store: str x, d or q.
    LoadCell,  ///< The load of an element from its cell, at its type's own width.
    StoreCell, ///< Its store, at its type's own width.
    ExitFirst, ///< The first instruction that makes the exit's distance in x16.
};

/// An operand of a call's table: a memory operand of its fixed registers.
enum class CallOperand : uint8_t
{
    /// Past FrameOperand's, which a tail call's trait reads too (#541's L5).
    RowCode = 32,  ///< [x9, #code]: the dispatch row's compiled code, null for a host function's.
    RowContext,    ///< [x9, #context]: its instance's context, or a typed leaf host's record.
    RowAddress,    ///< [x9, #address]: its function's address.
    StubEntry,     ///< [x16, #8 * stub]: the stub's entry in the execution state's table.
    ContextSlot,   ///< [x29, #slot]: the frame's context slot.
    RowTailCode,   ///< [x9, #tailCode]: the row's Dispatched tail entry, null without one (#541's L5).
    PushPointer,   ///< [sp, #-16]!: a tail call's host path's push of the result area's pointer.
    PoppedPointer, ///< [sp], #16: its pop.
};

/// An operand of a tail call's table (#541's L5), past CallOperand's.
enum class TailOperand : uint8_t
{
    CostRegister =
        64,         ///< x15, the cost it hands its callee's tail entry; or x14, the one it gives back itself.
    CostFirstValue, ///< That cost's first instruction's second operand.
    CostFirstShift, ///< Its third.
    FrameRecord,    ///< [x29]: the frame record.
    MoveSource,     ///< [x12, #-16]!: the next pair of stack arguments, from the top down.
    MoveTarget,     ///< [x13, #-16]!: where it moves to.
};

/// A form of a tail call's table.
enum class TailForm : uint8_t
{
    CostFirst, ///< The first instruction that makes the cost it names.
};

/// A part of an element of a host path's lists (machine::ExpansionIteration::Parameters, ResultCells).
enum class CallElement : uint8_t
{
    Value,    ///< The register it is passed in, or for one on the stack the one it goes through: x12, or v16.
    Slot,     ///< Its stack slot, on the stack: from sp, or from x16 past an access's reach.
    SlotHigh, ///< Its slot's offset's bits from 12 on, or, where its address is made whole, its high
              ///< halfword.
    SlotLow,  ///< Its slot's offset's low halfword.
    Cell,     ///< Its cell's first word.
    CellHigh, ///< Its cell's second word.
};

/// A part of an address an element names as a base register moved up by an offset (#541's L5), past
/// CallElement's.
enum class AddressPart : uint8_t
{
    Target = 8, ///< The register it is made in.
    Base,       ///< The register it is from.
    High,       ///< The offset's bits from 12 on, within 16 MiB.
    LowBase,    ///< What its low bits are added to: the target where High was added, else the base.
    Low,        ///< Its low 12 bits.
    LowHalf,    ///< Its low halfword, where it is made whole in x17.
    HighHalf,   ///< Its high halfword.
};

/// A part of the exit a host path records (machine::ExpansionIteration::ExitAddress).
enum class ExitPart : uint8_t
{
    Displacement, ///< Its distance from here, or 0 past adr's reach.
    FirstValue,   ///< The distance's first instruction's second operand, past it.
    FirstShift,   ///< Its third.
    SecondValue,  ///< Its second instruction's halfword.
    SecondShift,  ///< Its shift.
};

/// Which of a pseudo's bodies its operands choose (ExpansionRows.def's Variant): an exclusive loop's
/// ExclusiveLoop, or Only for a pseudo of one body.
namespace expansionVariants
{
    inline constexpr auto Operation = std::to_underlying(ExclusiveLoop::Operation); ///< ExclusiveLoop's.
    inline constexpr auto Exchange = std::to_underlying(ExclusiveLoop::Exchange);   ///< ExclusiveLoop's.
    inline constexpr auto Compare = std::to_underlying(ExclusiveLoop::Compare);     ///< ExclusiveLoop's.
    inline constexpr auto NarrowCompare =
        std::to_underlying(ExclusiveLoop::NarrowCompare); ///< ExclusiveLoop's.
    inline constexpr auto Only = uint8_t { 0 };           ///< The one body of a pseudo of one.
} // namespace expansionVariants

/// One pseudo-instruction's body: its pseudo, which of its bodies it is, and its steps.
struct ExpansionRow
{
    Pseudo pseudo;       ///< The pseudo that expands into it.
    uint8_t variant = 0; ///< Which of its bodies (expansionVariants).
    std::array<machine::ExpansionStep, machine::MaxExpansionSteps> steps {}; ///< Its body; the first count.
    uint8_t count = 0;                                                       ///< How many steps.

    /// @return Its steps.
    [[nodiscard]] constexpr std::span<machine::ExpansionStep const> used() const noexcept
    {
        return std::span { steps }.first(count);
    }
};

/// One exclusive loop: its pseudo and its body.
struct ExclusiveLoopRow
{
    Pseudo pseudo;      ///< The pseudo that expands into it.
    ExclusiveLoop loop; ///< The loop; equal to its index.
    std::array<machine::ExpansionStep, machine::MaxExpansionSteps> steps {}; ///< Its body; the first count.
    uint8_t count = 0;                                                       ///< How many steps.

    /// @return Its steps.
    [[nodiscard]] constexpr std::span<machine::ExpansionStep const> used() const noexcept
    {
        return std::span { steps }.first(count);
    }
};

namespace expansionRows
{
    using machine::DeferredOrder;
    using machine::ExpansionAccess;
    using machine::ExpansionRecord;
    using machine::ExpansionSlot;
    using machine::FunctionLabel;
    using machine::StateField;
    using namespace machine::expansion;

    /// The table form @p form.
    consteval uint16_t table(ExclusiveForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The trap's table form @p form.
    constexpr uint16_t table(TrapForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The switch's table form @p form.
    constexpr uint16_t table(SwitchForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The form @p mnemonic.
    consteval uint16_t form(Mnemonic mnemonic) noexcept
    {
        return std::to_underlying(mnemonic);
    }

    // The pseudo's operands: an exclusive read-modify-write's result, address, value, operation, width and
    // memory operand; a compare-exchange's result, address, expected value, replacement, width and memory.
    inline constexpr auto Result = slot(ExpansionSlot::Operand0); ///< What memory held.
    inline constexpr auto Value = slot(ExpansionSlot::Operand2);  ///< The operand, or the expected value.
    inline constexpr auto Replacement = slot(ExpansionSlot::Operand3); ///< A compare-exchange's replacement.
    inline constexpr auto Memory = slot(ExpansionSlot::Operand5);      ///< [Xn], the access.
    inline constexpr auto LoopValue = slot(ExpansionSlot::Scratch0);   ///< x16: what is stored, or compared.
    inline constexpr auto LoopStatus = slot(ExpansionSlot::Scratch1);  ///< w17: stlxr's status, 0 on success.
    inline constexpr auto Zero = slot(ExpansionSlot::Zero);            ///< The zero register.

    // A subject trap's operands: its condition (TrapIfSubject) or the register it tests (TrapIfZeroSubject),
    // its code, subject, for TrapIfZeroSubject the subject's width, and, where it stores one, countdown; x16
    // its pending word, then a zero-extended subject.
    inline constexpr auto TrapTested = slot(ExpansionSlot::Operand0); ///< b.cond's condition, cbz's register.
    inline constexpr auto TrapSubject = slot(ExpansionSlot::Operand2);   ///< The subject's register.
    inline constexpr auto TrapCountdown = slot(ExpansionSlot::Operand3); ///< The step countdown's, if named.
    inline constexpr auto ZeroTrapCountdown = slot(ExpansionSlot::Operand4); ///< TrapIfZeroSubject's.
    inline constexpr auto PendingScratch = slot(ExpansionSlot::Scratch0);    ///< x16: the pending word.
    /// The pending word's halves.
    inline constexpr auto PendingWordLow =
        tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWordLow));
    inline constexpr auto PendingWordHigh =
        tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWordHigh));
    /// Where the pseudo names the step countdown (its last operand).
    inline constexpr auto Counted = machine::ExpansionFacts { machine::ExpansionFact::CountdownOperand };
    /// Where TrapIfZeroSubject's subject is an I32.
    inline constexpr auto SubjectIsWord = machine::ExpansionFacts { machine::ExpansionFact::WordSubject };

    // A trap's operands (#541's L1): Trap's code; TrapIf's condition, TrapIfZero's tested register (its width
    // its immediate 2) and TrapIfPending's status, each first, then the code and, where the site stores one,
    // the countdown.
    inline constexpr auto TrapSiteCountdown = slot(ExpansionSlot::Operand0); ///< A shared site's countdown.
    /// A shared trap site's pending word.
    inline constexpr auto PendingWordAbsent =
        tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWordAbsent));

    // A switch's operands (index, count, barrier, then the fallback's and each target's label); x17 its
    // count, then its table, x16 its clamped index, then its entry.
    inline constexpr auto SwitchIndex = slot(ExpansionSlot::Operand0); ///< The index, a W register.
    inline constexpr auto SwitchClamped =
        slot(ExpansionSlot::Scratch0);                                 ///< x16: the clamped index, the entry.
    inline constexpr auto SwitchTable = slot(ExpansionSlot::Scratch1); ///< x17: the count, the table.
    /// The count's instructions' operands.
    inline constexpr auto CountFirstValue = tableOperand(std::to_underlying(SwitchOperand::CountFirstValue));
    inline constexpr auto CountFirstShift = tableOperand(std::to_underlying(SwitchOperand::CountFirstShift));
    inline constexpr auto CountSecondValue =
        tableOperand(std::to_underlying(SwitchOperand::CountSecondValue));
    inline constexpr auto CountSecondShift =
        tableOperand(std::to_underlying(SwitchOperand::CountSecondShift));
    /// The jump table's entry of the clamped index.
    inline constexpr auto JumpTableEntry = tableOperand(std::to_underlying(SwitchOperand::Entry));
    /// Where the switch's count takes a second instruction.
    inline constexpr auto CountWide = machine::ExpansionFacts { machine::ExpansionFact::SwitchCountWide };
    /// Where its clamp is followed by its barrier.
    inline constexpr auto Barrier = machine::ExpansionFacts { machine::ExpansionFact::SwitchBarrier };
    /// The adr's displacement: the table starts four words past it (adr, ldrsw, add, br).
    inline constexpr auto TableDisplacement = imm(16);

    // A poll's (#541's L2): its countdown (Poll's and PollCountdown's operand 0), x16 the flag, x17 a stored
    // poll's countdown, its site, the flag, the slow path's registers and their slots, and its facts.
    inline constexpr auto PollCountdown = slot(ExpansionSlot::Operand0);
    inline constexpr auto PollFlag =
        slot(ExpansionSlot::Scratch0); ///< x16: the step word, or its address and its byte.
    inline constexpr auto StoredSteps = slot(ExpansionSlot::Scratch1); ///< x17: the stored countdown.
    inline constexpr auto PollSiteWord = tableImmediate(std::to_underlying(PollImmediate::Site));
    inline constexpr auto StepWord = tableOperand(std::to_underlying(PollOperand::StepWord));
    inline constexpr auto InterruptByte = tableOperand(std::to_underlying(PollOperand::InterruptByte));
    inline constexpr auto StackRegister = role(machine::ExpansionRole::StackPointer); ///< sp.
    inline constexpr auto KeptBytes = frameValue(machine::FrameQuantity::KeptBytes);  ///< pollPathBytes().
    /// Where its site charges a step.
    inline constexpr auto Charges = machine::ExpansionFacts { machine::ExpansionFact::ChargesStep };
    /// Where its function holds vectors: a Float register kept whole, a q each.
    inline constexpr auto Vectors = machine::ExpansionFacts { machine::ExpansionFact::KeepsVectors };

    // A frame's (#541's L3, FrameRows.def): its registers, quantities and table entries, and its facts.
    inline constexpr auto FrameRegister = role(machine::ExpansionRole::FramePointer);       ///< x29.
    inline constexpr auto LinkRegister = role(machine::ExpansionRole::Link);                ///< x30.
    inline constexpr auto ContextRegister = role(machine::ExpansionRole::InstanceContext);  ///< x27.
    inline constexpr auto StateRegister = role(machine::ExpansionRole::ExecutionState);     ///< x28.
    inline constexpr auto EntryCountdownRegister = role(machine::ExpansionRole::Countdown); ///< x15.
    inline constexpr auto AddressScratch = slot(ExpansionSlot::Scratch0); ///< x16: an address, a count.
    inline constexpr auto CountScratch = slot(ExpansionSlot::Scratch1);   ///< x17: a count, a constant.
    inline constexpr auto FrameSigning = tableImmediate(std::to_underlying(FrameImmediate::Signing));
    inline constexpr auto EntrySiteWord = tableImmediate(std::to_underlying(FrameImmediate::EntrySite));
    inline constexpr auto PushedBytes = frameValue(machine::FrameQuantity::PushedBytes);
    inline constexpr auto AllocatedBytes = frameValue(machine::FrameQuantity::AllocatedBytes);
    inline constexpr auto PoppedLow = tableImmediate(std::to_underlying(FrameImmediate::PoppedLow));
    inline constexpr auto PoppedHigh = tableImmediate(std::to_underlying(FrameImmediate::PoppedHigh));
    inline constexpr auto PushRecord = tableOperand(std::to_underlying(FrameOperand::PushRecord));
    inline constexpr auto PushedRecord = tableOperand(std::to_underlying(FrameOperand::PushedRecord));
    inline constexpr auto PushKept = tableOperand(std::to_underlying(FrameOperand::PushKept));
    inline constexpr auto KeptRecord = tableOperand(std::to_underlying(FrameOperand::KeptRecord));
    inline constexpr auto AtInterruptByte = tableOperand(std::to_underlying(FrameOperand::AtInterruptByte));
    inline constexpr auto ContextSlotAddress = tableOperand(std::to_underlying(FrameOperand::ContextSlot));
    inline constexpr auto CostFirstValue = tableOperand(std::to_underlying(FrameOperand::CostFirstValue));
    inline constexpr auto CostFirstShift = tableOperand(std::to_underlying(FrameOperand::CostFirstShift));
    inline constexpr auto FrameFirstValue = tableOperand(std::to_underlying(FrameOperand::FrameFirstValue));
    inline constexpr auto FrameFirstShift = tableOperand(std::to_underlying(FrameOperand::FrameFirstShift));
    inline constexpr auto PagesFirstValue =
        tableOperand(std::to_underlying(AllocationOperand::PagesFirstValue));
    inline constexpr auto PagesFirstShift =
        tableOperand(std::to_underlying(AllocationOperand::PagesFirstShift));
    inline constexpr auto AtAddressScratch = tableOperand(std::to_underlying(AllocationOperand::AtAddress));
    /// The trap site of CallStackExhausted, which every check of the entry branches to.
    inline constexpr auto EntryTrap = functionLabel(FunctionLabel::TrapSite);
    // One part of a number no immediate holds whole (ExpansionIteration::CostParts and the lists after it).
    inline constexpr auto PartImmediate = element(0); ///< Its immediate.
    inline constexpr auto PartShift = element(1);     ///< Its shift.
    inline constexpr auto PartBytes = element(2);     ///< What it stands for.
    inline constexpr auto SaveOffset = element(2);    ///< A save's offset in the save area.
    /// An extended-register operand's option that zero-extends a W register (uxtw, UnsignedExtendWord).
    inline constexpr auto UnsignedExtendWordOption = 0b010;

    // A stack parameter's and a constant's.
    inline constexpr auto SlotLow = tableImmediate(std::to_underlying(IncomingImmediate::Low));
    inline constexpr auto SlotHigh = tableImmediate(std::to_underlying(IncomingImmediate::High));
    inline constexpr auto IncomingSlot = tableOperand(std::to_underlying(IncomingOperand::Slot));
    inline constexpr auto ConstantFirstValue = tableOperand(std::to_underlying(ConstantOperand::FirstValue));
    inline constexpr auto ConstantFirstShift = tableOperand(std::to_underlying(ConstantOperand::FirstShift));

    /// The frame's table form @p form.
    constexpr uint16_t frameTable(FrameForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The stack allocation's table form @p form.
    constexpr uint16_t allocationTable(AllocationForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The stack parameter's table form @p form.
    constexpr uint16_t table(IncomingForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The constant's table form @p form.
    constexpr uint16_t table(ConstantForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The immediate @p status, what a typed leaf host adapter returned.
    consteval machine::ExpansionOperand statusOf(machine::HostAdapterStatus status) noexcept
    {
        return imm(std::to_underlying(status));
    }

    /// The condition @p code, as an immediate.
    consteval machine::ExpansionOperand conditionOf(ConditionCode code) noexcept
    {
        return imm(std::to_underlying(code));
    }

    /// The UnwindOperation @p operation, as an unwind step's immediate.
    consteval machine::ExpansionOperand unwindOperation(UnwindOperation operation) noexcept
    {
        return imm(std::to_underlying(operation));
    }

    /// The facts @p facts.
    template <typename... Members>
    consteval machine::ExpansionFacts factsOf(Members... facts) noexcept
    {
        return machine::ExpansionFacts { facts... };
    }

    using enum machine::ExpansionFact;
    inline constexpr auto ArmBtiCode = factsOf(ArmBti);
    inline constexpr auto ArmPacCode = factsOf(ArmPac);
    inline constexpr auto ArmGcsCode = factsOf(ArmGcs);
    inline constexpr auto EntryPolls = factsOf(Charged); ///< The FunctionEntry poll.
    inline constexpr auto FrameAccounted = factsOf(AccountsFrame);
    inline constexpr auto FrameCharged = factsOf(ChargesFrame);
    inline constexpr auto FrameChecked = factsOf(ChecksFrame);
    inline constexpr auto CostIsWide = factsOf(LargeFrameCost);
    inline constexpr auto FrameAccountedWide = factsOf(AccountsFrame, LargeFrameCost);
    inline constexpr auto FrameChargedWide = factsOf(ChargesFrame, LargeFrameCost);
    inline constexpr auto FrameCheckedWide = factsOf(ChecksFrame, LargeFrameCost);
    inline constexpr auto NativeStackChecked = factsOf(ChecksNativeStack);
    inline constexpr auto NativeStackCheckedWide = factsOf(ChecksNativeStack, LargeFrame);
    inline constexpr auto FrameIsWide = factsOf(LargeFrame);
    inline constexpr auto NoBody = factsOf(EmptyFrame);
    inline constexpr auto AllocatesBody = factsOf(Allocates);
    inline constexpr auto AllocatesWide = factsOf(LargeAllocation);
    inline constexpr auto ProbesPages = factsOf(Probes);
    inline constexpr auto HasContextSlot = factsOf(KeepsContext);
    inline constexpr auto PopsWide = factsOf(LargeCleanup);
    inline constexpr auto FarSlot = factsOf(SlotPastReach);
    inline constexpr auto WholeSlot = factsOf(SlotAddressWhole);
    // A call's (#541's L4): its facts, its table's operands, its host path's registers and its elements'
    // parts.
    inline constexpr auto ExitsRecorded = factsOf(RecordsExits);
    inline constexpr auto LoadsContext = factsOf(ContextAlwaysLoaded);
    inline constexpr auto ExitLeft = factsOf(LeavesExitFrame);
    inline constexpr auto ExitLeftAndRecorded = factsOf(LeavesExitFrame, RecordsExits);
    inline constexpr auto RowCode = tableOperand(std::to_underlying(CallOperand::RowCode));
    inline constexpr auto RowContext = tableOperand(std::to_underlying(CallOperand::RowContext));
    inline constexpr auto RowAddress = tableOperand(std::to_underlying(CallOperand::RowAddress));
    inline constexpr auto StubEntry = tableOperand(std::to_underlying(CallOperand::StubEntry));
    inline constexpr auto CallContextSlot = tableOperand(std::to_underlying(CallOperand::ContextSlot));
    // A tail call's (#541's L5).
    inline constexpr auto LeavesItsRelease = factsOf(LeavesRelease);
    inline constexpr auto GivesBack = factsOf(ReleasesFrame);
    inline constexpr auto NamesCost = factsOf(NamesFrameCost);
    inline constexpr auto Moves = factsOf(MovesArguments);
    inline constexpr auto OverFrame = factsOf(CoversFrame);
    inline constexpr auto MovesAndSigned = factsOf(MovesArguments, ArmPac);
    inline constexpr auto LowPart = factsOf(ElementLowPart);
    inline constexpr auto RowTailCode = tableOperand(std::to_underlying(CallOperand::RowTailCode));
    inline constexpr auto PushPointer = tableOperand(std::to_underlying(CallOperand::PushPointer));
    inline constexpr auto PoppedPointer = tableOperand(std::to_underlying(CallOperand::PoppedPointer));
    inline constexpr auto CostRegister = tableOperand(std::to_underlying(TailOperand::CostRegister));
    inline constexpr auto TailCostValue = tableOperand(std::to_underlying(TailOperand::CostFirstValue));
    inline constexpr auto TailCostShift = tableOperand(std::to_underlying(TailOperand::CostFirstShift));
    inline constexpr auto SavedRecord = tableOperand(std::to_underlying(TailOperand::FrameRecord));
    inline constexpr auto MoveSource = tableOperand(std::to_underlying(TailOperand::MoveSource));
    inline constexpr auto MoveTarget = tableOperand(std::to_underlying(TailOperand::MoveTarget));
    /// The General register @p reg itself.
    consteval machine::ExpansionOperand general(GeneralRegister reg) noexcept
    {
        return machine::expansion::physical(std::to_underlying(reg));
    }

    // A tail entry's registers (FrameRows.def), which nothing passes at an entry.
    inline constexpr auto TailValues = general(GeneralRegister::X12); ///< The stack values left.
    inline constexpr auto TailDepth = general(GeneralRegister::X13);  ///< The call depth left.
    inline constexpr auto TailStepsLeft =
        general(GeneralRegister::X14); ///< The countdown its caller hands it.
    inline constexpr auto TailReleased =
        general(GeneralRegister::X14); ///< The cost its slow path gives back.
    /// The bytes a host path's cells' base moves on by: a window of cells (CellWindow, Lowering.hpp).
    inline constexpr auto CellWindowBytes = int32_t { 512 };

    /// The part @p part of a host path's element.
    consteval machine::ExpansionOperand part(CallElement part) noexcept
    {
        return element(std::to_underlying(part));
    }

    /// The part @p part of an element's address.
    consteval machine::ExpansionOperand part(AddressPart part) noexcept
    {
        return element(std::to_underlying(part));
    }

    /// The part @p part of a host path's exit.
    consteval machine::ExpansionOperand part(ExitPart part) noexcept
    {
        return element(std::to_underlying(part));
    }

    /// The tail call's table form @p form.
    consteval uint16_t table(TailForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The call's table form @p form.
    consteval uint16_t table(CallForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    // A run of saves: two registers or one, of either file.
    inline constexpr auto Paired = factsOf(PairedElement);
    inline constexpr auto OfFloats = factsOf(FloatElement);
    inline constexpr auto PairOfFloats = factsOf(PairedElement, FloatElement);
    inline constexpr auto PairOrFloats = PairOfFloats; ///< As an `unless`: neither.

    // A body's local labels.
    inline constexpr auto Site = uint8_t { 0 };  ///< A subject trap's site: its section's entry.
    inline constexpr auto Loop = uint8_t { 0 };  ///< The loop's start: its ldaxr.
    inline constexpr auto Store = uint8_t { 1 }; ///< A compare-exchange's stlxr, where it matched.
    inline constexpr auto Exit = uint8_t { 2 };  ///< Past a compare-exchange's loop, where it did not.
    inline constexpr auto Slow = uint8_t { 0 };  ///< A poll's slow path: its section's entry.
    inline constexpr auto Probe = uint8_t { 1 }; ///< A stack allocation's probe loop.
    inline constexpr auto SameContext =
        uint8_t { 0 }; ///< Past a dispatched call's move of the row's context.
    /// A tail entry's path where it cannot take the release and its own charge as one.
    inline constexpr auto EntryAlone = uint8_t { 0 };
    // HostCallBody's.
    inline constexpr auto HostEntry = uint8_t { 0 }; ///< The path: its section's entry.
    inline constexpr auto LeafCall = uint8_t { 1 };  ///< The typed leaf adapter's call.
    inline constexpr auto NotTaken =
        uint8_t { 2 }; ///< Where the adapter did not make the call, or it failed.
    inline constexpr auto GenericCall = uint8_t { 3 }; ///< The generic path: the call through CallHost.
    inline constexpr auto CellResults = uint8_t { 4 }; ///< The results in the host scratch's cells.
    inline constexpr auto ContextCallable =
        uint8_t { 5 }; ///< The generic path, for a context callable (HostTailBody).

    /// The row @p variant of @p pseudo, of @p steps.
    consteval ExpansionRow rowOf(Pseudo pseudo,
                                 uint8_t variant,
                                 std::initializer_list<machine::ExpansionStep> steps) noexcept
    {
        auto row = ExpansionRow { .pseudo = pseudo,
                                  .variant = variant,
                                  .count = static_cast<uint8_t>(steps.size()) };
        std::ranges::copy(steps, row.steps.begin());
        machine::measure(std::span { row.steps }.first(row.count));
        return row;
    }

    /// The pseudos that expand into an exclusive loop.
    inline constexpr auto ExclusivePseudos =
        std::to_array({ Pseudo::ExclusiveReadModifyWrite, Pseudo::ExclusiveCompareExchange });
} // namespace expansionRows

// clang-format off

// The epilogue, each step under If(): the body released by x29, the saves restored, the frame record popped, x30
// authenticated, the stack arguments popped, and ret. Pseudo::Return's row, and what a tail call's host path returns by
// (HostTailBody, #541's L5).
#define ISOLINE_ARM64_EPILOGUE(If)                                                                                    \
    If(unless(NoBody, instruction(form(Mnemonic::AddImmediateX), { StackRegister, FrameRegister, imm(0), imm(0) }))), \
    forEach(machine::ExpansionIteration::RestoredRegisters),                                                          \
        If(when(Paired, unless(OfFloats, instruction(form(Mnemonic::LdpX), { element(0), element(1), elementAddress() }, \
                                                     ExpansionAccess::Memory)))),                                     \
        If(unless(PairOrFloats, instruction(form(Mnemonic::LdrX), { element(), elementAddress() },                    \
                                            ExpansionAccess::Memory))),                                               \
        If(when(PairOfFloats, instruction(form(Mnemonic::LdpD), { element(0), element(1), elementAddress() },         \
                                          ExpansionAccess::Memory))),                                                 \
        If(when(OfFloats, unless(Paired, instruction(form(Mnemonic::LdrD), { element(), elementAddress() },           \
                                                     ExpansionAccess::Memory)))),                                     \
    endForEach(),                                                                                                     \
    If(instruction(form(Mnemonic::LdpXPostIndex), { FrameRegister, LinkRegister, PushedRecord }, ExpansionAccess::Memory)), \
    If(when(ArmPacCode, instruction(form(Mnemonic::Autiasp), {}))),                                                   \
    If(when(PopsWide, instruction(form(Mnemonic::MovzW), { CountScratch, PoppedLow, imm(0) }))),                      \
    If(when(PopsWide, instruction(form(Mnemonic::MovkW), { CountScratch, PoppedHigh, imm(1) }))),                     \
    If(when(PopsWide, instruction(form(Mnemonic::AddExtendedX),                                                      \
                                  { StackRegister, StackRegister, CountScratch, imm(UnsignedExtendWordOption) }))),   \
    forEach(machine::ExpansionIteration::PoppedParts),                                                                \
        If(instruction(form(Mnemonic::AddImmediateX), { StackRegister, StackRegister, PartImmediate, PartShift })),   \
    endForEach(),                                                                                                     \
    If(instruction(form(Mnemonic::Ret), {}))

// The address an element names: its base moved up by an offset, by two adds' immediates, or past their 16 MiB by the
// offset whole in x17.
#define ISOLINE_ARM64_ELEMENT_ADDRESS                                                                                 \
    when(WholeSlot, instruction(form(Mnemonic::MovzW), { CountScratch, part(AddressPart::LowHalf), imm(0) })),        \
    when(WholeSlot, instruction(form(Mnemonic::MovkW), { CountScratch, part(AddressPart::HighHalf), imm(1) })),       \
    when(WholeSlot, instruction(form(Mnemonic::AddExtendedX), { part(AddressPart::Target), part(AddressPart::Base),   \
                                                                CountScratch, imm(UnsignedExtendWordOption) })),      \
    when(FarSlot, instruction(form(Mnemonic::AddImmediateX), { part(AddressPart::Target), part(AddressPart::Base),    \
                                                               part(AddressPart::High), imm(1) })),                   \
    when(LowPart, instruction(form(Mnemonic::AddImmediateX), { part(AddressPart::Target), part(AddressPart::LowBase), \
                                                               part(AddressPart::Low), imm(0) }))

// A tail call's frame given back outright (P5b Decision D7), its cost in x14: the stack values and one call of the depth,
// by one ldp and one stp in x12 and x13, which nothing of the call is in.
#define ISOLINE_ARM64_GIVE_BACK_FRAME(If)                                                                             \
    If(instruction(form(Mnemonic::LdpX), { general(GeneralRegister::X12), general(GeneralRegister::X13),              \
                                           stateAddress(StateField::StackValuesLeft) }, ExpansionAccess::Memory)),    \
    If(instruction(form(Mnemonic::AddX), { general(GeneralRegister::X12), general(GeneralRegister::X12),              \
                                           general(GeneralRegister::X14) })),                                         \
    If(instruction(form(Mnemonic::AddImmediateW), { general(GeneralRegister::X13), general(GeneralRegister::X13),     \
                                                    imm(1), imm(0) })),                                               \
    If(instruction(form(Mnemonic::StpX), { general(GeneralRegister::X12), general(GeneralRegister::X13),              \
                                           stateAddress(StateField::StackValuesLeft) }, ExpansionAccess::Memory))
#define ISOLINE_ARM64_ALWAYS(...) __VA_ARGS__

// clang-format on

/// Every pseudo's body that is steps (ExpansionRows.def).
inline constexpr auto ExpansionRowTable = [] {
    using namespace expansionRows;
    return std::to_array<ExpansionRow>({
#define ISOLINE_ARM64_EXPANSION_ROW(PseudoName, VariantName, ...) \
    rowOf(Pseudo::PseudoName, expansionVariants::VariantName, { __VA_ARGS__ }),
#include <isoline/compiler/arm64/ExpansionRows.def>
#undef ISOLINE_ARM64_EXPANSION_ROW
    });
}();

/// Every exclusive loop, at its ExclusiveLoop's index: ExpansionRowTable's rows of the exclusive pseudos.
inline constexpr auto ExclusiveLoopTable = [] {
    constexpr auto Count =
        static_cast<std::size_t>(std::ranges::count_if(ExpansionRowTable, [](ExpansionRow const& row) {
            return std::ranges::contains(expansionRows::ExclusivePseudos, row.pseudo);
        }));
    auto loops = std::array<ExclusiveLoopRow, Count> {};
    auto next = std::size_t { 0 };
    for (auto const& row: ExpansionRowTable)
        if (std::ranges::contains(expansionRows::ExclusivePseudos, row.pseudo))
            loops[next++] = ExclusiveLoopRow { .pseudo = row.pseudo,
                                               .loop = static_cast<ExclusiveLoop>(row.variant),
                                               .steps = row.steps,
                                               .count = row.count };
    return loops;
}();

/// The shared trap site of a code (#541's L1), which a Trap, TrapIf or TrapIfZero branches to
/// (FunctionLabel::TrapSite) and FunctionLowering::finish() emits once per code and countdown, after the
/// body's paths: the step countdown stored first where the site names it (its operand 0, CountdownOperand),
/// PendingAbrupt's kind, code and no subject in one store of w16 (one movz), and on to the module's trap
/// exit. Otherwise the state holds the countdown: the IR stored it before the site, or a prologue's trap
/// comes before the function changed it.
inline constexpr auto TrapSiteBody = [] {
    using namespace expansionRows;
    return std::to_array<machine::ExpansionStep>({
        when(Counted,
             instruction(form(Mnemonic::StrX),
                         { TrapSiteCountdown, stateAddress(StateField::StepsLeft) },
                         ExpansionAccess::Memory)),
        instruction(form(Mnemonic::MovzW), { PendingScratch, PendingWordAbsent, imm(0) }),
        instruction(form(Mnemonic::StrW),
                    { PendingScratch, stateAddress(StateField::Pending) },
                    ExpansionAccess::Memory),
        branchToFunction(form(Mnemonic::B), { functionLabel(FunctionLabel::TrapExit) }),
    });
}();

static_assert(machine::isWellFormedExpansion(TrapSiteBody) == machine::ExpansionWellFormedness::Ok,
              "the shared trap site's body must be well formed");

/// The most instructions a dispatched call's exit's distance takes past its first: a module's code spans 128
/// MiB.
inline constexpr auto MostExitParts = std::size_t { 1 };

/// A dispatched call's path for a host function's row (#541's L4), an out-of-line section of its own that
/// CallDispatched branches to (FunctionLabel::HostPath) and goes back from (Resume). Every register but the
/// pinned ones and those the internal convention preserves is free here: the call declared them clobbered.
/// x11 the host scratch's cells, x12 a value read from the stack (v16 a float's), x13 and x14 a Ref's
/// temporaries, x10 the function address, from the row in x9.
///
/// First, where the signature is one a typed leaf host function may have
/// (docs/design/typed-host-functions.md) and the module holds adapters: x13 the row's record, if it has one,
/// and bl to the signature's adapter, its status in x17 (HostAdapterStatus). A context callable may throw
/// (the record's bit 0): where the function records exits, this one's first, as CallHost's; a leaf records
/// none, so that no pair outlives its call. Its one result is in its register, several in the cells.
/// Otherwise the generic path makes the call, nothing being done yet; or it failed: the pending exit, or the
/// resume sequence, as after CallHost (StubResumed in w0).
///
/// Then the arguments to their cells, as machine::HostCellTable's row of each type says: a Ref's word split;
/// a v128's 16 bytes at once; any other's bits in word 0, zero-extended, and 0 in word 1. CallHost of the
/// address, its exit the dispatched call's site (P5b Decision D15), a failed status to the unwound exit, or,
/// where the function records none, the pending exit. The results from their cells to their registers, or
/// through one to the result area.
inline constexpr auto HostCallBody = [] {
    using namespace expansionRows;
    using machine::ExpansionIteration;
    constexpr auto Address = general(GeneralRegister::X10);
    constexpr auto Cells = general(GeneralRegister::X11);
    constexpr auto First = general(GeneralRegister::X13);
    constexpr auto Second = general(GeneralRegister::X14);
    constexpr auto Typed = factsOf(TypedLeaf);
    constexpr auto TypedAndRecorded = factsOf(TypedLeaf, RecordsExits);
    constexpr auto Several = factsOf(ResultsInCells);
    constexpr auto TypedAndSeveral = factsOf(TypedLeaf, ResultsInCells);
    constexpr auto Reference = factsOf(ElementReference);
    constexpr auto ReferenceOrVector = factsOf(ElementReference, ElementVector);
    constexpr auto Passed = factsOf(ElementInRegister);
    constexpr auto Advances = factsOf(ElementAdvances);
    constexpr auto Far = factsOf(SlotPastReach);
    constexpr auto Whole = factsOf(SlotAddressWhole);
    constexpr auto SecondPart = factsOf(SlotPastReach, SwitchCountWide);
    return machine::measured(std::to_array<machine::ExpansionStep>({
        defer(DeferredOrder::Body, HostEntry),
#define ISOLINE_ARM64_EXIT_ADDRESS(Facts)                                                                    \
    forEach(ExpansionIteration::ExitAddress),                                                                \
        when(Facts, instruction(form(Mnemonic::Adr), { CountScratch, part(ExitPart::Displacement) })),       \
        when(Facts,                                                                                          \
             when(Far,                                                                                       \
                  instruction(table(CallForm::ExitFirst),                                                    \
                              { AddressScratch, part(ExitPart::FirstValue), part(ExitPart::FirstShift) }))), \
        when(Facts,                                                                                          \
             when(SecondPart,                                                                                \
                  instruction(                                                                               \
                      form(Mnemonic::MovkX),                                                                 \
                      { AddressScratch, part(ExitPart::SecondValue), part(ExitPart::SecondShift) }))),       \
        when(Facts,                                                                                          \
             when(Far, instruction(form(Mnemonic::SubX), { CountScratch, CountScratch, AddressScratch }))),  \
        endForEach(),                                                                                        \
        when(Facts,                                                                                          \
             instruction(form(Mnemonic::StpX),                                                               \
                         { FrameRegister, CountScratch, stateAddress(StateField::ExitFramePointer) },        \
                         ExpansionAccess::Memory))
#define ISOLINE_ARM64_SLOT_ADDRESS                                                                         \
    when(Far,                                                                                              \
         instruction(form(Mnemonic::AddImmediateX),                                                        \
                     { AddressScratch, StackRegister, part(CallElement::SlotHigh), imm(1) })),             \
        when(Whole,                                                                                        \
             instruction(form(Mnemonic::MovzW), { AddressScratch, part(CallElement::SlotLow), imm(0) })),  \
        when(Whole,                                                                                        \
             instruction(form(Mnemonic::MovkW), { AddressScratch, part(CallElement::SlotHigh), imm(1) })), \
        when(Whole,                                                                                        \
             instruction(form(Mnemonic::AddExtendedX),                                                     \
                         { AddressScratch, StackRegister, AddressScratch, imm(UnsignedExtendWordOption) }))
        when(Typed, instruction(form(Mnemonic::LdrX), { First, RowContext }, ExpansionAccess::Memory)),
        when(Typed, branchTo(form(Mnemonic::CbzX), { First, label() }, GenericCall)),
        when(TypedAndRecorded, branchTo(form(Mnemonic::Tbz), { First, imm(0), label() }, LeafCall)),
        ISOLINE_ARM64_EXIT_ADDRESS(TypedAndRecorded),
        when(TypedAndRecorded, bind(LeafCall)),
        when(Typed, branchToFunction(form(Mnemonic::Bl), { functionLabel(FunctionLabel::HostAdapter) })),
        when(Typed, branchTo(form(Mnemonic::CbnzX), { CountScratch, label() }, NotTaken)),
        when(TypedAndSeveral, branchTo(form(Mnemonic::B), { label() }, CellResults)),
        when(Typed,
             unless(Several, branchToFunction(form(Mnemonic::B), { functionLabel(FunctionLabel::Resume) }))),
        when(Typed, bind(NotTaken)),
        when(Typed,
             instruction(form(Mnemonic::SubsImmediateX),
                         { Zero, CountScratch, statusOf(machine::HostAdapterStatus::Generic), imm(0) })),
        when(Typed,
             branchTo(form(Mnemonic::BCond), { conditionOf(ConditionCode::Equal), label() }, GenericCall)),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::SubsImmediateX),
                         { Zero, CountScratch, statusOf(machine::HostAdapterStatus::Resumed), imm(0) })),
        when(TypedAndRecorded,
             branchToFunction(
                 form(Mnemonic::BCond),
                 { conditionOf(ConditionCode::NotEqual), functionLabel(FunctionLabel::PendingExit) })),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::MovzX),
                         { general(GeneralRegister::X0), imm(static_cast<int32_t>(StubResumed)), imm(0) })),
        when(TypedAndRecorded,
             branchToFunction(form(Mnemonic::B), { functionLabel(FunctionLabel::UnwoundExit) })),
        when(Typed,
             unless(ExitsRecorded,
                    branchToFunction(form(Mnemonic::B), { functionLabel(FunctionLabel::PendingExit) }))),
        when(Typed, bind(GenericCall)),
        instruction(form(Mnemonic::LdrW), { Address, RowAddress }, ExpansionAccess::Memory),
        instruction(
            form(Mnemonic::LdrX), { Cells, stateAddress(StateField::HostScratch) }, ExpansionAccess::Memory),
        forEach(ExpansionIteration::Parameters),
        when(Advances,
             instruction(form(Mnemonic::AddImmediateX), { Cells, Cells, imm(CellWindowBytes), imm(0) })),
        ISOLINE_ARM64_SLOT_ADDRESS,
        unless(Passed,
               instruction(table(CallForm::LoadSlot),
                           { part(CallElement::Value), part(CallElement::Slot) },
                           ExpansionAccess::Memory)),
        when(Reference,
             instruction(form(Mnemonic::UbfmX), { First, part(CallElement::Value), imm(0), imm(15) })),
        when(Reference,
             instruction(form(Mnemonic::StrX), { First, part(CallElement::Cell) }, ExpansionAccess::Memory)),
        when(Reference,
             instruction(
                 form(Mnemonic::UbfmX),
                 { Second, part(CallElement::Value), imm(intermediate::RefWordAddressShift), imm(63) })),
        when(Reference,
             instruction(
                 form(Mnemonic::StrX), { Second, part(CallElement::CellHigh) }, ExpansionAccess::Memory)),
        unless(ReferenceOrVector,
               instruction(
                   form(Mnemonic::StpX), { Zero, Zero, part(CallElement::Cell) }, ExpansionAccess::Memory)),
        unless(Reference,
               instruction(table(CallForm::StoreCell),
                           { part(CallElement::Value), part(CallElement::Cell) },
                           ExpansionAccess::Memory)),
        endForEach(),
        instruction(form(Mnemonic::OrrX), { general(GeneralRegister::X2), Zero, Address }),
        instruction(form(Mnemonic::OrrX), { general(GeneralRegister::X0), Zero, StateRegister }),
        instruction(form(Mnemonic::OrrX), { general(GeneralRegister::X1), Zero, ContextRegister }),
        ISOLINE_ARM64_EXIT_ADDRESS(ExitsRecorded),
        instruction(form(Mnemonic::LdrX),
                    { AddressScratch, stateAddress(StateField::Stubs) },
                    ExpansionAccess::Memory),
        instruction(form(Mnemonic::LdrX), { AddressScratch, StubEntry }, ExpansionAccess::Memory),
        instruction(form(Mnemonic::Blr), { AddressScratch }),
        when(ExitsRecorded,
             branchToFunction(form(Mnemonic::CbnzW),
                              { general(GeneralRegister::X0), functionLabel(FunctionLabel::UnwoundExit) })),
        unless(ExitsRecorded,
               branchToFunction(form(Mnemonic::CbnzW),
                                { general(GeneralRegister::X0), functionLabel(FunctionLabel::PendingExit) })),
        when(TypedAndSeveral, bind(CellResults)),
        instruction(
            form(Mnemonic::LdrX), { Cells, stateAddress(StateField::HostScratch) }, ExpansionAccess::Memory),
        forEach(ExpansionIteration::ResultCells),
        when(Advances,
             instruction(form(Mnemonic::AddImmediateX), { Cells, Cells, imm(CellWindowBytes), imm(0) })),
        when(Reference,
             instruction(form(Mnemonic::LdrH),
                         { part(CallElement::Value), part(CallElement::Cell) },
                         ExpansionAccess::Memory)),
        when(Reference,
             instruction(
                 form(Mnemonic::LdrW), { First, part(CallElement::CellHigh) }, ExpansionAccess::Memory)),
        when(Reference,
             instruction(form(Mnemonic::OrrShiftedX),
                         { part(CallElement::Value),
                           part(CallElement::Value),
                           First,
                           imm(0),
                           imm(intermediate::RefWordAddressShift) })),
        unless(Reference,
               instruction(table(CallForm::LoadCell),
                           { part(CallElement::Value), part(CallElement::Cell) },
                           ExpansionAccess::Memory)),
        ISOLINE_ARM64_SLOT_ADDRESS,
        unless(Passed,
               instruction(table(CallForm::StoreSlot),
                           { part(CallElement::Value), part(CallElement::Slot) },
                           ExpansionAccess::Memory)),
        endForEach(),
        branchToFunction(form(Mnemonic::B), { functionLabel(FunctionLabel::Resume) }),
#undef ISOLINE_ARM64_SLOT_ADDRESS
#undef ISOLINE_ARM64_EXIT_ADDRESS
        endDefer(),
    }));
}();

// Its one section is entered from the call's own body (FunctionLabel::HostPath), not from this one: of the
// checks isWellFormedExpansion() makes, it fails only the last, SectionNeverEntered.
static_assert(machine::isWellFormedExpansion(HostCallBody, machine::MaxRoutineSteps)
                  == machine::ExpansionWellFormedness::SectionNeverEntered,
              "a dispatched call's host path must be well formed, its section entered from the call's body");

/// A dispatched tail call's path for a host function's row (P5b Decision D7; #541's L5): HostCallBody's typed
/// leaf branch, parameters and call of CallHost, from the frame the tail call has not left yet, whose results
/// are this function's: those in memory go to the caller's area, whose pointer (x8) is kept on the stack
/// across the call, and it returns by the epilogue. The exit CallHost records is its own call's, the
/// instruction's one site (Discarded); a context callable's typed leaf, whose exit would be this function's
/// own return address, takes the generic path.
inline constexpr auto HostTailBody = [] {
    using namespace expansionRows;
    using machine::ExpansionIteration;
    constexpr auto Address = general(GeneralRegister::X10);
    constexpr auto Cells = general(GeneralRegister::X11);
    constexpr auto First = general(GeneralRegister::X13);
    constexpr auto Second = general(GeneralRegister::X14);
    constexpr auto Typed = factsOf(TypedLeaf);
    constexpr auto TypedAndRecorded = factsOf(TypedLeaf, RecordsExits);
    constexpr auto Several = factsOf(ResultsInCells);
    constexpr auto TypedAndSeveral = factsOf(TypedLeaf, ResultsInCells);
    constexpr auto Reference = factsOf(ElementReference);
    constexpr auto ReferenceOrVector = factsOf(ElementReference, ElementVector);
    constexpr auto Passed = factsOf(ElementInRegister);
    constexpr auto Advances = factsOf(ElementAdvances);
    constexpr auto Far = factsOf(SlotPastReach);
    constexpr auto Whole = factsOf(SlotAddressWhole);
    constexpr auto Pointer = general(GeneralRegister::X8);
    constexpr auto Word = general(GeneralRegister::X12);
    return machine::measured(std::to_array<machine::ExpansionStep>({
        defer(DeferredOrder::Body, HostEntry),
#define ISOLINE_ARM64_SLOT_ADDRESS                                                                         \
    when(Far,                                                                                              \
         instruction(form(Mnemonic::AddImmediateX),                                                        \
                     { AddressScratch, StackRegister, part(CallElement::SlotHigh), imm(1) })),             \
        when(Whole,                                                                                        \
             instruction(form(Mnemonic::MovzW), { AddressScratch, part(CallElement::SlotLow), imm(0) })),  \
        when(Whole,                                                                                        \
             instruction(form(Mnemonic::MovkW), { AddressScratch, part(CallElement::SlotHigh), imm(1) })), \
        when(Whole,                                                                                        \
             instruction(form(Mnemonic::AddExtendedX),                                                     \
                         { AddressScratch, StackRegister, AddressScratch, imm(UnsignedExtendWordOption) }))
        when(Typed, instruction(form(Mnemonic::LdrX), { First, RowContext }, ExpansionAccess::Memory)),
        when(Typed, branchTo(form(Mnemonic::CbzX), { First, label() }, GenericCall)),
        when(TypedAndRecorded, branchTo(form(Mnemonic::Tbnz), { First, imm(0), label() }, ContextCallable)),
        when(Typed, branchToFunction(form(Mnemonic::Bl), { functionLabel(FunctionLabel::HostAdapter) })),
        when(Typed, branchTo(form(Mnemonic::CbnzX), { CountScratch, label() }, NotTaken)),
        when(TypedAndSeveral, branchTo(form(Mnemonic::B), { label() }, CellResults)),
#define ISOLINE_ARM64_IF_ONE_CELL(...) when(Typed, unless(Several, __VA_ARGS__))
        ISOLINE_ARM64_EPILOGUE(ISOLINE_ARM64_IF_ONE_CELL),
#undef ISOLINE_ARM64_IF_ONE_CELL
        when(Typed, bind(NotTaken)),
        when(Typed,
             instruction(form(Mnemonic::SubsImmediateX),
                         { Zero, CountScratch, statusOf(machine::HostAdapterStatus::Generic), imm(0) })),
        when(Typed,
             branchTo(form(Mnemonic::BCond), { conditionOf(ConditionCode::Equal), label() }, GenericCall)),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::SubsImmediateX),
                         { Zero, CountScratch, statusOf(machine::HostAdapterStatus::Resumed), imm(0) })),
        when(TypedAndRecorded,
             branchToFunction(
                 form(Mnemonic::BCond),
                 { conditionOf(ConditionCode::NotEqual), functionLabel(FunctionLabel::PendingExit) })),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::MovzX),
                         { general(GeneralRegister::X0), imm(static_cast<int32_t>(StubResumed)), imm(0) })),
        when(TypedAndRecorded,
             branchToFunction(form(Mnemonic::B), { functionLabel(FunctionLabel::UnwoundExit) })),
        when(Typed,
             unless(ExitsRecorded,
                    branchToFunction(form(Mnemonic::B), { functionLabel(FunctionLabel::PendingExit) }))),
        when(TypedAndRecorded, bind(ContextCallable)),
        when(Typed, bind(GenericCall)),
        instruction(form(Mnemonic::LdrW), { Address, RowAddress }, ExpansionAccess::Memory),
        instruction(
            form(Mnemonic::LdrX), { Cells, stateAddress(StateField::HostScratch) }, ExpansionAccess::Memory),
        forEach(ExpansionIteration::Parameters),
        when(Advances,
             instruction(form(Mnemonic::AddImmediateX), { Cells, Cells, imm(CellWindowBytes), imm(0) })),
        ISOLINE_ARM64_SLOT_ADDRESS,
        unless(Passed,
               instruction(table(CallForm::LoadSlot),
                           { part(CallElement::Value), part(CallElement::Slot) },
                           ExpansionAccess::Memory)),
        when(Reference,
             instruction(form(Mnemonic::UbfmX), { First, part(CallElement::Value), imm(0), imm(15) })),
        when(Reference,
             instruction(form(Mnemonic::StrX), { First, part(CallElement::Cell) }, ExpansionAccess::Memory)),
        when(Reference,
             instruction(
                 form(Mnemonic::UbfmX),
                 { Second, part(CallElement::Value), imm(intermediate::RefWordAddressShift), imm(63) })),
        when(Reference,
             instruction(
                 form(Mnemonic::StrX), { Second, part(CallElement::CellHigh) }, ExpansionAccess::Memory)),
        unless(ReferenceOrVector,
               instruction(
                   form(Mnemonic::StpX), { Zero, Zero, part(CallElement::Cell) }, ExpansionAccess::Memory)),
        unless(Reference,
               instruction(table(CallForm::StoreCell),
                           { part(CallElement::Value), part(CallElement::Cell) },
                           ExpansionAccess::Memory)),
        endForEach(),
#undef ISOLINE_ARM64_SLOT_ADDRESS
        instruction(form(Mnemonic::StpXPreIndex), { Pointer, Word, PushPointer }, ExpansionAccess::Memory),
        instruction(form(Mnemonic::OrrX), { general(GeneralRegister::X2), Zero, Address }),
        instruction(form(Mnemonic::OrrX), { general(GeneralRegister::X0), Zero, StateRegister }),
        instruction(form(Mnemonic::OrrX), { general(GeneralRegister::X1), Zero, ContextRegister }),
        when(ExitsRecorded, instruction(form(Mnemonic::Adr), { CountScratch, imm(20) })),
        when(ExitsRecorded,
             instruction(form(Mnemonic::StpX),
                         { FrameRegister, CountScratch, stateAddress(StateField::ExitFramePointer) },
                         ExpansionAccess::Memory)),
        instruction(form(Mnemonic::LdrX),
                    { AddressScratch, stateAddress(StateField::Stubs) },
                    ExpansionAccess::Memory),
        instruction(form(Mnemonic::LdrX), { AddressScratch, StubEntry }, ExpansionAccess::Memory),
        instruction(form(Mnemonic::Blr), { AddressScratch }),
        when(ExitsRecorded, record(ExpansionRecord::ReturnAddress)),
        when(ExitsRecorded,
             branchToFunction(form(Mnemonic::CbnzW),
                              { general(GeneralRegister::X0), functionLabel(FunctionLabel::UnwoundExit) })),
        unless(ExitsRecorded,
               branchToFunction(form(Mnemonic::CbnzW),
                                { general(GeneralRegister::X0), functionLabel(FunctionLabel::PendingExit) })),
        instruction(form(Mnemonic::LdpXPostIndex), { Pointer, Word, PoppedPointer }, ExpansionAccess::Memory),
        when(TypedAndSeveral, bind(CellResults)),
        instruction(
            form(Mnemonic::LdrX), { Cells, stateAddress(StateField::HostScratch) }, ExpansionAccess::Memory),
        forEach(ExpansionIteration::ResultCells),
        when(Advances,
             instruction(form(Mnemonic::AddImmediateX), { Cells, Cells, imm(CellWindowBytes), imm(0) })),
        when(Reference,
             instruction(form(Mnemonic::LdrH),
                         { part(CallElement::Value), part(CallElement::Cell) },
                         ExpansionAccess::Memory)),
        when(Reference,
             instruction(
                 form(Mnemonic::LdrW), { First, part(CallElement::CellHigh) }, ExpansionAccess::Memory)),
        when(Reference,
             instruction(form(Mnemonic::OrrShiftedX),
                         { part(CallElement::Value),
                           part(CallElement::Value),
                           First,
                           imm(0),
                           imm(intermediate::RefWordAddressShift) })),
        unless(Reference,
               instruction(table(CallForm::LoadCell),
                           { part(CallElement::Value), part(CallElement::Cell) },
                           ExpansionAccess::Memory)),
        ISOLINE_ARM64_ELEMENT_ADDRESS,
        unless(Passed,
               instruction(table(CallForm::StoreSlot),
                           { part(CallElement::Value), part(CallElement::Slot) },
                           ExpansionAccess::Memory)),
        endForEach(),
        ISOLINE_ARM64_EPILOGUE(ISOLINE_ARM64_ALWAYS),
        endDefer(),
    }));
}();

static_assert(machine::isWellFormedExpansion(HostTailBody, machine::MaxRoutineSteps)
                  == machine::ExpansionWellFormedness::SectionNeverEntered,
              "a tail call's host path must be well formed, its section entered from the call's body");

/// A dispatched tail call's path for a row without a tail entry, where it left its frame's release to one
/// (#541's L5): the frame given back here, then x11 the row's code, null for a host function's row, and back
/// to leave.
inline constexpr auto UntailedRowBody = [] {
    using namespace expansionRows;
    return machine::measured(std::to_array<machine::ExpansionStep>({
        defer(DeferredOrder::Body, HostEntry),
        instruction(table(TailForm::CostFirst), { CostRegister, TailCostValue, TailCostShift }),
        forEach(machine::ExpansionIteration::CostParts),
        instruction(form(Mnemonic::MovkX), { CostRegister, PartImmediate, PartShift }),
        endForEach(),
        ISOLINE_ARM64_GIVE_BACK_FRAME(ISOLINE_ARM64_ALWAYS),
        instruction(
            form(Mnemonic::LdrX), { general(GeneralRegister::X11), RowCode }, ExpansionAccess::Memory),
        branchToFunction(form(Mnemonic::CbzX),
                         { general(GeneralRegister::X11), functionLabel(FunctionLabel::HostPath) }),
        branchToFunction(form(Mnemonic::B), { functionLabel(FunctionLabel::Resume) }),
        endDefer(),
    }));
}();
#undef ISOLINE_ARM64_ALWAYS
#undef ISOLINE_ARM64_GIVE_BACK_FRAME
#undef ISOLINE_ARM64_ELEMENT_ADDRESS
#undef ISOLINE_ARM64_EPILOGUE

static_assert(machine::isWellFormedExpansion(UntailedRowBody)
                  == machine::ExpansionWellFormedness::SectionNeverEntered,
              "a tail call's untailed path must be well formed, its section entered from the call's body");

/// Each pseudo's row of ExpansionRowTable by its enumerator, a pseudo of one body's; NoExpansionRow where it
/// has none, so that an expansion looks its row up rather than searches for it (x86-64's ExpansionRowIndex).
inline constexpr auto NoExpansionRow = uint8_t { 0xFF };
inline constexpr auto ExpansionRowIndex = [] {
    static_assert(ExpansionRowTable.size() < NoExpansionRow);
    auto index = std::array<uint8_t, std::size_t { std::to_underlying(LastPseudo) } + 1> {};
    index.fill(NoExpansionRow);
    for (auto const position: std::views::iota(std::size_t { 0 }, ExpansionRowTable.size()))
        if (!std::ranges::contains(expansionRows::ExclusivePseudos, ExpansionRowTable[position].pseudo))
            index[std::to_underlying(ExpansionRowTable[position].pseudo)] = static_cast<uint8_t>(position);
    return index;
}();

/// @return Whether @p pseudo, of one body, has its row in ExpansionRowTable.
[[nodiscard]] constexpr bool hasExpansionRow(Pseudo pseudo) noexcept
{
    return ExpansionRowIndex[std::to_underlying(pseudo)] != NoExpansionRow;
}

/// The row of @p pseudo, of one body (Require: hasExpansionRow()).
[[nodiscard]] constexpr ExpansionRow const& expansionRowOf(Pseudo pseudo) noexcept
{
    return ExpansionRowTable[ExpansionRowIndex[std::to_underlying(pseudo)]];
}

/// The steps of @p P's row, a pseudo of one body's, a source of a compiled walk
/// (machine::compiledExpansion(); Require: hasExpansionRow()).
template <Pseudo P>
struct ExpansionRowSteps
{
    /// @return The row's steps.
    [[nodiscard]] static consteval std::span<machine::ExpansionStep const> steps() noexcept
    {
        return expansionRowOf(P).used();
    }
};

static_assert(
    std::ranges::all_of(
        ExpansionRowTable,
        [](ExpansionRow const& row) {
            return machine::isWellFormedExpansion(row.used()) == machine::ExpansionWellFormedness::Ok
                   && (std::ranges::contains(expansionRows::ExclusivePseudos, row.pseudo)
                       || (row.variant == expansionVariants::Only
                           && std::ranges::count(ExpansionRowTable, row.pseudo, &ExpansionRow::pseudo) == 1));
        }),
    "every arm64 expansion row must be well formed, and a pseudo of one body must have one row, Only");

/// The steps of ExclusiveLoopTable's row @p Row, a source of a compiled walk (machine::compiledExpansion()).
template <std::size_t Row>
struct ExclusiveLoopSteps
{
    /// @return The row's steps.
    [[nodiscard]] static consteval std::span<machine::ExpansionStep const> steps() noexcept
    {
        return ExclusiveLoopTable[Row].used();
    }
};

static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, ExclusiveLoopTable.size()),
                                  [](std::size_t index) {
                                      return std::to_underlying(ExclusiveLoopTable[index].loop) == index;
                                  }),
              "ExclusiveLoopTable must hold one row per ExclusiveLoop, at its index");

static_assert(
    std::ranges::all_of(ExclusiveLoopTable,
                        [](ExclusiveLoopRow const& row) {
                            auto const isCompare = row.loop == ExclusiveLoop::Compare
                                                   || row.loop == ExclusiveLoop::NarrowCompare;
                            return row.pseudo
                                   == (isCompare ? Pseudo::ExclusiveCompareExchange
                                                 : Pseudo::ExclusiveReadModifyWrite);
                        }),
    "a compare-exchange's loops are ExclusiveCompareExchange's, the others ExclusiveReadModifyWrite's");

static_assert(
    std::ranges::all_of(ExclusiveLoopTable,
                        [](ExclusiveLoopRow const& row) {
                            return machine::isWellFormedExpansion(row.used())
                                   == machine::ExpansionWellFormedness::Ok;
                        }),
    "every exclusive loop must be well formed: nothing that touches memory inside its exclusive pair");

static_assert(
    std::ranges::all_of(ExclusiveLoopTable,
                        [](ExclusiveLoopRow const& row) {
                            return std::ranges::all_of(row.used(), [](machine::ExpansionStep const& step) {
                                auto const isLoad = step.form == expansionRows::table(ExclusiveForm::Load);
                                auto const isStore = step.form == expansionRows::table(ExclusiveForm::Store);
                                return isLoad == (step.access == machine::ExpansionAccess::LoadExclusive)
                                       && isStore == (step.access == machine::ExpansionAccess::StoreExclusive)
                                       && step.access != machine::ExpansionAccess::Memory
                                       && step.access != machine::ExpansionAccess::Spill;
                            });
                        }),
    "an exclusive loop's ldaxr opens its pair and its stlxr closes it, and nothing else touches memory");

} // namespace isoline::compiler::arm64
