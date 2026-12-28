// SPDX-License-Identifier: Apache-2.0
#pragma once

// What arm64 emits for a function's body, written once for both of its consumers: the branch layout, which
// sizes it (SizingAssembler), and the encoder, which writes it (BufferAssembler). An instruction's
// expansion is a sequence of encoding rows: an encoding row itself, a conditional branch in its form
// (BranchForm), a pseudo-instruction (Instructions.hpp), and the register allocator's moves before it. So
// the layout's sizes and offsets are the encoder's by construction, never a second table of sizes.
//
// Moves and the probe loop use the scratch registers (Registers.hpp): x16 holds a slot's address beyond the
// scaled 12-bit offset (`add x16, sp, #hi, lsl #12`), x17 a slot-to-slot move's value and the probe loop's
// page count.

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/arm64/BranchLayout.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ExpansionInterpreter.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>

namespace isoline::compiler::arm64
{

/// A label within an expansion (a relaxed branch's skip, the probe loop's head), not a block's.
enum class LocalLabel : uint32_t
{
};

/// Where an expansion goes: counted, or encoded. A LabelOperand of an emitted row names a block; a branch to
/// a local label goes through branchTo().
class IAssembler
{
  public:
    virtual ~IAssembler() = default;

    /// Emits one encoding row with its explicit @p operands (Require: the encoder takes them).
    virtual void emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) = 0;

    /// Emits @p code verbatim: whole instruction words a row carries encoded (P7's shadow-stack sequences,
    /// machine::ShadowStackRow::saveCode), which branch within themselves only.
    virtual void emitCode(std::span<std::byte const> code) = 0;

    /// Emits a branch row to @p target: @p operands are its explicit ones, a LabelOperand standing in for the
    /// label.
    virtual void branchTo(Mnemonic mnemonic,
                          std::span<machine::MachineOperand const> operands,
                          LocalLabel target) = 0;

    /// Emits a relaxable branch row (RelaxationTable) to @p target, a label anywhere in the function (an
    /// out-of-line path, a trap site) and so possibly past the row's short reach: in the form the function's
    /// layout chose for it (FarBranchAssembler, BranchLayout::farForms). An assembler no layout drives emits
    /// it short, as branchTo() does; the code buffer refuses one out of reach (BranchOutOfRange).
    virtual void farBranchTo(Mnemonic mnemonic,
                             std::span<machine::MachineOperand const> operands,
                             LocalLabel target) = 0;

    /// A new local label, not bound yet.
    [[nodiscard]] virtual LocalLabel label() = 0;

    /// Binds @p label here.
    virtual void bind(LocalLabel label) = 0;

    /// Binds @p block's label here: the block starts.
    virtual void bindBlock(machine::BlockId block) = 0;

    /// The bytes emitted so far.
    [[nodiscard]] virtual uint64_t offset() const noexcept = 0;

    /// Whether emit() and the records read their operands: not where the assembler only counts, so that an
    /// expansion's steps need not make them for the layout's passes (machine::isSizedAlone()). Branches' are
    /// read.
    [[nodiscard]] virtual bool readsOperands() const noexcept { return true; }

    /// Emits a jump table's entry: 4 bytes of data, @p block's offset from @p anchor (the table's label,
    /// bound here or before).
    virtual void tableEntryTo(machine::BlockId block, LocalLabel anchor) = 0;

    /// Opens a frame description here (machine::CodeBuffer::recordFrame()); an assembler that writes no
    /// buffer records nothing.
    /// @param signing Whether the frame signs its return address.
    virtual void recordFrame(ReturnAddressSigning signing) = 0;

    /// Records the prologue instruction just emitted (machine::CodeBuffer::recordUnwind()); an assembler
    /// that writes no buffer records nothing.
    /// @param operation What the instruction does to the frame.
    /// @param registerNumber The register it saves or establishes (0 for an allocation).
    /// @param size Its bytes: the allocation, the frame pointer's offset or the save's.
    virtual void recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size) = 0;

    /// Records the return address of the call just emitted, machine instruction @p instruction's
    /// (machine::CodeBuffer::recordReturnAddress()); an assembler that writes no buffer records nothing.
    virtual void recordReturnAddress(uint32_t instruction) = 0;

  protected:
    IAssembler() = default;
    IAssembler(IAssembler const&) = default;
    IAssembler(IAssembler&&) = default;
    IAssembler& operator=(IAssembler const&) = default;
    IAssembler& operator=(IAssembler&&) = default;
};

/// An assembler that only counts: one word per row.
class SizingAssembler final: public IAssembler
{
  public:
    void emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) override;
    void emitCode(std::span<std::byte const> code) override;
    void branchTo(Mnemonic mnemonic,
                  std::span<machine::MachineOperand const> operands,
                  LocalLabel target) override;
    void farBranchTo(Mnemonic mnemonic,
                     std::span<machine::MachineOperand const> operands,
                     LocalLabel target) override;
    [[nodiscard]] LocalLabel label() override;
    void bind(LocalLabel label) override;
    void bindBlock(machine::BlockId block) override;
    [[nodiscard]] uint64_t offset() const noexcept override { return _offset; }
    [[nodiscard]] bool readsOperands() const noexcept override { return false; }
    void tableEntryTo(machine::BlockId block, LocalLabel anchor) override;
    void recordFrame(ReturnAddressSigning signing) override;
    void recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size) override;
    void recordReturnAddress(uint32_t instruction) override;

  private:
    uint64_t _offset = 0;
    uint32_t _labels = 0;
};

/// An assembler into a CodeBuffer: rows encoded, branches to labels as fixups, jump table entries resolved
/// from the layout's block offsets.
class BufferAssembler final: public IAssembler
{
  public:
    /// An assembler into @p buffer, a block's label per BlockId in @p blockLabels, the offsets it binds
    /// labels at kept in @p memory; for code without a jump table (tableEntryTo() Requires the offsets).
    BufferAssembler(machine::CodeBuffer& buffer,
                    std::span<machine::CodeLabel const> blockLabels,
                    std::pmr::memory_resource& memory) noexcept;

    /// The same, for a function laid out with @p blockOffsets (BranchLayout::blockOffsets): each block is
    /// Required to start where they say, and a jump table's entries are written resolved from them, so that
    /// a table costs no fixup per entry. @p blockOffsets must outlive the assembler.
    BufferAssembler(machine::CodeBuffer& buffer,
                    std::span<machine::CodeLabel const> blockLabels,
                    std::span<uint32_t const> blockOffsets,
                    std::pmr::memory_resource& memory) noexcept;

    void emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) override;
    void emitCode(std::span<std::byte const> code) override;
    void branchTo(Mnemonic mnemonic,
                  std::span<machine::MachineOperand const> operands,
                  LocalLabel target) override;
    void farBranchTo(Mnemonic mnemonic,
                     std::span<machine::MachineOperand const> operands,
                     LocalLabel target) override;
    [[nodiscard]] LocalLabel label() override;
    void bind(LocalLabel label) override;
    void bindBlock(machine::BlockId block) override;
    [[nodiscard]] uint64_t offset() const noexcept override;
    void tableEntryTo(machine::BlockId block, LocalLabel anchor) override;
    void recordFrame(ReturnAddressSigning signing) override;
    void recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size) override;
    void recordReturnAddress(uint32_t instruction) override;

    /// The buffer offset of every label this assembler bound, block and local alike, in binding order: where
    /// a direct branch into its code may land (verifyEmittedHardening()).
    [[nodiscard]] std::span<uint64_t const> boundOffsets() const noexcept { return _boundOffsets; }

  private:
    machine::CodeBuffer* _buffer;
    std::span<machine::CodeLabel const> _blockLabels;
    std::span<uint32_t const> _blockOffsets; ///< Per block, its offset from the body's start; empty for none.
    std::optional<uint64_t> _bodyStart;      ///< The body's buffer offset, once its first block is bound.
    std::pmr::vector<uint64_t> _boundOffsets;
};

/// The page a frame larger than one is probed by: one touch per page, top down, so that no guard page is
/// skipped (P5's row, arm64's spelling).
inline constexpr auto ProbePageBytes = uint64_t { 4096 };

/// The option field of an extended-register operand that zero-extends a W register: uxtw.
inline constexpr auto UnsignedExtendWord = int64_t { 0b010 };

/// How a relaxable branch's inverse is formed.
enum class Inversion : uint8_t
{
    Condition, ///< The same row, its condition inverted (b.cond: cond ^ 1).
    Row,       ///< The other row: cbz ↔ cbnz, tbz ↔ tbnz.
};

/// One relaxable branch: a row whose label field is short (Branch19, Branch14), and its inverse.
struct RelaxationRow
{
    Mnemonic branch;     ///< The branch.
    Mnemonic inverse;    ///< The row of its inverse.
    Inversion inversion; ///< How the inverse is formed.
};

/// Every relaxable branch.
inline constexpr auto RelaxationTable = std::to_array<RelaxationRow>({
    { .branch = Mnemonic::BCond, .inverse = Mnemonic::BCond, .inversion = Inversion::Condition },
    { .branch = Mnemonic::CbzW, .inverse = Mnemonic::CbnzW, .inversion = Inversion::Row },
    { .branch = Mnemonic::CbnzW, .inverse = Mnemonic::CbzW, .inversion = Inversion::Row },
    { .branch = Mnemonic::CbzX, .inverse = Mnemonic::CbnzX, .inversion = Inversion::Row },
    { .branch = Mnemonic::CbnzX, .inverse = Mnemonic::CbzX, .inversion = Inversion::Row },
    { .branch = Mnemonic::Tbz, .inverse = Mnemonic::Tbnz, .inversion = Inversion::Row },
    { .branch = Mnemonic::Tbnz, .inverse = Mnemonic::Tbz, .inversion = Inversion::Row },
});

/// The relaxation row of @p mnemonic; nullopt for a row that is no relaxable branch.
[[nodiscard]] constexpr std::optional<RelaxationRow> relaxationOf(Mnemonic mnemonic) noexcept
{
    for (auto const& row: RelaxationTable)
        if (row.branch == mnemonic)
            return row;
    return std::nullopt;
}

/// The label field of @p row's Label slot; nullopt for a row without one.
[[nodiscard]] constexpr std::optional<Field> labelFieldOf(EncodingRow const& row) noexcept
{
    for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
        if (row.slots[index].role == OperandRole::Label)
            return operandField(row, index);
    return std::nullopt;
}

static_assert(
    [] {
        for (auto const& row: EncodingTable)
        {
            auto const field = labelFieldOf(row);
            auto const isShort = field && (*field == Field::Immediate19 || *field == Field::Immediate14);
            if (isShort != relaxationOf(row.mnemonic).has_value())
                return false;
        }
        for (auto const& relaxation: RelaxationTable)
        {
            auto const& branch = encodingRow(relaxation.branch);
            auto const& inverse = encodingRow(relaxation.inverse);
            if (labelFieldOf(inverse) != labelFieldOf(branch) || inverse.width != branch.width)
                return false;
            // b.cond inverts in place; any other inverse is another row whose own inverse is the branch.
            auto const isSameRow = relaxation.inverse == relaxation.branch;
            if (isSameRow != (relaxation.inversion == Inversion::Condition))
                return false;
            auto const back = relaxationOf(relaxation.inverse);
            if (!back || back->inverse != relaxation.branch || back->inversion != relaxation.inversion)
                return false;
        }
        return true;
    }(),
    "RelaxationTable must hold exactly the rows of a short label field, each with an inverse of the same "
    "field and operand width that inverts back to it (b.cond its own row, every other branch another)");

/// Emits @p mnemonic (a relaxable branch, Require) with @p operands in @p form: as it is, or its inverse to a
/// skip label over a b to the block.
void expandBranch(IAssembler& assembler,
                  Mnemonic mnemonic,
                  std::span<machine::MachineOperand const> operands,
                  BranchForm form);

/// Emits the steps that write @p value into @p destination as a register of @p width.
void expandConstant(IAssembler& assembler,
                    GeneralRegister destination,
                    uint64_t value,
                    OperandWidth width,
                    std::pmr::memory_resource& memory);

/// Emits @p move: a register copy, a slot's load or store (through x16 past the scaled offset's reach), or a
/// slot-to-slot copy through x17.
void expandMove(IAssembler& assembler, machine::Move const& move);

/// Emits the move of the integer constant @p bits, a register's whole 64 bits, into @p to: a General
/// register, as expandConstant() writes it, or a slot, through x17.
void expandConstantMove(IAssembler& assembler,
                        uint64_t bits,
                        machine::Location const& to,
                        std::pmr::memory_resource& memory);

/// Whether an emitter records the prologue instructions it emits (IAssembler::recordUnwind()): a frame's
/// prologue does, code that moves sp within a frame already described does not.
enum class UnwindRecording : uint8_t
{
    Omitted,  ///< Nothing is recorded.
    Recorded, ///< Every instruction that moves sp or saves a register is.
};

/// One part of a number no immediate holds whole, an element of machine::ExpansionIteration::CostParts and
/// the lists after it: an instruction's immediate, its shift, and the bytes it stands for.
struct NumberPart
{
    machine::MachineOperand immediate; ///< The 12-bit immediate, or a movk's halfword.
    machine::MachineOperand shift;     ///< Its shift: 1 for lsl #12, or a movk's in halfwords.
    uint32_t bytes = 0;                ///< Of an arithmetic immediate, what it stands for.
};

/// A number as the instructions of an expansion's steps take it: the arithmetic immediates that add up to it,
/// or, past what they reach, the instructions that make it in a register (synthesizeConstant()). Holds its
/// parts in place: a frame makes one per number, not per step.
class NumberParts
{
  public:
    /// No parts: 0.
    NumberParts() noexcept = default;

    /// @p value (Require: below ImmediateReach) as arithmetic immediates: its bits from 12 on, shifted by 12,
    /// then its low 12, each left out where it is 0.
    [[nodiscard]] static NumberParts ofImmediates(uint64_t value);

    /// @p value as the instructions that make it in a register of @p width: the first apart, a movk each
    /// after it.
    [[nodiscard]] static NumberParts synthesized(uint64_t value,
                                                 OperandWidth width,
                                                 std::pmr::memory_resource& memory);

    /// The first number two arithmetic immediates do not reach: 12 bits shifted by 12 and 12 more, 16 MiB.
    static constexpr auto ImmediateReach = uint64_t { 1 } << 24;

    /// @return How many parts there are, past the first instruction of a synthesized number.
    [[nodiscard]] std::size_t size() const noexcept { return _count; }

    /// @return Register @p element.part of part @p element.index: its immediate, its shift or its bytes.
    [[nodiscard]] machine::MachineOperand element(machine::ExpansionElement element) const noexcept;

    /// @return The first instruction that makes the number (Require: synthesized).
    [[nodiscard]] Mnemonic firstForm() const noexcept;

    /// @return That instruction's operand @p position past its destination: 1 its value, 2 its shift.
    [[nodiscard]] machine::MachineOperand firstOperand(std::size_t position) const noexcept;

  private:
    /// The most instructions a constant takes: one per halfword.
    static constexpr auto MostParts = std::size_t { 3 };

    std::array<NumberPart, MostParts> _parts {};
    std::size_t _count = 0;
    std::optional<SynthesisStep> _first {};
};

/// An allocation below sp as the steps of Pseudo::AllocateStack's row and of a frame's allocation take it
/// (ExpansionRows.def, FrameRows.def): its facts, its parts and its table entries.
class StackAllocation
{
  public:
    /// The allocation of @p bytes (Require: a multiple of 16, at most UINT32_MAX).
    StackAllocation(uint64_t bytes, std::pmr::memory_resource& memory);

    /// @return Allocates (any), Probes (past a page) and LargeAllocation (past NumberParts::ImmediateReach).
    [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return _facts; }

    /// @return Its bytes.
    [[nodiscard]] uint64_t allocatedBytes() const noexcept { return _bytes; }

    /// @return Its parts: ProbePageParts', or AllocationParts', which past ImmediateReach are what remains
    /// past its
    ///         pages.
    [[nodiscard]] NumberParts const& partsOf(machine::ExpansionIteration iteration) const noexcept;

    /// @return The first instruction that makes its count of pages.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept;

    /// @return The operand @p which (AllocationOperand) of its table.
    [[nodiscard]] machine::MachineOperand tableOperand(int32_t which) const noexcept;

  private:
    uint64_t _bytes;
    machine::ExpansionFacts _facts {};
    NumberParts _pages {}; ///< The count of the pages its probe touches.
    NumberParts _parts {}; ///< What its subs take.
};

/// Moves sp down by @p bytes (Require: a multiple of 16): past ProbePageBytes the pages below sp are touched
/// first, top down, x16 walking and x17 counting; then sp moves in at most two subs, each recorded as
/// @p recording asks.
void allocateStack(IAssembler& assembler,
                   uint64_t bytes,
                   std::pmr::memory_resource& memory,
                   UnwindRecording recording);

/// Expands an LL/SC loop's pseudo-instruction, Pseudo::ExclusiveReadModifyWrite or
/// Pseudo::ExclusiveCompareExchange, its operands allocated (LoweringAtomics.cpp): its ExclusiveLoopTable
/// row's steps (ExpansionRows.hpp), nothing but the loop's own instructions between its ldaxr and its stlxr,
/// x16 and w17 its own registers.
void expandExclusiveLoop(IAssembler& assembler,
                         Pseudo pseudo,
                         std::span<machine::MachineOperand const> operands);

/// The sink arm64's expansion interpreter emits through (machine::interpretExpansion()): its forms the
/// trait's Mnemonics; a branch to a label anywhere in the function (an out-of-line section's entry, a
/// function label) relaxable where its row is (IAssembler::farBranchTo()), one within its run of steps short.
template <typename Trait>
class ExpansionSink
{
  public:
    /// A sink emitting into @p assembler, its forms resolved by @p trait.
    ExpansionSink(IAssembler& assembler, Trait const& trait) noexcept:
        _assembler { &assembler }, _trait { &trait }, _readsOperands { assembler.readsOperands() }
    {
    }

    [[nodiscard]] LocalLabel label() { return _assembler->label(); }

    void bind(LocalLabel label) { _assembler->bind(label); }

    /// @return Whether its assembler reads instructions' operands and keeps records.
    [[nodiscard]] bool readsOperands() const noexcept { return _readsOperands; }

    void instruction(uint16_t form, std::span<machine::MachineOperand const> operands)
    {
        _assembler->emit(_trait->formOf(form), operands);
    }

    void branch(uint16_t form,
                std::span<machine::MachineOperand const> operands,
                LocalLabel target,
                machine::ExpansionReach reach)
    {
        auto const mnemonic = _trait->formOf(form);
        if (reach == machine::ExpansionReach::Function && relaxationOf(mnemonic).has_value())
            _assembler->farBranchTo(mnemonic, operands, target);
        else
            _assembler->branchTo(mnemonic, operands, target);
    }

    void emitCode(std::span<std::byte const> code) { _assembler->emitCode(code); }

    [[nodiscard]] machine::Architecture architecture() const noexcept { return machine::Architecture::Arm64; }

    void recordReturnAddress(uint32_t instruction) { _assembler->recordReturnAddress(instruction); }

    void recordFrame(ReturnAddressSigning signing) { _assembler->recordFrame(signing); }

    void recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size)
    {
        _assembler->recordUnwind(operation, registerNumber, size);
    }

  private:
    IAssembler* _assembler;
    Trait const* _trait;
    bool _readsOperands; ///< Asked once: every step asks it.
};

/// Emits the post-allocation steps @p steps (#528's E8, #541's E20 and E21, machine/ExpansionSteps.hpp)
/// through machine::interpretExpansion(): each that holds under the trait's facts, in order, a ForEach's body
/// once per element, its labels made where a step first names them, each out-of-line section handed to the
/// trait's defer().
/// @param assembler Where they are emitted.
/// @param steps A well-formed body (machine::isWellFormedExpansion()).
/// @param trait What the slots are for the pseudo at hand (machine/ExpansionInterpreter.hpp's members), and
///        `Mnemonic formOf(uint16_t)`: the Mnemonic of each step's form, a table form resolved.
template <typename Trait>
void expandSteps(IAssembler& assembler, std::span<machine::ExpansionStep const> steps, Trait const& trait)
{
    auto sink = ExpansionSink<Trait> { assembler, trait };
    machine::interpretExpansion<LocalLabel>(steps, trait, sink);
}

/// Emits the out-of-line section @p section of the body @p steps, where its order placed it: bound at its
/// label, its steps through machine::interpretExpansion(), as expandSteps() emits a body's.
template <typename Trait>
void expandSection(IAssembler& assembler,
                   std::span<machine::ExpansionStep const> steps,
                   machine::DeferredSection<LocalLabel> const& section,
                   Trait const& trait)
{
    auto sink = ExpansionSink<Trait> { assembler, trait };
    machine::interpretExpansion<LocalLabel>(
        machine::deferredSectionOf(steps, section.entry), trait, sink, std::optional { section });
}

/// expandSteps() of the body @p Source gives (machine::ExpansionStepSource), compiled at build time
/// (machine::compiledExpansion(), #541's stage 7): the same emissions, no step decoded at run time.
template <machine::ExpansionStepSource Source, typename Trait>
void expandCompiled(IAssembler& assembler, Trait const& trait)
{
    auto sink = ExpansionSink<Trait> { assembler, trait };
    machine::compiledExpansion<Source, LocalLabel>(trait, sink);
}

/// expandSection() of the body @p Source gives, compiled as expandCompiled() is.
template <machine::ExpansionStepSource Source, typename Trait>
void expandCompiledSection(IAssembler& assembler,
                           machine::DeferredSection<LocalLabel> const& section,
                           Trait const& trait)
{
    auto sink = ExpansionSink<Trait> { assembler, trait };
    machine::compiledSection<Source, LocalLabel>(trait, sink, section);
}

/// Expands the pseudo-instructions that need the frame, the module's labels or out-of-line paths: the
/// frame's, the poll's, the calls', the traps' and the switch's (Lowering.hpp's FunctionLowering). The
/// frame-free ones (MoveConstant, AllocateStack, the LL/SC loops) emitBody() expands itself.
class IPseudoExpander
{
  public:
    virtual ~IPseudoExpander() = default;

    /// Emits the function's prologue, before its body: the frame and the entry's checks, which may branch
    /// out of line. Forgets what a previous emission deferred.
    virtual void prologue(IAssembler& assembler) = 0;

    /// Forgets what a previous emission of the body deferred: called once before each.
    virtual void beginBody() = 0;

    /// Emits what @p block starts with before its first instruction, once its label is bound: a landing pad
    /// where an indirect branch reaches it.
    virtual void enterBlock(IAssembler& assembler, machine::BlockId block) = 0;

    /// Whether enterBlock() emits anything for @p block.
    [[nodiscard]] virtual bool entersWithCode(machine::BlockId block) const = 0;

    /// Emits pseudo-instruction @p pseudo of instruction @p instruction with @p operands.
    virtual void expand(IAssembler& assembler,
                        uint32_t instruction,
                        Pseudo pseudo,
                        std::span<machine::MachineOperand const> operands) = 0;

    /// Emits what follows the body: the out-of-line paths and trap sites the prologue and the body deferred.
    virtual void finish(IAssembler& assembler) = 0;

  protected:
    IPseudoExpander() = default;
    IPseudoExpander(IPseudoExpander const&) = default;
    IPseudoExpander(IPseudoExpander&&) = default;
    IPseudoExpander& operator=(IPseudoExpander const&) = default;
    IPseudoExpander& operator=(IPseudoExpander&&) = default;
};

/// Watches emitBody(): where each block starts and each relaxable branch stands.
class IBodyObserver
{
  public:
    virtual ~IBodyObserver() = default;

    /// @p block starts at @p offset.
    virtual void blockAt(machine::BlockId block, uint64_t offset) = 0;

    /// The relaxable branch of instruction @p instruction, to @p target, stands at @p offset.
    virtual void branchAt(uint32_t instruction, machine::BlockId target, uint64_t offset) = 0;

    /// The next far branch (IAssembler::farBranchTo()), a @p mnemonic to @p target, stands at @p offset: told
    /// in emission order, so the k-th told from the function's start is the far branch of index k.
    virtual void farBranchAt(Mnemonic mnemonic, LocalLabel target, uint64_t offset) = 0;

    /// Local label @p label is bound at @p offset.
    virtual void labelAt(LocalLabel label, uint64_t offset) = 0;

  protected:
    IBodyObserver() = default;
    IBodyObserver(IBodyObserver const&) = default;
    IBodyObserver(IBodyObserver&&) = default;
    IBodyObserver& operator=(IBodyObserver const&) = default;
    IBodyObserver& operator=(IBodyObserver&&) = default;
};

/// Emits @p function's body in @p order: per block its label and what @p lowering enters it with, then per
/// instruction the moves before it and its expansion, a relaxable branch in its form of @p forms. A b to the
/// next block in @p order falls through: it emits nothing, in the layout's sizing as in the encoder.
/// @param forms Per instruction, its form (Require: one per instruction).
/// @param observer What watches the offsets; null for none.
/// @param lowering What expands the frame's pseudo-instructions; null for a function with none (Require).
void emitBody(machine::MachineFunction const& function,
              machine::BlockOrder const& order,
              std::span<BranchForm const> forms,
              IAssembler& assembler,
              IBodyObserver* observer,
              std::pmr::memory_resource& memory,
              IPseudoExpander* lowering = nullptr);

/// An assembler that emits each far branch (IAssembler::farBranchTo()) in the form a layout chose for it
/// and passes everything else on: the one place an out-of-line branch is relaxed, into the inverted branch
/// over a b (±128 MiB), as a block's branch is (expandBranch()); a b.al or b.nv, which always branches, into
/// the b alone. A far branch is known by its index in emission order, which no form changes: a relaxed one
/// emits through the inner assembler, counted once.
class FarBranchAssembler final: public IAssembler
{
  public:
    /// Emits into @p inner, the far branch of index i in form @p forms[i] (Short past the span's end, which
    /// only a layout's first pass reaches), each told to @p observer with every label bound; null for none.
    FarBranchAssembler(IAssembler& inner,
                       std::span<BranchForm const> forms,
                       IBodyObserver* observer) noexcept;

    void emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) override;
    void emitCode(std::span<std::byte const> code) override;
    void branchTo(Mnemonic mnemonic,
                  std::span<machine::MachineOperand const> operands,
                  LocalLabel target) override;
    void farBranchTo(Mnemonic mnemonic,
                     std::span<machine::MachineOperand const> operands,
                     LocalLabel target) override;
    [[nodiscard]] LocalLabel label() override;
    void bind(LocalLabel label) override;
    void bindBlock(machine::BlockId block) override;
    [[nodiscard]] uint64_t offset() const noexcept override;
    [[nodiscard]] bool readsOperands() const noexcept override { return _inner->readsOperands(); }
    void tableEntryTo(machine::BlockId block, LocalLabel anchor) override;
    void recordFrame(ReturnAddressSigning signing) override;
    void recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size) override;
    void recordReturnAddress(uint32_t instruction) override;

    /// The far branches emitted so far.
    [[nodiscard]] uint32_t farBranches() const noexcept { return _farBranches; }

  private:
    IAssembler* _inner;
    std::span<BranchForm const> _forms;
    IBodyObserver* _observer;
    uint32_t _farBranches = 0;
};

/// Where a function's body lies within its emission.
struct BodyExtent
{
    uint64_t start = 0; ///< The body's offset from the function's start: the prologue's bytes.
    uint64_t bytes = 0; ///< The body's bytes.
};

/// Emits @p function whole through a FarBranchAssembler over @p assembler: @p lowering's prologue, the body
/// (emitBody(), each block's branch in its form of @p forms) and @p lowering's finish, each far branch in
/// its form of @p farForms. What the layout sizes and the encoder writes, by one sequence.
/// @param observer What watches the offsets, the far branches and the labels included; null for none.
/// @param lowering What expands the frame's pseudo-instructions, its prologue and its out-of-line paths;
///                 null for a function with none (only the body is emitted).
/// @return Where the body lies.
BodyExtent emitFunctionWith(machine::MachineFunction const& function,
                            machine::BlockOrder const& order,
                            std::span<BranchForm const> forms,
                            std::span<BranchForm const> farForms,
                            IAssembler& assembler,
                            IBodyObserver* observer,
                            std::pmr::memory_resource& memory,
                            IPseudoExpander* lowering);

} // namespace isoline::compiler::arm64
