// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's pseudo-instruction bodies as post-allocation steps (#541's E20, machine/ExpansionSteps.hpp), rows
// of ExpansionRows.def: the atomic and, or and xor's lock cmpxchg loop (Pseudo::AtomicLoop), the trap that
// names its subject (Pseudo::TrapIfSubject, #541's E21: its site an out-of-line section), and the branches,
// the switch and the traps (#541's L1) with the shared trap site they branch to (TrapSiteBody), and the polls
// with their slow paths (#541's L2) so far. A
// row's table forms come of its pseudo's operands (AtomicLoopForm: the operation and the width), so that no
// row names a width; expandSteps() (Lowering.hpp) interprets them.

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/HostAdapterTable.hpp>
#include <isoline/compiler/machine/Routines.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

namespace isoline::compiler::x86_64
{

/// A form of the atomic loop's table (machine::expansionTableForm()): chosen by its pseudo's operation
/// (immediate 0) and width (immediate 1).
enum class AtomicLoopForm : uint8_t
{
    Operation,       ///< The operation's loop32 or loop64 (AtomicReadModifyWriteRow), by the width.
    CompareExchange, ///< The width's lock cmpxchg (AtomicWidthRow::compareExchange).
};

/// An immediate of a trap site's table (machine::ExpansionSlot::TableImmediate), computed of its pseudo's
/// code.
enum class TrapSiteImmediate : uint8_t
{
    PendingWord, ///< PendingAbrupt's first word (machine::pendingTrapWord()) of its code, its subject
                 ///< present.
    /// PendingAbrupt's first word of a shared trap site's code, no subject present (TrapSiteBody, #541's L1).
    PendingWordAbsent,
};

/// A form of a compare branch's table (machine::expansionTableForm()), chosen by its pseudo's operands
/// (#541's L1).
enum class BranchForm : uint8_t
{
    Comparison, ///< Its folded comparison's form: cmp, test, ucomiss or ucomisd (its immediate 0).
};

/// An immediate of a compare branch's table, computed of its pseudo's operands.
enum class BranchImmediate : uint8_t
{
    InverseCondition, ///< The inverse of its condition (its immediate 1): the jcc to its false edge.
};

/// An operand of a switch's table (machine::ExpansionSlot::TableOperand), made of its pseudo's registers.
enum class SwitchOperand : uint8_t
{
    TableAddress, ///< The jump table's address, rip-relative (the switch's own constant label).
    Entry,        ///< The entry [table + index × 4]: the target's 32-bit displacement from the table.
};

/// An immediate of a poll's table (machine::ExpansionSlot::TableImmediate), computed of its pseudo's site
/// (#541's L2).
enum class PollImmediate : uint8_t
{
    Site, ///< Its runtime::PollSite: PollSlow's word.
    /// Where its fast path enters its slow path past the flag: Below (a borrow) where its site charges a
    /// step, else Equal (a countdown of 0).
    ExhaustedCondition,
};

/// An operand of a poll's table (machine::ExpansionSlot::TableOperand), made of its registers.
enum class PollOperand : uint8_t
{
    StepWord,      ///< The interrupter's step word, [flag]: at a Poll's flag operand's register.
    InterruptByte, ///< The step word's interrupt byte, [rax + 7]: at the address a stored poll loaded.
};

/// A form of a frame's table (#541's L3, FrameRows.def), chosen by the function's frame.
enum class FrameForm : uint8_t
{
    BodyAdd,     ///< The native check's add of the frame's body to the floor: its imm8 form or its imm32 one.
    DepthCharge, ///< The entry's charge of the call depth's one, at its counter's width (counterStepOf()).
    /// The entry's charge of its stack values: an immediate's form, or a register's past INT32_MAX.
    CostCharge,
};

/// An immediate of a frame's table, computed of the function's frame.
enum class FrameImmediate : uint8_t
{
    EntrySite,           ///< runtime::PollSite::FunctionEntry: the entry poll's PollSlow word.
    AllocationOperation, ///< The UnwindOperation of the prologue's allocation (x86AllocationOf()).
    ProbePage,           ///< The bytes the probe walks down a page at a time by (ProbePageBytes).
    MostPops,            ///< The most entries one incsspq pops (ShadowStackRow::mostPopsPerInstruction).
};

/// An operand of a frame's table: a memory operand of its fixed registers.
enum class FrameOperand : uint8_t
{
    AtScratch,       ///< [rax]: the page the probe touches.
    AtInterruptByte, ///< [rax + 7]: the interrupt byte of the step word whose address the entry poll loaded.
    AtStack,         ///< [rsp]: the new stack pointer, touched below the frame.
    BelowPushes,     ///< [rbp − pushed]: the pushes' bottom, which an allocation past INT32_MAX goes back to.
    AtFrame,         ///< [rbp]: the frame link, which a tail call's leave makes rsp (#541's L5).
    /// [rbp − 8]: the context slot a landing pad reloads r14 from (contextSlot(), #541's L6).
    ContextSlot,
};

/// A form of a stack parameter's load (Pseudo::LoadIncoming*): the slot class's load into its register.
enum class IncomingForm : uint8_t
{
    Load, ///< slotLoadOf() of its pseudo's slot class and its register.
};

/// An operand of a stack parameter's load.
enum class IncomingOperand : uint8_t
{
    Slot, ///< Its slot above the frame: [rsp + the frame's bytes + its offset].
};

/// A form of a vector constant's table (Pseudo::LoadVectorConstant).
enum class VectorConstantForm : uint8_t
{
    Idiom, ///< pxor or pcmpeqd of its register with itself, or their VEX forms (vectorIdiomOf()).
};

/// An operand of a vector constant's table.
enum class VectorConstantOperand : uint8_t
{
    Pool, ///< Its entry in the module's pool, RIP-relative (P5b Decision D11).
};

/// How a memory.copy's fast path moves its bytes.
enum class CopyTransfer : uint8_t
{
    Call,     ///< A call of the row's copy helper, in either direction.
    RepMovsb, ///< rep movsb inline forward; the row's copy helper where the copy must run backward.
};

/// One memory.copy or memory.fill pseudo-instruction (#541's L7): how its fast path copies, the helper it
/// calls to copy or fill, and the helper its out-of-line path calls on ExecutionState::stubOperands. Its
/// expansion row is its steps; this table is what their table operands and its contract come from.
struct BulkMemoryRow
{
    Pseudo pseudo;              ///< The pseudo-instruction.
    CopyTransfer transfer;      ///< Its fast path's copy (a fill's is a call).
    ExecutionStateField helper; ///< The helper its fast path calls (a copy's only backward under RepMovsb).
    ExecutionStateField stored; ///< The helper its out-of-line path calls on ExecutionState::stubOperands.
    uint8_t memories; ///< How many memories its leading Immediates name: a copy's two, a fill's one.
};

/// The bulk memory pseudo-instructions. A shared memory's backward copy calls the vector kernel
/// (sharedCopyBytes): a backward rep movsb has no fast-string microcode and moves about a byte a cycle.
inline constexpr auto BulkMemoryTable = std::to_array<BulkMemoryRow>({
    { .pseudo = Pseudo::CopyMemory,
      .transfer = CopyTransfer::Call,
      .helper = ExecutionStateField::CopyBytes,
      .stored = ExecutionStateField::CopyStored,
      .memories = 2 },
    { .pseudo = Pseudo::SharedCopyMemory,
      .transfer = CopyTransfer::RepMovsb,
      .helper = ExecutionStateField::SharedCopyBytes,
      .stored = ExecutionStateField::SharedCopyStored,
      .memories = 2 },
    { .pseudo = Pseudo::FillMemory,
      .transfer = CopyTransfer::Call,
      .helper = ExecutionStateField::FillBytes,
      .stored = ExecutionStateField::FillStored,
      .memories = 1 },
    { .pseudo = Pseudo::SharedFillMemory,
      .transfer = CopyTransfer::Call,
      .helper = ExecutionStateField::SharedFillBytes,
      .stored = ExecutionStateField::SharedFillStored,
      .memories = 1 },
});

/// @return The row of the bulk memory pseudo-instruction @p pseudo; none for any other.
[[nodiscard]] constexpr BulkMemoryRow const* bulkMemoryRowOf(Pseudo pseudo) noexcept
{
    auto const row = std::ranges::find(BulkMemoryTable, pseudo, &BulkMemoryRow::pseudo);
    return row == BulkMemoryTable.end() ? nullptr : &*row;
}

/// An immediate of a bulk memory operation's table (machine::ExpansionSlot::TableImmediate), computed of its
/// operands (#541's L7).
enum class BulkImmediate : uint8_t
{
    NegatedSpan,      ///< -span: the test of its ends' bitwise or against its offset span.
    SpanLessOne,      ///< span - 1: the mask of an offset under the guard.
    GranuleLessOne,   ///< runtime::BulkPollBytes - 1: count - 1 below it is one granule.
    CountSpanLessOne, ///< CopyCountSpan - 1: the mask of the count under the guard.
};

/// An operand of a bulk memory operation's table (machine::ExpansionSlot::TableOperand), made of its fixed
/// registers (destination r10, source or value r11, count rax), the host's argument registers its checks use
/// (copyMemory()'s scratch, source end, source view and destination view, the first four), its memories and
/// its row (#541's L7).
enum class BulkOperand : uint8_t
{
    AtInterruptByte,       ///< [scratch + 7]: the step word's interrupt byte.
    CountLessOne,          ///< [rax - 1].
    DestinationEnd,        ///< [r10 + rax].
    SourceEnd,             ///< [r11 + rax].
    DestinationViewSource, ///< [r14 + memory0] for memory 0, else [r14 + memories].
    DestinationViewEntry,  ///< [destination view + memory × 8]: another memory's view among the memories'.
    SourceViewSource,      ///< As DestinationViewSource, of the source memory.
    SourceViewEntry,       ///< As DestinationViewEntry, of the source memory, into the source view.
    DestinationBytes,      ///< [destination view + bytes].
    SourceBytes,           ///< [source view + bytes].
    FromBase,              ///< [view + base] of the source: the destination's view within one memory.
    DestinationBase,       ///< [destination view + base].
    ToPastFrom,            ///< [from + r10]: the destination's address within one memory.
    CopyTo,                ///< The transfer's destination register: rdi under rep movsb, else argument 0.
    CopyFrom,              ///< Its source register: rsi, else argument 1.
    CopyCountRegister,     ///< Its count register: rcx, else argument 2.
    Helper,                ///< [r15 + the row's helper].
    StoredHelper,          ///< [r15 + the row's stored helper].
    StubOperand0,          ///< ExecutionState::stubOperands[0], and on.
    StubOperand1,
    StubOperand2,
    StubOperand3,
    StubOperand4,
};

/// A form of a call's table (#541's L4): an element's of a dispatched call's host path (its trait's
/// elementForm()), by its type.
enum class CallForm : uint8_t
{
    LoadSlot,  ///< A parameter's load from its stack slot, at its type's own width (ValueFormRow::load).
    StoreCell, ///< Its store into its cell (ValueFormRow::store).
    LoadCell,  ///< A result's load from its cell.
    /// A result's store to its stack slot, whole: a v128's 16 bytes, any other's word (movsd or mov).
    StoreSlot,
};

/// An operand of a call's table: a memory operand of its fixed registers, or the host path's keeper of the
/// function address.
enum class CallOperand : uint8_t
{
    RowCode,     ///< [r10 + code]: the dispatch row's compiled code, null for a host function's.
    RowContext,  ///< [r10 + context]: its instance's context, or a typed leaf host's record.
    RowAddress,  ///< [r10 + address]: its function's address.
    StubEntry,   ///< [rax + 8 × stub]: the stub's entry in the execution state's table.
    ContextSlot, ///< [rbp − 8]: the frame's context slot (ContextLayout.hpp's contextSlot()).
    HostAddress, ///< xmm14: the function address, kept there until CallHost's call.
    // A tail call's (#541's L5).
    LinkLow,       ///< [rbp]: the frame link's first word, the caller's rbp.
    LinkHigh,      ///< [rbp + 8]: its second, the return address.
    MovedLink,     ///< [rbp + delta]: where the link moves, the incoming area's bytes less the callee's.
    MovedLinkHigh, ///< [rbp + delta + 8].
    /// [rsp + the stub's outgoing bytes]: where a host tail path keeps the forwarded result pointer.
    PointerSlot,
    ResultPointer, ///< The forwarded result pointer's register under the internal convention.
    BelowPushes,   ///< [rbp − pushed]: a host tail path's epilogue's, as FrameOperand::BelowPushes.
};

/// A part of an element of a tail call's words (machine::ExpansionIteration::TailWords, #541's L5).
enum class TailElement : uint8_t
{
    Source, ///< Where the word lies in the outgoing area: [rsp + 8 × index].
    Target, ///< Where it goes, above the frame link: [rbp + 16 + 8 × index].
};

/// An immediate of a call's table.
enum class CallImmediate : uint8_t
{
    PoppedBytes, ///< The bytes of the stack arguments its callee popped (callee-pop, P5b Decision D7).
};

/// A part of an element of a host path's lists (machine::ExpansionIteration::Parameters, ResultCells).
enum class CallElement : uint8_t
{
    /// The register it is passed in, or for one on the stack the one it goes through: a parameter's rax (a
    /// Ref), xmm15 (a float or a v128) or r10; a result's r10 or xmm15.
    Value,
    Slot,     ///< Its stack slot: a parameter's [rsp + offset], a result's past the arguments.
    Cell,     ///< Its cell's first word, [r11 + 16 × index].
    CellHigh, ///< Its cell's second word.
};

/// One pseudo-instruction's body.
struct ExpansionRow
{
    Pseudo pseudo;                                                           ///< The pseudo it expands.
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

    /// The atomic loop's table form @p form.
    consteval uint16_t table(AtomicLoopForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The form @p mnemonic.
    consteval uint16_t form(Mnemonic mnemonic) noexcept
    {
        return std::to_underlying(mnemonic);
    }

    // The atomic loop's operands: its operation, width, memory operand, operand, what the bytes held (rax)
    // and its scratch register.
    inline constexpr auto LoopAccess = slot(ExpansionSlot::Operand2);  ///< The memory operand.
    inline constexpr auto LoopValue = slot(ExpansionSlot::Operand3);   ///< The operand.
    inline constexpr auto LoopOld = slot(ExpansionSlot::Operand4);     ///< rax: what the bytes held.
    inline constexpr auto LoopScratch = slot(ExpansionSlot::Operand5); ///< What the loop stores.

    // A subject trap's operands: its condition, code, subject and, where it stores one, countdown.
    inline constexpr auto TrapCondition =
        slot(ExpansionSlot::Operand0);                                 ///< Its jcc's condition, an immediate.
    inline constexpr auto TrapSubject = slot(ExpansionSlot::Operand2); ///< The subject's register.
    inline constexpr auto TrapCountdown = slot(ExpansionSlot::Operand3); ///< The step countdown's, if named.
    /// PendingAbrupt's first word of its code.
    inline constexpr auto PendingWord = tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWord));
    /// Where the pseudo names the step countdown (its operand 3).
    inline constexpr auto Counted = machine::ExpansionFacts { machine::ExpansionFact::CountdownOperand };

    /// A compare branch's table form @p form.
    constexpr uint16_t table(BranchForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    // A branch's facts (#541's L1): which edge falls through, and whether the flags hold its zero test.
    inline constexpr auto TrueNext = machine::ExpansionFacts { machine::ExpansionFact::TrueEdgeNext };
    inline constexpr auto EitherNext = machine::ExpansionFacts { machine::ExpansionFact::TrueEdgeNext,
                                                                 machine::ExpansionFact::FalseEdgeNext };
    inline constexpr auto FlagsSet = machine::ExpansionFacts { machine::ExpansionFact::ConditionFlagsSet };
    // A switch's facts: its guard, Branch or Clamp, else Bounded (SwitchGuard).
    inline constexpr auto SwitchBranched = machine::ExpansionFacts { machine::ExpansionFact::SwitchBranches };
    inline constexpr auto SwitchClamped = machine::ExpansionFacts { machine::ExpansionFact::SwitchClamps };

    // A pseudo's operands by position, as the register allocator left them.
    inline constexpr auto Operand0 = slot(ExpansionSlot::Operand0); ///< Its first operand.
    inline constexpr auto Operand1 = slot(ExpansionSlot::Operand1); ///< Its second.
    inline constexpr auto Operand2 = slot(ExpansionSlot::Operand2); ///< Its third.
    inline constexpr auto Operand3 = slot(ExpansionSlot::Operand3); ///< Its fourth.
    inline constexpr auto Operand4 = slot(ExpansionSlot::Operand4); ///< Its fifth.
    inline constexpr auto Operand5 = slot(ExpansionSlot::Operand5); ///< Its sixth.
    /// A compare branch's inverse condition.
    inline constexpr auto InverseCondition =
        tableImmediate(std::to_underlying(BranchImmediate::InverseCondition));
    /// A switch's jump table's address.
    inline constexpr auto JumpTableAddress = tableOperand(std::to_underlying(SwitchOperand::TableAddress));
    /// A switch's jump table's entry of its index.
    inline constexpr auto JumpTableEntry = tableOperand(std::to_underlying(SwitchOperand::Entry));

    // A poll's (#541's L2): its site, its slow path's entry past the flag, the flag, and whether it charges.
    inline constexpr auto PollSiteWord = tableImmediate(std::to_underlying(PollImmediate::Site));
    inline constexpr auto ExhaustedCondition =
        tableImmediate(std::to_underlying(PollImmediate::ExhaustedCondition));
    inline constexpr auto StepWord = tableOperand(std::to_underlying(PollOperand::StepWord));
    inline constexpr auto InterruptByte = tableOperand(std::to_underlying(PollOperand::InterruptByte));
    inline constexpr auto Charges = machine::ExpansionFacts { machine::ExpansionFact::ChargesStep };
    inline constexpr auto StateRegister = role(machine::ExpansionRole::ExecutionState);
    inline constexpr auto ContextRegister = role(machine::ExpansionRole::InstanceContext);
    inline constexpr auto StackRegister = role(machine::ExpansionRole::StackPointer);
    inline constexpr auto PollScratchRegister =
        role(machine::ExpansionRole::Scratch); ///< rax, what a poll clobbers.
    inline constexpr auto KeptBytes = frameValue(machine::FrameQuantity::KeptBytes);
    inline constexpr auto StoredCountdown = stateAddress(StateField::StepsLeft);

    // A bulk memory operation's (#541's L7): the host's argument registers its checks use, its operands (a
    // copy's destination, source and count past its memories, zero and span; a fill's past its memory), its
    // facts, and its table's operands and immediates.
    inline constexpr auto BulkScratch = role(machine::ExpansionRole::StubArgument, 0);
    inline constexpr auto BulkSourceEnd = role(machine::ExpansionRole::StubArgument, 1);
    inline constexpr auto SourceView = role(machine::ExpansionRole::StubArgument, 2);
    inline constexpr auto DestinationView = role(machine::ExpansionRole::StubArgument, 3);
    inline constexpr auto BulkStatus =
        machine::expansion::physical(std::to_underlying(Gpr::Rax)); ///< A stored helper's status.
    inline constexpr auto RepScratch = machine::expansion::physical(std::to_underlying(Gpr::R10));
    inline constexpr auto RepDestination = machine::expansion::physical(std::to_underlying(Gpr::Rdi));
    inline constexpr auto RepSource = machine::expansion::physical(std::to_underlying(Gpr::Rsi));
    inline constexpr auto RepCount = machine::expansion::physical(std::to_underlying(Gpr::Rcx));
    inline constexpr auto CopyZero = slot(ExpansionSlot::Operand2);
    inline constexpr auto CopyDestination = slot(ExpansionSlot::Operand4);
    inline constexpr auto CopySource = slot(ExpansionSlot::Operand5);
    inline constexpr auto CopyCount = operandList(6);
    inline constexpr auto FillZero = slot(ExpansionSlot::Operand1);
    inline constexpr auto FillDestination = slot(ExpansionSlot::Operand3);
    inline constexpr auto FillValue = slot(ExpansionSlot::Operand4);
    inline constexpr auto FillCount = slot(ExpansionSlot::Operand5);
    inline constexpr auto NoFacts = machine::ExpansionFacts {};
    inline constexpr auto Within = machine::ExpansionFacts { machine::ExpansionFact::WithinOneMemory };
    inline constexpr auto Spanned = machine::ExpansionFacts { machine::ExpansionFact::OffsetSpan };
    inline constexpr auto SpannedClamped =
        machine::ExpansionFacts { machine::ExpansionFact::OffsetSpan, machine::ExpansionFact::CountClamped };
    inline constexpr auto DestinationZero =
        machine::ExpansionFacts { machine::ExpansionFact::DestinationMemoryZero };
    inline constexpr auto WithinOrSourceZero =
        machine::ExpansionFacts { machine::ExpansionFact::WithinOneMemory,
                                  machine::ExpansionFact::SourceMemoryZero };
    inline constexpr auto Windows = machine::ExpansionFacts { machine::ExpansionFact::WindowsAbi };

    /// The bulk table's operand @p which.
    consteval machine::ExpansionOperand bulk(BulkOperand which) noexcept
    {
        return tableOperand(std::to_underlying(which));
    }

    /// The bulk table's immediate @p which.
    consteval machine::ExpansionOperand bulk(BulkImmediate which) noexcept
    {
        return tableImmediate(std::to_underlying(which));
    }

    inline constexpr auto BulkInterruptByte = bulk(BulkOperand::AtInterruptByte);
    inline constexpr auto CountLessOne = bulk(BulkOperand::CountLessOne);
    inline constexpr auto DestinationEnd = bulk(BulkOperand::DestinationEnd);
    inline constexpr auto SourceEnd = bulk(BulkOperand::SourceEnd);
    inline constexpr auto DestinationViewSource = bulk(BulkOperand::DestinationViewSource);
    inline constexpr auto DestinationViewEntry = bulk(BulkOperand::DestinationViewEntry);
    inline constexpr auto SourceViewSource = bulk(BulkOperand::SourceViewSource);
    inline constexpr auto SourceViewEntry = bulk(BulkOperand::SourceViewEntry);
    inline constexpr auto DestinationBytes = bulk(BulkOperand::DestinationBytes);
    inline constexpr auto SourceBytes = bulk(BulkOperand::SourceBytes);
    inline constexpr auto FromBase = bulk(BulkOperand::FromBase);
    inline constexpr auto DestinationBase = bulk(BulkOperand::DestinationBase);
    inline constexpr auto ToPastFrom = bulk(BulkOperand::ToPastFrom);
    inline constexpr auto CopyTo = bulk(BulkOperand::CopyTo);
    inline constexpr auto CopyFrom = bulk(BulkOperand::CopyFrom);
    inline constexpr auto CopyCountRegister = bulk(BulkOperand::CopyCountRegister);
    inline constexpr auto CopyHelper = bulk(BulkOperand::Helper);
    inline constexpr auto StoredHelper = bulk(BulkOperand::StoredHelper);
    inline constexpr auto StubOperandAt0 = bulk(BulkOperand::StubOperand0);
    inline constexpr auto StubOperandAt1 = bulk(BulkOperand::StubOperand1);
    inline constexpr auto StubOperandAt2 = bulk(BulkOperand::StubOperand2);
    inline constexpr auto StubOperandAt3 = bulk(BulkOperand::StubOperand3);
    inline constexpr auto StubOperandAt4 = bulk(BulkOperand::StubOperand4);
    inline constexpr auto NegatedSpan = bulk(BulkImmediate::NegatedSpan);
    inline constexpr auto SpanLessOne = bulk(BulkImmediate::SpanLessOne);
    inline constexpr auto GranuleLessOne = bulk(BulkImmediate::GranuleLessOne);
    inline constexpr auto CountSpanLessOne = bulk(BulkImmediate::CountSpanLessOne);

    /// The immediate @p status, what a typed leaf host adapter returned.
    consteval machine::ExpansionOperand statusOf(machine::HostAdapterStatus status) noexcept
    {
        return imm(std::to_underlying(status));
    }

    /// The condition code @p condition, as a jcc's immediate.
    consteval machine::ExpansionOperand conditionOf(ConditionCode condition) noexcept
    {
        return imm(std::to_underlying(condition));
    }

    // A frame's (#541's L3, FrameRows.def): its registers, quantities and table entries, and its facts.
    inline constexpr auto FrameRegister = role(machine::ExpansionRole::FramePointer); ///< rbp.
    inline constexpr auto CountRegister = role(machine::ExpansionRole::Scratch, 1);   ///< r11.
    inline constexpr auto BodyBytes = frameValue(machine::FrameQuantity::FrameBytes);
    inline constexpr auto AllocatedBytes = frameValue(machine::FrameQuantity::AllocatedBytes);
    inline constexpr auto FrameCost = frameValue(machine::FrameQuantity::FrameCost);
    inline constexpr auto PoppedBytes = frameValue(machine::FrameQuantity::PoppedBytes);
    inline constexpr auto EntrySiteWord = tableImmediate(std::to_underlying(FrameImmediate::EntrySite));
    inline constexpr auto AllocationOperation =
        tableImmediate(std::to_underlying(FrameImmediate::AllocationOperation));
    inline constexpr auto ProbePage = tableImmediate(std::to_underlying(FrameImmediate::ProbePage));
    inline constexpr auto MostPops = tableImmediate(std::to_underlying(FrameImmediate::MostPops));
    inline constexpr auto AtScratch = tableOperand(std::to_underlying(FrameOperand::AtScratch));
    inline constexpr auto AtInterruptByte = tableOperand(std::to_underlying(FrameOperand::AtInterruptByte));
    inline constexpr auto AtStack = tableOperand(std::to_underlying(FrameOperand::AtStack));
    inline constexpr auto BelowPushes = tableOperand(std::to_underlying(FrameOperand::BelowPushes));
    inline constexpr auto AtFrame = tableOperand(std::to_underlying(FrameOperand::AtFrame));
    inline constexpr auto ContextSlotAddress = tableOperand(std::to_underlying(FrameOperand::ContextSlot));
    /// rax: the unwound exit's status, then the shadow stack's entries to pop and the landing pad's address
    /// (#541's L6).
    inline constexpr auto ResumeScratch = role(machine::ExpansionRole::Scratch, 0);
    /// The pre-frame trap site of CallStackExhausted, which every check of the entry branches to.
    inline constexpr auto PreFrameTrap = functionLabel(FunctionLabel::TrapSite);
    inline constexpr auto PopCount = role(machine::ExpansionRole::Scratch, 0); ///< rax: the entries to pop.
    inline constexpr auto PopChunk =
        machine::expansion::physical(std::to_underlying(Gpr::Rcx)); ///< rcx: what one incsspq pops.

    /// The frame's table form @p form.
    consteval uint16_t frameTable(FrameForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The UnwindOperation @p operation, as an unwind step's immediate.
    consteval machine::ExpansionOperand unwindOperation(UnwindOperation operation) noexcept
    {
        return imm(std::to_underlying(operation));
    }

    using enum machine::ExpansionFact;
    inline constexpr auto IntelCetCode = machine::ExpansionFacts { IntelCet };
    inline constexpr auto EntryPolls = machine::ExpansionFacts { Charged }; ///< The FunctionEntry poll.
    inline constexpr auto FrameCharged = machine::ExpansionFacts { ChargesFrame };
    inline constexpr auto FrameChecked = machine::ExpansionFacts { ChecksFrame };
    inline constexpr auto CostIsWide = machine::ExpansionFacts { LargeFrameCost };
    inline constexpr auto FrameChargedWide = machine::ExpansionFacts { ChargesFrame, LargeFrameCost };
    inline constexpr auto NativeCheck = machine::ExpansionFacts { ChecksNativeStack };
    inline constexpr auto NativeCheckOfNoBody = machine::ExpansionFacts { ChecksNativeStack, EmptyFrame };
    inline constexpr auto NativeCheckOfWideBody = machine::ExpansionFacts { ChecksNativeStack, LargeFrame };
    inline constexpr auto NoOrWideBody = machine::ExpansionFacts { EmptyFrame, LargeFrame };
    inline constexpr auto ProbesPages = machine::ExpansionFacts { Probes };
    inline constexpr auto AllocatesSome = machine::ExpansionFacts { Allocates };
    inline constexpr auto AllocatesWide = machine::ExpansionFacts { LargeAllocation };
    inline constexpr auto TouchesBelow = machine::ExpansionFacts { ProbesBelow };
    inline constexpr auto CalleeCleans = machine::ExpansionFacts { CalleeCleanup }; ///< A ret that pops.
    inline constexpr auto Idiom = machine::ExpansionFacts { VectorIdiom };
    inline constexpr auto Vex = machine::ExpansionFacts { VexEncoded };
    inline constexpr auto IdiomInVex = machine::ExpansionFacts { VectorIdiom, VexEncoded };

    // A call's (#541's L4): its facts, its table's operands and immediate, its registers, and its host
    // path's elements' parts.
    inline constexpr auto ExitsRecorded = machine::ExpansionFacts { RecordsExits };
    inline constexpr auto PopsStackArguments = machine::ExpansionFacts { PopsArguments };
    inline constexpr auto ReloadsContext = machine::ExpansionFacts { KeepsContext };
    inline constexpr auto LoadsContext = machine::ExpansionFacts { ContextAlwaysLoaded };
    inline constexpr auto ExitLeft = machine::ExpansionFacts { LeavesExitFrame };
    inline constexpr auto ExitLeftAndRecorded = machine::ExpansionFacts { LeavesExitFrame, RecordsExits };
    inline constexpr auto RowCode = tableOperand(std::to_underlying(CallOperand::RowCode));
    inline constexpr auto RowContext = tableOperand(std::to_underlying(CallOperand::RowContext));
    inline constexpr auto RowAddress = tableOperand(std::to_underlying(CallOperand::RowAddress));
    inline constexpr auto StubEntry = tableOperand(std::to_underlying(CallOperand::StubEntry));
    inline constexpr auto CallContextSlot = tableOperand(std::to_underlying(CallOperand::ContextSlot));
    inline constexpr auto HostAddress = tableOperand(std::to_underlying(CallOperand::HostAddress));
    inline constexpr auto CalleePopped = tableImmediate(std::to_underlying(CallImmediate::PoppedBytes));
    /// rax: a stub table's address, an exit's return address, the host function's address.
    inline constexpr auto CallScratch = machine::expansion::physical(std::to_underlying(Gpr::Rax));
    /// r11: a row's code, a typed leaf host's record and the status its adapter left, the host scratch's
    /// cells.
    inline constexpr auto RowScratch = machine::expansion::physical(std::to_underlying(Gpr::R11));
    inline constexpr auto RefScratch = machine::expansion::physical(std::to_underlying(Gpr::R10));
    inline constexpr auto RefHighScratch = machine::expansion::physical(std::to_underlying(Gpr::R9));
    /// r8: the forwarded result pointer, read back after a host tail path's call (#541's L5).
    inline constexpr auto PointerScratch = machine::expansion::physical(std::to_underlying(Gpr::R8));

    // A tail call's (#541's L5): its facts, its frame link's words and the host tail path's slots.
    inline constexpr auto LinkMoves = machine::ExpansionFacts { CoversFrame };
    inline constexpr auto LinkOpens = machine::ExpansionFacts { OpensLinkRange };
    inline constexpr auto ToCallee = machine::ExpansionFacts { JumpsToCallee };
    inline constexpr auto CalleeLoaded = machine::ExpansionFacts { LoadsCallee };
    inline constexpr auto LinkLow = tableOperand(std::to_underlying(CallOperand::LinkLow));
    inline constexpr auto LinkHigh = tableOperand(std::to_underlying(CallOperand::LinkHigh));
    inline constexpr auto MovedLink = tableOperand(std::to_underlying(CallOperand::MovedLink));
    inline constexpr auto MovedLinkHigh = tableOperand(std::to_underlying(CallOperand::MovedLinkHigh));
    inline constexpr auto PointerSlot = tableOperand(std::to_underlying(CallOperand::PointerSlot));
    inline constexpr auto ResultPointer = tableOperand(std::to_underlying(CallOperand::ResultPointer));
    inline constexpr auto TailBelowPushes = tableOperand(std::to_underlying(CallOperand::BelowPushes));

    /// The part @p part of a tail call's word.
    consteval machine::ExpansionOperand tailPart(TailElement part) noexcept
    {
        return element(std::to_underlying(part));
    }

    /// The call's table form @p form.
    consteval uint16_t table(CallForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The part @p part of a host path's element.
    consteval machine::ExpansionOperand part(CallElement part) noexcept
    {
        return element(std::to_underlying(part));
    }

    /// A stack parameter's load form @p form.
    constexpr uint16_t table(IncomingForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// A vector constant's form @p form.
    constexpr uint16_t table(VectorConstantForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    inline constexpr auto IncomingSlot = tableOperand(std::to_underlying(IncomingOperand::Slot));
    inline constexpr auto PoolEntry = tableOperand(std::to_underlying(VectorConstantOperand::Pool));

    // A body's local labels.
    inline constexpr auto Again = uint8_t { 0 }; ///< The atomic loop's start: its copy of rax.
    inline constexpr auto Site = uint8_t { 0 };  ///< A subject trap's site: its section's entry.
    inline constexpr auto Exhausted =
        uint8_t { 0 };                          ///< A poll's borrow undone, which falls into its slow path.
    inline constexpr auto Slow = uint8_t { 1 }; ///< A poll's slow path.
    /// The prologue's pre-frame range, an exhausted countdown's borrow undone in it.
    inline constexpr auto EntryExhausted = uint8_t { 0 };
    inline constexpr auto EntrySlow = uint8_t { 1 }; ///< The entry poll's slow path.
    inline constexpr auto Probe = uint8_t { 0 };     ///< The probe's loop.
    inline constexpr auto PopDone = uint8_t { 0 };   ///< Past the shadow stack's pop.
    inline constexpr auto PopLoop = uint8_t { 1 };   ///< The pop's loop.
    inline constexpr auto PopLast = uint8_t { 2 };   ///< The pop's last chunk.
    // A bulk memory operation's labels (#541's L7).
    inline constexpr auto PastSpan = uint8_t { 0 };       ///< Its ranges checked out of line past the span.
    inline constexpr auto BulkExhausted = uint8_t { 1 };  ///< Its borrow undone, falling into its slow path.
    inline constexpr auto BulkSlow = uint8_t { 2 };       ///< Its slow path.
    inline constexpr auto PastSpanRejoin = uint8_t { 3 }; ///< Where the checks past the span go back to.
    inline constexpr auto CopyForwards = uint8_t { 4 };   ///< A shared copy's rep movsb.
    inline constexpr auto CopyDone = uint8_t { 5 };       ///< Past its transfer.

    // A call's (#541's L4).
    inline constexpr auto SameContext =
        uint8_t { 0 }; ///< Past a dispatched call's move of the row's context.
    inline constexpr auto StubReturned = uint8_t { 0 }; ///< A stub call's return address.
    // HostCallBody's.
    inline constexpr auto HostEntry = uint8_t { 0 }; ///< The path: its section's entry.
    inline constexpr auto LeafCall = uint8_t { 1 };  ///< The typed leaf adapter's call.
    inline constexpr auto NotTaken =
        uint8_t { 2 }; ///< Where the adapter did not make the call, or it failed.
    inline constexpr auto GenericCall = uint8_t { 3 }; ///< The generic path: the call through CallHost.
    inline constexpr auto CellResults = uint8_t { 4 }; ///< The results in the host scratch's cells.
    /// HostTailBody's generic path as a context callable's typed leaf takes it, where the function records
    /// exits.
    inline constexpr auto ContextCallable = uint8_t { 5 };
    // A tail call's (#541's L5).
    inline constexpr auto TailShuffle = uint8_t { 1 }; ///< Its frame link's move: its section's entry.

    /// The row of @p pseudo, of @p steps.
    consteval ExpansionRow rowOf(Pseudo pseudo, std::initializer_list<machine::ExpansionStep> steps) noexcept
    {
        auto row = ExpansionRow { .pseudo = pseudo, .count = static_cast<uint8_t>(steps.size()) };
        std::ranges::copy(steps, row.steps.begin());
        return row;
    }
} // namespace expansionRows

// A step as it is, and one where a frame's link stays (a tail call's).
#define ISOLINE_X86_64_ALWAYS(...) __VA_ARGS__

// The canonical epilogue an unwinder recognizes, every OS ABI's (#541's L3, L5), its steps each as If(step)
// has them: rsp back to the pushes, from rsp itself, or for an allocation no imm32 holds from the frame
// pointer (Below, [rbp − pushed]); the pops in reverse of the pushes, rbp last; then ret, which pops the
// function's own stack arguments too under the internal convention (callee-pop, P5b Decision D7).
// Pseudo::Return's row, and a host tail path's.
#define ISOLINE_X86_64_EPILOGUE(If, Below)                                                             \
    If(when(AllocatesWide, instruction(form(Mnemonic::Lea64RM), { StackRegister, (Below) }))),         \
        If(when(AllocatesSome,                                                                         \
                unless(AllocatesWide,                                                                  \
                       instruction(form(Mnemonic::Add64RI), { StackRegister, AllocatedBytes })))),     \
        forEach(machine::ExpansionIteration::RestoredRegisters),                                       \
        If(instruction(form(Mnemonic::Pop64R), { element() }, ExpansionAccess::Memory)), endForEach(), \
        If(instruction(form(Mnemonic::Pop64R), { FrameRegister }, ExpansionAccess::Memory)),           \
        If(unless(CalleeCleans, instruction(form(Mnemonic::Ret), {}))),                                \
        If(when(CalleeCleans, instruction(form(Mnemonic::RetI16), { PoppedBytes })))

/// Every pseudo's body that is steps (ExpansionRows.def).
inline constexpr auto ExpansionRowTable = [] {
    using namespace expansionRows;
    return std::to_array<ExpansionRow>({
#define ISOLINE_X86_64_EXPANSION_ROW(PseudoName, ...) rowOf(Pseudo::PseudoName, { __VA_ARGS__ }),
#include <isoline/compiler/x86_64/ExpansionRows.def>
#undef ISOLINE_X86_64_EXPANSION_ROW
    });
}();

/// The shared trap site of a code (#541's L1), which a Trap or TrapIf branches to (FunctionLabel::TrapSite)
/// and FunctionEmitter::emitExits() emits once per code, phase and countdown, after the body's paths: the
/// step countdown stored first where the site names it (its operand 0, CountdownOperand), PendingAbrupt's
/// kind, code and no subject in one store, and on to the module's trap exit.
inline constexpr auto TrapSiteBody = [] {
    using namespace expansionRows;
    return std::to_array<machine::ExpansionStep>({
        when(Counted,
             instruction(form(Mnemonic::Mov64MR),
                         { stateAddress(StateField::StepsLeft), Operand0 },
                         ExpansionAccess::Memory)),
        instruction(form(Mnemonic::Mov32MI),
                    { stateAddress(StateField::Pending),
                      tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWordAbsent)) },
                    ExpansionAccess::Memory),
        branchToFunction(form(Mnemonic::Jmp), { functionLabel(FunctionLabel::TrapExit) }),
    });
}();

static_assert(machine::isWellFormedExpansion(TrapSiteBody) == machine::ExpansionWellFormedness::Ok,
              "the shared trap site's body must be well formed");

// What a host path does with its parameters, before CallHost, and with its results, after (#541's L4, L5):
// each parameter to its cell, each result from its cell, as machine::HostCellTable's row of its type says
// (HostCallBody).
#define ISOLINE_X86_64_HOST_PARAMETERS                                                                      \
    forEach(ExpansionIteration::Parameters),                                                                \
        unless(Passed,                                                                                      \
               instruction(table(CallForm::LoadSlot),                                                       \
                           { part(CallElement::Value), part(CallElement::Slot) },                           \
                           ExpansionAccess::Memory)),                                                       \
        when(Reference, instruction(form(Mnemonic::Movzx32R16), { RefScratch, part(CallElement::Value) })), \
        when(Reference,                                                                                     \
             instruction(form(Mnemonic::Mov64MR),                                                           \
                         { part(CallElement::Cell), RefScratch },                                           \
                         ExpansionAccess::Memory)),                                                         \
        when(Reference, instruction(form(Mnemonic::Mov64RR), { RefScratch, part(CallElement::Value) })),    \
        when(Reference, instruction(form(Mnemonic::Shr64RI8), { RefScratch, Shift })),                      \
        when(Reference,                                                                                     \
             instruction(form(Mnemonic::Mov64MR),                                                           \
                         { part(CallElement::CellHigh), RefScratch },                                       \
                         ExpansionAccess::Memory)),                                                         \
        unless(ReferenceOrVector,                                                                           \
               instruction(form(Mnemonic::Mov64MI32),                                                       \
                           { part(CallElement::Cell), imm(0) },                                             \
                           ExpansionAccess::Memory)),                                                       \
        unless(ReferenceOrVector,                                                                           \
               instruction(form(Mnemonic::Mov64MI32),                                                       \
                           { part(CallElement::CellHigh), imm(0) },                                         \
                           ExpansionAccess::Memory)),                                                       \
        unless(Reference,                                                                                   \
               instruction(table(CallForm::StoreCell),                                                      \
                           { part(CallElement::Cell), part(CallElement::Value) },                           \
                           ExpansionAccess::Memory)),                                                       \
        endForEach()
#define ISOLINE_X86_64_HOST_RESULTS                                                                         \
    forEach(ExpansionIteration::ResultCells),                                                               \
        when(Reference,                                                                                     \
             instruction(form(Mnemonic::Movzx32M16),                                                        \
                         { part(CallElement::Value), part(CallElement::Cell) },                             \
                         ExpansionAccess::Memory)),                                                         \
        when(Reference,                                                                                     \
             instruction(form(Mnemonic::Mov32RM),                                                           \
                         { RefHighScratch, part(CallElement::CellHigh) },                                   \
                         ExpansionAccess::Memory)),                                                         \
        when(Reference, instruction(form(Mnemonic::Shl64RI8), { RefHighScratch, Shift })),                  \
        when(Reference, instruction(form(Mnemonic::Or64RR), { part(CallElement::Value), RefHighScratch })), \
        unless(Reference,                                                                                   \
               instruction(table(CallForm::LoadCell),                                                       \
                           { part(CallElement::Value), part(CallElement::Cell) },                           \
                           ExpansionAccess::Memory)),                                                       \
        unless(Passed,                                                                                      \
               instruction(table(CallForm::StoreSlot),                                                      \
                           { part(CallElement::Slot), part(CallElement::Value) },                           \
                           ExpansionAccess::Memory)),                                                       \
        endForEach()

/// A dispatched call's path for a host function's row (#541's L4), an out-of-line section of its own that
/// CallDispatched branches to (FunctionLabel::HostPath) and goes back from (Resume). Every register but r14,
/// r15 and those the internal convention preserves is free here: the call declared them clobbered. r11 the
/// host scratch's cells; r10 the row until the function address is read from it into xmm14, where it waits
/// for the stub's call, and then, with xmm15, a value read from the stack; rax a stack Ref's word; r9 a
/// temporary once the call returned.
///
/// First, where the signature is one a typed leaf host function may have
/// (docs/design/typed-host-functions.md) and the module holds adapters: r11 the row's record, if it has one,
/// and a call of the signature's adapter, its status then in r11 (HostAdapterStatus). A context callable may
/// throw (the record's bit 0): where the function records exits, this one's first, as CallHost's; a leaf
/// records none, so that no pair outlives its call. Its one result is in its register, several in the cells.
/// Otherwise the generic path makes the call, nothing being done yet; or it failed: the pending exit, or the
/// resume sequence, as after CallHost (StubResumed in rax).
///
/// Then the arguments to their cells, as machine::HostCellTable's row of each type says: a Ref's word split
/// in two; a v128's 16 bytes at once; any other's bits in word 0, zero-extended, and 0 in word 1.
/// CallHost of the address, its exit the dispatched call's site (P5b Decision D15), a failed status to the
/// unwound exit, or, where the function records none, the pending exit. The results from their cells to
/// their registers, or through one to the outgoing result area.
inline constexpr auto HostCallBody = [] {
    using namespace expansionRows;
    using machine::ExpansionIteration;
    constexpr auto Typed = machine::ExpansionFacts { TypedLeaf };
    constexpr auto TypedAndRecorded = machine::ExpansionFacts { TypedLeaf, RecordsExits };
    constexpr auto Several = machine::ExpansionFacts { ResultsInCells };
    constexpr auto TypedAndSeveral = machine::ExpansionFacts { TypedLeaf, ResultsInCells };
    constexpr auto Reference = machine::ExpansionFacts { ElementReference };
    constexpr auto ReferenceOrVector = machine::ExpansionFacts { ElementReference, ElementVector };
    constexpr auto Passed = machine::ExpansionFacts { ElementInRegister };
    constexpr auto Shift = imm(intermediate::RefWordAddressShift);
    return machine::measured(std::to_array<machine::ExpansionStep>({
        defer(DeferredOrder::Body, HostEntry),
        when(Typed,
             instruction(form(Mnemonic::Mov64RM), { RowScratch, RowContext }, ExpansionAccess::Memory)),
        when(Typed, instruction(form(Mnemonic::Test64RR), { RowScratch, RowScratch })),
        when(Typed,
             branchTo(form(Mnemonic::Jcc), { conditionOf(ConditionCode::Equal), label() }, GenericCall)),
        when(TypedAndRecorded, instruction(form(Mnemonic::Test64RI), { RowScratch, imm(1) })),
        when(TypedAndRecorded,
             branchTo(form(Mnemonic::Jcc), { conditionOf(ConditionCode::Equal), label() }, LeafCall)),
        when(TypedAndRecorded,
             branchToFunction(form(Mnemonic::Lea64RM),
                              { CallScratch, functionLabel(FunctionLabel::ReturnSite) })),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::Mov64MR),
                         { stateAddress(StateField::ExitReturnAddress), CallScratch },
                         ExpansionAccess::Memory)),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::Mov64MR),
                         { stateAddress(StateField::ExitFramePointer), FrameRegister },
                         ExpansionAccess::Memory)),
        when(TypedAndRecorded, bind(LeafCall)),
        when(Typed, branchToFunction(form(Mnemonic::Call), { functionLabel(FunctionLabel::HostAdapter) })),
        when(Typed, instruction(form(Mnemonic::Test64RR), { RowScratch, RowScratch })),
        when(Typed,
             branchTo(form(Mnemonic::Jcc), { conditionOf(ConditionCode::NotEqual), label() }, NotTaken)),
        when(TypedAndSeveral, branchTo(form(Mnemonic::Jmp), { label() }, CellResults)),
        when(
            Typed,
            unless(Several, branchToFunction(form(Mnemonic::Jmp), { functionLabel(FunctionLabel::Resume) }))),
        when(Typed, bind(NotTaken)),
        when(Typed,
             instruction(form(Mnemonic::Cmp64RI8),
                         { RowScratch, statusOf(machine::HostAdapterStatus::Generic) })),
        when(Typed,
             branchTo(form(Mnemonic::Jcc), { conditionOf(ConditionCode::Equal), label() }, GenericCall)),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::Cmp64RI8),
                         { RowScratch, statusOf(machine::HostAdapterStatus::Resumed) })),
        when(TypedAndRecorded,
             branchToFunction(
                 form(Mnemonic::Jcc),
                 { conditionOf(ConditionCode::NotEqual), functionLabel(FunctionLabel::PendingExit) })),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::Mov64RI), { CallScratch, imm(static_cast<int32_t>(StubResumed)) })),
        when(TypedAndRecorded,
             branchToFunction(form(Mnemonic::Jmp), { functionLabel(FunctionLabel::UnwoundExit) })),
        when(Typed,
             unless(ExitsRecorded,
                    branchToFunction(form(Mnemonic::Jmp), { functionLabel(FunctionLabel::PendingExit) }))),
        when(Typed, bind(GenericCall)),
        instruction(form(Mnemonic::Mov64RM),
                    { RowScratch, stateAddress(StateField::HostScratch) },
                    ExpansionAccess::Memory),
        instruction(form(Mnemonic::MovdXM), { HostAddress, RowAddress }, ExpansionAccess::Memory),
        ISOLINE_X86_64_HOST_PARAMETERS,
        instruction(form(Mnemonic::MovqRX), { CallScratch, HostAddress }),
        stubCall(std::to_underlying(RuntimeStub::CallHost), { StateRegister, ContextRegister, CallScratch }),
        when(TypedAndSeveral, bind(CellResults)),
        instruction(form(Mnemonic::Mov64RM),
                    { RowScratch, stateAddress(StateField::HostScratch) },
                    ExpansionAccess::Memory),
        ISOLINE_X86_64_HOST_RESULTS,
        branchToFunction(form(Mnemonic::Jmp), { functionLabel(FunctionLabel::Resume) }),
        endDefer(),
    }));
}();

// Its one section is entered from the call's own body (FunctionLabel::HostPath), not from this one: of the
// checks isWellFormedExpansion() makes, it fails only the last, SectionNeverEntered (as arm64's).
static_assert(machine::isWellFormedExpansion(HostCallBody, machine::MaxRoutineSteps)
                  == machine::ExpansionWellFormedness::SectionNeverEntered,
              "a dispatched call's host path must be well formed, its section entered from the call's body");

/// A dispatched tail call's path for a host function's row (#541's L5), an out-of-line section of its own
/// that TailCallDispatched branches to (FunctionLabel::HostPath) before the frame is left: HostCallBody's
/// call from the frame as it is, then the function's epilogue, which returns the host's results as the
/// function's. Its typed leaf branch keeps the forwarded result pointer first (HiddenResult); a context
/// callable may throw, and where the function records exits its tail call's exit is its own return address,
/// which the generic path's CallHost records as the instruction's one Discarded site: a context callable
/// takes the generic path, a leaf records none. The generic path keeps the pointer past its stub's outgoing
/// area, which the tail call reserved (PointerSlot), and reads it back into r8, through which the results in
/// memory go to the caller's area.
inline constexpr auto HostTailBody = [] {
    using namespace expansionRows;
    using machine::ExpansionIteration;
    constexpr auto Typed = machine::ExpansionFacts { TypedLeaf };
    constexpr auto TypedAndRecorded = machine::ExpansionFacts { TypedLeaf, RecordsExits };
    constexpr auto TypedAndPointer = machine::ExpansionFacts { TypedLeaf, HiddenResult };
    constexpr auto Several = machine::ExpansionFacts { ResultsInCells };
    constexpr auto TypedAndSeveral = machine::ExpansionFacts { TypedLeaf, ResultsInCells };
    constexpr auto Pointer = machine::ExpansionFacts { HiddenResult };
    constexpr auto Reference = machine::ExpansionFacts { ElementReference };
    constexpr auto ReferenceOrVector = machine::ExpansionFacts { ElementReference, ElementVector };
    constexpr auto Passed = machine::ExpansionFacts { ElementInRegister };
    constexpr auto Shift = imm(intermediate::RefWordAddressShift);
#define ISOLINE_X86_64_IF_ONE_RESULT(...) when(Typed, unless(Several, __VA_ARGS__))
    return machine::measured(std::to_array<machine::ExpansionStep>({
        defer(DeferredOrder::Body, HostEntry),
        when(Typed,
             instruction(form(Mnemonic::Mov64RM), { RowScratch, RowContext }, ExpansionAccess::Memory)),
        when(Typed, instruction(form(Mnemonic::Test64RR), { RowScratch, RowScratch })),
        when(Typed,
             branchTo(form(Mnemonic::Jcc), { conditionOf(ConditionCode::Equal), label() }, GenericCall)),
        when(TypedAndPointer,
             instruction(form(Mnemonic::Mov64MR), { PointerSlot, ResultPointer }, ExpansionAccess::Memory)),
        when(TypedAndRecorded, instruction(form(Mnemonic::Test64RI), { RowScratch, imm(1) })),
        when(TypedAndRecorded,
             branchTo(form(Mnemonic::Jcc), { conditionOf(ConditionCode::Equal), label() }, LeafCall)),
        when(TypedAndRecorded, branchTo(form(Mnemonic::Jmp), { label() }, ContextCallable)),
        when(TypedAndRecorded, bind(LeafCall)),
        when(Typed, branchToFunction(form(Mnemonic::Call), { functionLabel(FunctionLabel::HostAdapter) })),
        when(Typed, instruction(form(Mnemonic::Test64RR), { RowScratch, RowScratch })),
        when(Typed,
             branchTo(form(Mnemonic::Jcc), { conditionOf(ConditionCode::NotEqual), label() }, NotTaken)),
        when(TypedAndSeveral, branchTo(form(Mnemonic::Jmp), { label() }, CellResults)),
        ISOLINE_X86_64_EPILOGUE(ISOLINE_X86_64_IF_ONE_RESULT, TailBelowPushes),
        when(Typed, bind(NotTaken)),
        when(Typed,
             instruction(form(Mnemonic::Cmp64RI8),
                         { RowScratch, statusOf(machine::HostAdapterStatus::Generic) })),
        when(Typed,
             branchTo(form(Mnemonic::Jcc), { conditionOf(ConditionCode::Equal), label() }, GenericCall)),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::Cmp64RI8),
                         { RowScratch, statusOf(machine::HostAdapterStatus::Resumed) })),
        when(TypedAndRecorded,
             branchToFunction(
                 form(Mnemonic::Jcc),
                 { conditionOf(ConditionCode::NotEqual), functionLabel(FunctionLabel::PendingExit) })),
        when(TypedAndRecorded,
             instruction(form(Mnemonic::Mov64RI), { CallScratch, imm(static_cast<int32_t>(StubResumed)) })),
        when(TypedAndRecorded,
             branchToFunction(form(Mnemonic::Jmp), { functionLabel(FunctionLabel::UnwoundExit) })),
        when(Typed,
             unless(ExitsRecorded,
                    branchToFunction(form(Mnemonic::Jmp), { functionLabel(FunctionLabel::PendingExit) }))),
        when(Typed, bind(GenericCall)),
        when(TypedAndRecorded, bind(ContextCallable)),
        instruction(form(Mnemonic::Mov64RM),
                    { RowScratch, stateAddress(StateField::HostScratch) },
                    ExpansionAccess::Memory),
        instruction(form(Mnemonic::MovdXM), { HostAddress, RowAddress }, ExpansionAccess::Memory),
        ISOLINE_X86_64_HOST_PARAMETERS,
        instruction(form(Mnemonic::MovqRX), { CallScratch, HostAddress }),
        when(Pointer,
             instruction(form(Mnemonic::Mov64MR), { PointerSlot, ResultPointer }, ExpansionAccess::Memory)),
        stubCall(std::to_underlying(RuntimeStub::CallHost), { StateRegister, ContextRegister, CallScratch }),
        when(TypedAndSeveral, bind(CellResults)),
        instruction(form(Mnemonic::Mov64RM),
                    { RowScratch, stateAddress(StateField::HostScratch) },
                    ExpansionAccess::Memory),
        when(Pointer,
             instruction(form(Mnemonic::Mov64RM), { PointerScratch, PointerSlot }, ExpansionAccess::Memory)),
        ISOLINE_X86_64_HOST_RESULTS,
        ISOLINE_X86_64_EPILOGUE(ISOLINE_X86_64_ALWAYS, TailBelowPushes),
        endDefer(),
    }));
#undef ISOLINE_X86_64_IF_ONE_RESULT
}();

// As HostCallBody's, its one section is entered from the tail call's own body.
static_assert(
    machine::isWellFormedExpansion(HostTailBody, machine::MaxRoutineSteps)
        == machine::ExpansionWellFormedness::SectionNeverEntered,
    "a dispatched tail call's host path must be well formed, its section entered from the tail call's body");

#undef ISOLINE_X86_64_HOST_RESULTS
#undef ISOLINE_X86_64_HOST_PARAMETERS
#undef ISOLINE_X86_64_EPILOGUE
#undef ISOLINE_X86_64_ALWAYS

/// The index in ExpansionRowTable of each Pseudo's row, at its enumerator's index; NoExpansionRow for a
/// pseudo whose body is still C++. A lookup per expanded instruction, not a search of the table's rows.
inline constexpr auto NoExpansionRow = uint8_t { 0xFF };
inline constexpr auto ExpansionRowIndex = [] {
    static_assert(ExpansionRowTable.size() < NoExpansionRow, "an expansion row's index must fit its byte");
    auto index = std::array<uint8_t, PseudoCount> {};
    std::ranges::fill(index, NoExpansionRow);
    for (auto const [position, row]: core::views::enumerate(ExpansionRowTable))
        index[std::to_underlying(row.pseudo)] = static_cast<uint8_t>(position);
    return index;
}();

/// @return Whether @p pseudo's body is a row of ExpansionRowTable.
[[nodiscard]] constexpr bool hasExpansionRow(Pseudo pseudo) noexcept
{
    return ExpansionRowIndex[std::to_underlying(pseudo)] != NoExpansionRow;
}

/// The row of @p pseudo (Require: hasExpansionRow()).
[[nodiscard]] constexpr ExpansionRow const& expansionRowOf(Pseudo pseudo) noexcept
{
    return ExpansionRowTable[ExpansionRowIndex[std::to_underlying(pseudo)]];
}

/// The steps of @p P's row, a source of a compiled walk (machine::compiledExpansion(); Require:
/// hasExpansionRow()).
template <Pseudo P>
struct ExpansionRowSteps
{
    /// @return The row's steps.
    [[nodiscard]] static consteval std::span<machine::ExpansionStep const> steps() noexcept
    {
        return expansionRowOf(P).used();
    }
};

static_assert(std::ranges::all_of(ExpansionRowTable,
                                  [](ExpansionRow const& row) {
                                      return std::ranges::count(
                                                 ExpansionRowTable, row.pseudo, &ExpansionRow::pseudo)
                                                 == 1
                                             && machine::isWellFormedExpansion(row.used())
                                                    == machine::ExpansionWellFormedness::Ok;
                                  }),
              "every x86-64 expansion row must be the only one of its pseudo, and well formed");

static_assert(std::ranges::none_of(ExpansionRowTable,
                                   [](ExpansionRow const& row) {
                                       return std::ranges::any_of(
                                           row.used(), [](machine::ExpansionStep const& step) {
                                               return step.access == machine::ExpansionAccess::LoadExclusive
                                                      || step.access
                                                             == machine::ExpansionAccess::StoreExclusive;
                                           });
                                   }),
              "x86-64 has no exclusive pair: a lock-prefixed instruction is one atomic access");

} // namespace isoline::compiler::x86_64
