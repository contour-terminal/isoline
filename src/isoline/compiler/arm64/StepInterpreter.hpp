// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's step interpreter (#528): a row of StepRows.def emitted through the Writer, each step that applies
// under the instruction's facts in order, each operand in the role its step gives it. A temporary and the
// result are created at the step that defines them, as the C++ the rows replaced created them; the
// instruction's operands are its own registers, which the caller passes. A Bind step makes the result a
// guarded address (IndexedAddress) rather than a register.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Steps.hpp>

namespace isoline::compiler::arm64
{

/// What a row's steps ask of the selector beyond the values it passes (StepInputs): a stub call, the
/// function's Entry pseudo-instruction (#541's E16, E17) and an operand's register made late (#541's L0).
class StepProviders
{
  public:
    StepProviders() = default;
    StepProviders(StepProviders const&) = delete;
    StepProviders& operator=(StepProviders const&) = delete;
    StepProviders(StepProviders&&) = delete;
    StepProviders& operator=(StepProviders&&) = delete;
    virtual ~StepProviders() = default;

    /// The register of the instruction's operand @p position, made where the selector has not made it yet
    /// (Derivation::OperandRegister, #541's L0).
    [[nodiscard]] virtual machine::VirtualRegister operandRegisterOf(std::size_t position) = 0;

    /// Calls runtime stub @p stub with @p words under the host convention (a StubCall step, #541's E16), by
    /// the CallStub row (#541's L6).
    /// @return The stub's value.
    [[nodiscard]] virtual machine::VirtualRegister callStub(
        RuntimeStub stub, std::span<machine::VirtualRegister const> words) = 0;

    /// Writes @p operand into operand @p position of the function's Entry pseudo-instruction (an EntryOperand
    /// step, #541's E17).
    virtual void setEntryOperand(std::size_t position, machine::MachineOperand const& operand) = 0;

    /// Names @p countdown to the block's trap sites after it, which store it on their trap paths
    /// (Derivation::TrapsStore, #541's L2).
    virtual void trapsStore(machine::VirtualRegister countdown) = 0;

    /// Records the instruction just emitted, a poll, as a call site of one stub word under the host
    /// convention: what its slow path's call needs below the stack pointer (Derivation::PollCallSite).
    virtual void addPollCallSite() = 0;

    /// Records the instruction just emitted, a call, as a call site of @p outgoingBytes
    /// (Derivation::CallSite, #541's L4).
    virtual void addCallSite(uint32_t outgoingBytes) = 0;

    /// Records the instruction just emitted, a dispatched tail call, as a Discarded safepoint where the
    /// module's calls are sites (Derivation::DiscardedSite, #541's L5).
    virtual void addDiscardedSite() = 0;

    /// Makes the block's successors the landing pads of the instruction, a throw (Derivation::ExceptionEdges,
    /// #541's L6).
    virtual void setExceptionEdges() = 0;
};

/// One argument or result of a call or a return (#541's L4): its register and where its convention passes it.
struct SpreadElement
{
    /// Its register: an argument's or a returned value's; a call's result's once a step defines it.
    std::optional<machine::VirtualRegister> reg {};
    intermediate::Type type = intermediate::Type::I64; ///< Its type.
    /// The position of the register that passes it among its layout's argument or result positions; none on
    /// the stack.
    std::optional<std::size_t> position {};
    uint32_t stackOffset =
        0; ///< Its offset from the stack pointer (a return's: from its caller's area), on the stack.
};

/// The lists of a call or a return a row's spreads and ForEach loops read (machine::SpreadRule, #541's L4),
/// which the selector makes once for the instruction's sequence of rows, and what one of them keeps for a
/// later one.
struct CallSpreads
{
    std::pmr::vector<SpreadElement> arguments; ///< Its arguments, in order.
    std::pmr::vector<SpreadElement> results;   ///< Its results, in order.
    /// The values an exception carries (SpreadRule::Payload, #541's L6), each `stackOffset` its cell's offset
    /// in the host scratch: what a throw stores, or the one its landing pad reads, whose register a step
    /// defines.
    std::pmr::vector<SpreadElement> payload {};
    std::size_t argumentPositions = 0; ///< How many argument registers its layout has positions of.
    /// Whether the result area's pointer has a position after them: `resultArea`, or an immediate 0 without
    /// one.
    bool hasPointerPosition = false;
    std::size_t resultPositions = 0; ///< How many result registers its layout has positions of.
    uint32_t stackBytes = 0;         ///< The bytes of its stack arguments.
    uint32_t outgoingBytes = 0;      ///< The outgoing bytes it needs: its call site's.
    /// The area its results in memory lie in, from the stack pointer; none where it passes no pointer to one.
    std::optional<uint32_t> resultAreaOffset {};
    /// What it clobbers of its convention's: everything for a call with exception edges (P5b Decision D15).
    machine::ClobberScope clobbers = machine::ClobberScope::Unpreserved;
    std::optional<machine::VirtualRegister> row {};     ///< An import's dispatch row (Derivation::CallRow).
    std::optional<machine::VirtualRegister> context {}; ///< The caller's instance context (CallContext).
    std::optional<machine::VirtualRegister> resultArea {}; ///< The address of the result area it passes.
    std::optional<machine::VirtualRegister> returnArea {}; ///< The area a return's caller reads (ReturnArea).
    /// What a tail call leaves of its frame's release to its callee's tail entry (SpreadRule::TailRelease,
    /// #541's L5): the frame's cost, or NoPendingRelease; and the callee's cost where the call names it.
    int64_t pendingRelease = NoPendingRelease;
    std::optional<uint64_t>
        calleeCost {}; ///< The cost of the callee's frame, where the call names its callee.
    /// The live step countdown it hands that entry; none where it leaves no release, or until a row loads it.
    std::optional<machine::VirtualRegister> countdown {};
    /// The runtime stub a stub call calls (SelectedValue::Stub, #541's L6): call_stub's immediate 0, or the
    /// stub a stub row or a StubCall step names.
    RuntimeStub stub = RuntimeStub::PollSlow;
};

/// What the interpreter reads of the IR instruction whose row it emits.
struct StepInputs
{
    /// Its operands' registers, Operand0 first: none for an operand no step reads as a register (a folded
    /// constant, whose register is never made).
    std::span<std::optional<machine::VirtualRegister> const> operands;
    std::span<uint64_t const> immediates; ///< Its immediates.
    /// Each operand's constant, sign-extended from its type's width, where an integer constant defines it,
    /// else 0; from FoldedConstantBase on, the folded instruction's operands' alike.
    std::span<uint64_t const> constants;
    /// The registers of the operands of the instruction the row folds (Slot::Folded0, Folded1): none where no
    /// step reads one, or the row folds nothing.
    std::span<std::optional<machine::VirtualRegister> const> folded;
    /// The operation of the instruction the row folds, which a folded shift's fields read; none where it
    /// folds nothing.
    std::optional<intermediate::Operation> foldedOperation;
    /// The condition of the comparison the row folds, whose flags are set (ConditionSource::Folded); none
    /// where it folds none.
    std::optional<ConditionCode> foldedCondition;
    /// Each operand's guarded address, where an earlier guard's steps bound it to one, else none.
    std::span<std::optional<IndexedAddress> const> guarded;
    intermediate::Type resultType = intermediate::Type::I32; ///< Its result's type: a Result register's.
    /// Its first operand's type, whose width an immediate's transform reads (a shift count's mask): an i64
    /// comparison's is 64 bits though its result is an i32. None for an instruction of no operand, whose
    /// result's width the transforms read.
    std::optional<intermediate::Type> operandType = std::nullopt;
    /// The selector's registers its Derive steps read; none where no step reads one.
    StepProviders* providers = nullptr;
    /// The selection row's main form, which a step of the row form names (machine::rowForm(), #528's E2).
    Mnemonic form = Mnemonic::Brk;
    /// The selection row's alternate form, which a step of the row alternate names (machine::rowAlternate()).
    Mnemonic alternate = Mnemonic::Brk;
    /// The selection row's lane bits, the width ImmediateTransform::LaneAmount reads; 0 for a row of none.
    uint8_t laneBits = 0;
    /// The selector's values of the instruction (SelectedValue), which ImmediateSource::Selected reads: none
    /// for a row that reads none.
    std::span<uint64_t const> selected = {};
    /// The GC heap of the heapBase its operand 0 is, which Derivation::HeapOf reads: none for a row that
    /// reads none, or an operand 0 that is no heapBase.
    HeapRegisters const* heap = nullptr;
    /// The block's check of its object (the CheckedObject memo), which Derivation::CheckedObject, ArrayLength
    /// and ArrayRelative read: none where the block has none (Fact::ObjectChecked, ArrayChecked).
    CheckedObject const* checked = nullptr;
    /// The block's check of the array of its operand 3, array.copy's source, which the SourceArrayCheck row
    /// before made (#541's L0) and Derivation::CheckedObject and ArrayLength of an Immediate 3 read: none for
    /// any other row (SelectorInputs::HeapAndSource).
    CheckedObject const* sourceChecked = nullptr;
    /// An index-clamped memory check's limit, bound - size, which Derivation::BoundLess reads: its bound's
    /// definition's or the block's (#541's L9); none for any other row.
    std::optional<machine::VirtualRegister> limit = std::nullopt;
    /// A 32-bit memory check's index zero-extended, which Derivation::WidenedIndex reads
    /// (Fact::IndexWidened): a W write's register or the block's widening of it, which the MemoryCheckShares
    /// row before makes where none is; none for another row.
    std::optional<machine::VirtualRegister> widened = std::nullopt;
    /// The register a branch on a single bit tests, which Derivation::BitTested reads (bitTestOf(), #541's
    /// L1): none for another row.
    std::optional<machine::VirtualRegister> tested = std::nullopt;
    /// The lists of the call or return its row is one of (#541's L4), which its spreads and its loops read
    /// and whose results they define; none for another row.
    CallSpreads* call = nullptr;
    /// The labels of its successors, in order, where its row names them (StepRow::namesEdges): what an edge,
    /// a list of them and their count read (#541's E14).
    std::span<machine::BlockId const> edges = {};
};

/// A Steps row's forms out of a FormTable (emitters::steps(row, FormTable)).
struct TableForms
{
    Mnemonic form = Mnemonic::Brk;      ///< The main form (machine::rowForm()).
    Mnemonic alternate = Mnemonic::Brk; ///< The alternate (machine::rowAlternate()); Brk for none.
};

/// The forms @p table gives an instruction of @p immediates: an atomic's by its width (immediate 1) and, for
/// a read-modify-write, its operation (immediate 2); a global's by the type of the value it moves; a load's
/// or a store's by its type, size and extension, in the column its address takes by @p facts.
/// @param table The selection row's table (not FormTable::None).
/// @param immediates The instruction's immediates.
/// @param value The type of the value it moves: its last operand's, or its result's where it has none.
/// @param facts What holds of the instruction (its address's facts).
/// @return Its forms.
[[nodiscard]] TableForms tableFormsOf(FormTable table,
                                      std::span<uint64_t const> immediates,
                                      intermediate::Type value,
                                      machine::Facts facts = {}) noexcept;

/// @return Whether the read-modify-write @p operation transforms its operand before its FEAT_LSE form takes
/// it (Fact::OperandTransformed).
[[nodiscard]] bool transformsItsOperand(binary::AtomicOperation operation) noexcept;

/// The most results a row binds: a wide arithmetic's two halves.
inline constexpr auto MaxStepResults = std::size_t { 2 };

/// What a row's steps left: the register of each register slot they defined, and the guarded address a Bind
/// step made the result.
struct StepBindings
{
    /// Each register slot's register, by machine::Slot; none for a slot no step defined.
    machine::SlotRegisters<machine::VirtualRegister> registers {};
    std::optional<IndexedAddress> address {}; ///< The result as a guarded address, where a Bind step made it.
    /// The registers a Bind step bound the instruction's results to, in order: the first `resultCount`.
    std::array<machine::VirtualRegister, MaxStepResults> results {};
    uint8_t resultCount = 0; ///< How many results a Bind step bound to registers.
};

/// Which steps of a row emitStepRow() emits.
enum class StepRowPart : uint8_t
{
    Whole,           ///< Every step.
    ComparisonFlags, ///< A comparison row's steps that set its flags: all but its cset
                     ///< (comparisonFlagSteps()).
};

/// emitSteps() of the row @p row's steps, or its comparison flags', compiled at build time (#541's stage 7):
/// the same emissions, each step a constant of its row's own function, none decoded at run time.
/// @param writer Where the steps are emitted.
/// @param row The row.
/// @param part Its steps to emit: ComparisonFlags of a comparison row only (comparisonConditionOf()).
/// @param facts What holds of the instruction, computed once before the first step.
/// @param inputs The instruction's operands, immediates and result type.
/// @return The registers the steps defined, and the result's guarded address if a Bind step made one.
[[nodiscard]] StepBindings emitStepRow(
    Writer const& writer, StepRowId row, StepRowPart part, machine::Facts facts, StepInputs const& inputs);

/// Emits @p steps through @p writer: each step that applies under @p facts, in order. The reference
/// emitStepRow() is held to.
/// @param writer Where the steps are emitted.
/// @param steps A row's steps, well formed (machine::isWellFormed()).
/// @param facts What holds of the instruction, computed once before the first step.
/// @param inputs The instruction's operands, immediates and result type.
/// @return The registers the steps defined, and the result's guarded address if a Bind step made one.
[[nodiscard]] StepBindings emitSteps(Writer const& writer,
                                     std::span<machine::Step const> steps,
                                     machine::Facts facts,
                                     StepInputs const& inputs);

} // namespace isoline::compiler::arm64
