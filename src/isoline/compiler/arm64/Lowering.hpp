// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's lowering sequences, of two kinds by when they run.
//
// Selection-time sequences (P6 Task 10) append machine instructions over virtual registers through a Writer:
// the exact float, conversion and division lowerings a selection row names (Selection.def) where one
// instruction will not do. A trap is a pseudo-instruction branching to a trap site the encoder places out
// of line (TrapIf on flags, TrapIfZero by cbz), so no sequence adds a block. No sequence writes FPCR: every
// rounding is the instruction's own (frint*, fcvtz*), and no float multiply fuses with an add.
//
// Encode-time sequences (P6 Task 9): the frame, the entry's steps, the polls, the calls, the traps and the
// jump tables, once registers and the frame are known. They expand the frame's pseudo-instructions
// (Instructions.hpp) through the same IAssembler the branch layout sizes with (Expansion.hpp), so the
// layout's sizes are the encoder's by construction, and the out-of-line paths (trap sites, slow paths, the
// host-call path) follow the body.
//
// The frame, from the caller's sp down (FrameLayout's totalBytes):
//
//   [frame record x29, x30][saved x19–x26, d8–d15 ascending][a pad word when they are odd]
//                                                                      save area: N bytes, a multiple of 16
//   [spill slots][outgoing area]                                       body: totalBytes − N, sp at its bottom
//
// The prologue is the canonical form P7's unwind information is built from (P6 "What P6 produces for P7"):
// stp x29, x30, [sp, #-N]!; mov x29, sp; stp (or str, for an odd last one) of each saved register into the
// save area; the body allocated by one sub or the probe loop. Before it, the entry's steps in the reference's
// order: the FunctionEntry poll, the call depth, the stack values, then the native stack check of sp −
// (totalBytes + StubReserveBytes) against ExecutionState::nativeStackLimit, so that nothing is allocated past
// the limit. The epilogue reverses it: mov sp, x29, the saves, ldp x29, x30, [sp], #N, ret.
//
// Windows arm64 unwinding wants a contiguous prologue (Task 1's carry C12, settled with P7): the entry's
// steps use x16 and x17 alone and leave sp, x29 and every callee-saved register as the caller left them, so
// the prologue above is one unbroken run its unwind codes describe on their own. The out-of-line
// FunctionEntry poll slow path pushes a frame record of its own and gets its own description (Task 16,
// recorded in P7's ledger too).

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/DivisionOverflow.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::arm64
{

/// The bytes of the frame record: x29 and x30, stored by the prologue's first instruction.
inline constexpr auto FrameRecordBytes = uint64_t { StackRuleRow.framePointerBytes };

/// The IR type of a function signature's value type (V128 is refused before compilation).
[[nodiscard]] intermediate::Type typeOf(binary::ValueType const& type) noexcept;

/// The forms that move a value of each type between a register and memory (a RawValue cell's first word, a
/// stack slot): at its own width.
struct ValueForms
{
    intermediate::Type type; ///< The type; equal to the row's index.
    Mnemonic load;           ///< Of the value's own width (a W load zero-extends).
    Mnemonic store;          ///< Of the value's own width.
};

/// Every type's forms, in Type order.
inline constexpr auto ValueFormTable = std::to_array<ValueForms>({
    { .type = intermediate::Type::I32, .load = Mnemonic::LdrW, .store = Mnemonic::StrW },
    { .type = intermediate::Type::I64, .load = Mnemonic::LdrX, .store = Mnemonic::StrX },
    { .type = intermediate::Type::F32, .load = Mnemonic::LdrS, .store = Mnemonic::StrS },
    { .type = intermediate::Type::F64, .load = Mnemonic::LdrD, .store = Mnemonic::StrD },
    { .type = intermediate::Type::Ref, .load = Mnemonic::LdrX, .store = Mnemonic::StrX },
    { .type = intermediate::Type::Pointer, .load = Mnemonic::LdrX, .store = Mnemonic::StrX },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, ValueFormTable.size()))
            if (std::to_underlying(ValueFormTable[index].type) != index)
                return false;
        return ValueFormTable.size() == std::to_underlying(intermediate::LastType) + std::size_t { 1 };
    }(),
    "ValueFormTable must hold one row per Type, at the index of its enumerator");

/// The forms of @p type.
[[nodiscard]] constexpr ValueForms const& valueFormOf(intermediate::Type type) noexcept
{
    return ValueFormTable[std::to_underlying(type)];
}

/// A Ref's word written into a RawValue cell at [@p base, #@p cell]: its kind and heap kind (bits 0–15) in
/// word 0, its address (bits 32–63) in word 1, through the temporaries @p first and @p second.
void refWordToCell(IAssembler& assembler,
                   GeneralRegister word,
                   GeneralRegister base,
                   int64_t cell,
                   GeneralRegister first,
                   GeneralRegister second);

/// The Ref word of the RawValue cell at [@p base, #@p cell] into @p word, through @p temporary:
/// refWordToCell()'s inverse.
void refWordFromCell(IAssembler& assembler,
                     GeneralRegister word,
                     GeneralRegister base,
                     int64_t cell,
                     GeneralRegister temporary);

/// The bytes of a RawValue cell: the host's values, one per parameter or result, two words each.
inline constexpr auto CellBytes = static_cast<int64_t>(sizeof(runtime::RawValue));

/// How many cells a CellCursor reaches from one base: the last one's first word within stp's scaled imm7
/// (504), the narrowest form a cell takes, its second word 8 past it within every other's.
inline constexpr auto CellWindow = std::size_t { 32 };

static_assert(static_cast<int64_t>(CellWindow - 1) * CellBytes <= 504 && CellWindow * CellBytes <= 4095,
              "a cell window must stay within stp's reach, and its advance within one add immediate");

/// The RawValue cells of a run, walked from a base register in ascending order: the base advances a window
/// at a time, so that every access's displacement stays within the forms' immediates however many values
/// the signature has. The base is a scratch register the run owns; it no longer points at the first cell
/// once the run passed a window.
class CellCursor
{
  public:
    /// A cursor whose base register @p base points at cell 0.
    explicit CellCursor(GeneralRegister base) noexcept: _base { base } {}

    /// The displacement of cell @p index from the base, after advancing the base past whole windows behind
    /// it (Require: no index below one already asked for).
    [[nodiscard]] int64_t displacementOf(IAssembler& assembler, std::size_t index);

  private:
    GeneralRegister _base;  ///< The base register.
    std::size_t _first = 0; ///< The cell the base points at.
};

/// One callee-saved register the prologue stores, and where: its offset from x29.
struct SavedRegister
{
    machine::PhysicalRegister reg {}; ///< The register.
    int64_t offset = 0;               ///< Its slot, from x29: 16 and up, in the save area.
};

/// What the prologue builds of a frame: the save area and the body below it.
struct FrameShape
{
    uint64_t saveAreaBytes = 0;            ///< N: the frame record and the saves, padded to a multiple of 16.
    uint64_t bodyBytes = 0;                ///< The rest of the frame, sp at its bottom: a multiple of 16.
    std::pmr::vector<SavedRegister> saves; ///< Every saved register, General then Float, ascending.
};

/// The shape of @p frame: its callee-saved registers General then Float in register order, one word each
/// from [x29, #16] up, all inside the save area, which a pad word rounds to 16 when they are odd (the frame
/// rule's saveAreaAlignment reserved it).
/// @param frame The allocator's frame.
/// @param memory What the saves allocate from.
[[nodiscard]] FrameShape frameShapeOf(machine::FrameLayout const& frame, std::pmr::memory_resource& memory);

/// What a save or a restore does.
enum class SaveTransfer : uint8_t
{
    Restore, ///< Loads.
    Save,    ///< Stores.
};

/// Saves or restores @p saves at their offsets above @p base: adjacent registers of one file as a pair (stp,
/// ldp), any other one alone (str, ldr).
void transferSaves(IAssembler& assembler,
                   std::span<SavedRegister const> saves,
                   GeneralRegister base,
                   SaveTransfer transfer);

/// Stores @p value to, or loads it from, the word slot at @p offset from sp: [sp, #offset] within the scaled
/// immediate's reach, through x16 past it (expandMove()), so that a slot of any offset encodes. A 32-bit
/// value moves as its word: its slot is a word, and only its low half is read.
/// @param assembler Where it is emitted.
/// @param value The register.
/// @param offset The slot's offset from sp (Require: within 32 bits).
/// @param transfer Save stores, Restore loads.
void transferSlot(IAssembler& assembler,
                  machine::PhysicalRegister value,
                  int64_t offset,
                  SaveTransfer transfer);

/// The stack the entry poll's slow path takes before the frame, at most: the frame record and every
/// argument register of the internal convention (x0–x8, v0–v7) it keeps across PollSlow, rounded to 16.
/// With the stub's own budget it must fit StubReserveBytes, which every caller's native check keeps free.
[[nodiscard]] uint64_t entryPathBytes() noexcept;

/// What the lowering of a pseudo-instruction emits around its pseudo-instruction, and what it defers: a
/// function's encode-time emitter over one IAssembler at a time. Constructed per function; the layout's
/// passes and the encoder each run beginBody() before the body, so that what one pass deferred is not
/// emitted by another.
class FunctionLowering final: public IPseudoExpander
{
  public:
    /// The lowering of @p function in @p frame, reaching @p labels.
    FunctionLowering(machine::MachineFunction const& function,
                     machine::FrameLayout const& frame,
                     machine::ModuleLabels const& labels,
                     std::pmr::memory_resource& memory);

    /// The prologue: the entry's steps, the native check, the frame. What it defers is kept by every
    /// beginBody() after it.
    void prologue(IAssembler& assembler);

    void beginBody() override;

    void expand(IAssembler& assembler,
                uint32_t instruction,
                Pseudo pseudo,
                std::span<machine::MachineOperand const> operands) override;

    /// Every deferred path and trap site, after the body.
    void finish(IAssembler& assembler);

  private:
    /// A path placed after the body.
    struct OutOfLinePath
    {
        /// What kind of path.
        enum class Kind : uint8_t
        {
            TrapSubject, ///< A trap site that also stores a subject register.
            PollSlow,    ///< A poll's slow path.
            EntryPoll,   ///< The FunctionEntry poll's slow path, before the frame.
            HostCall,    ///< A dispatched call's host-call path.
        };

        Kind kind = Kind::TrapSubject; ///< Which.
        LocalLabel label {};           ///< Where it starts.
        LocalLabel resume {};          ///< Where it returns to.
        uint32_t instruction = 0;      ///< The instruction it belongs to.
        runtime::TrapCode code {};     ///< TrapSubject: its trap.
        std::optional<machine::PhysicalRegister>
            reg {}; ///< TrapSubject: the subject; PollSlow: the countdown.
    };

    [[nodiscard]] LocalLabel trapSiteOf(IAssembler& assembler, runtime::TrapCode code);
    [[nodiscard]] LocalLabel pendingExit(IAssembler& assembler);
    void entryPoll(IAssembler& assembler);
    void entryCharge(IAssembler& assembler, uint64_t frameCost);
    void nativeStackCheck(IAssembler& assembler);
    void buildFrame(IAssembler& assembler);
    void leaveFrame(IAssembler& assembler);
    void poll(IAssembler& assembler, uint32_t instruction, std::optional<machine::PhysicalRegister> steps);
    void pollSlowPath(IAssembler& assembler, OutOfLinePath const& path);
    void entrySlowPath(IAssembler& assembler, OutOfLinePath const& path);
    void trapSite(IAssembler& assembler,
                  runtime::TrapCode code,
                  std::optional<machine::PhysicalRegister> subject);
    void switchTable(IAssembler& assembler, std::span<machine::MachineOperand const> operands);
    void callDispatched(IAssembler& assembler, uint32_t instruction);
    void hostCallPath(IAssembler& assembler, OutOfLinePath const& path);
    void loadIncoming(IAssembler& assembler,
                      std::span<machine::MachineOperand const> operands,
                      Pseudo pseudo);

    machine::MachineFunction const* _function;
    machine::FrameLayout const* _frame;
    machine::ModuleLabels const* _labels;
    std::pmr::memory_resource* _memory;
    FrameShape _shape;
    std::pmr::vector<std::pair<runtime::TrapCode, LocalLabel>> _trapSites;
    std::pmr::vector<OutOfLinePath> _deferred;
    std::optional<LocalLabel> _pendingExit {};
    std::size_t _prologueTrapSites = 0; ///< The trap sites the prologue named, which every body keeps.
    std::size_t _prologueDeferred = 0;  ///< The paths the prologue deferred, which every body keeps.
};

/// Calls runtime stub @p stub under the host convention from encode time: the execution state, the instance
/// context and @p operand (an immediate) in x0–x2, the stub's entry through x16, its status's whole W
/// register tested, a failed one to @p failed. Every register the host convention clobbers is free: the
/// instruction this belongs to declared them.
void callStubNow(IAssembler& assembler,
                 RuntimeStub stub,
                 std::optional<int64_t> operand,
                 LocalLabel failed,
                 std::pmr::memory_resource& memory);

/// Calls runtime stub @p stub as callStubNow() does, its third argument the register @p operand.
void callStubWith(IAssembler& assembler, RuntimeStub stub, GeneralRegister operand, LocalLabel failed);

/// The label of code label @p label, as a branch's target through IAssembler::branchTo().
[[nodiscard]] constexpr LocalLabel localOf(machine::CodeLabel label) noexcept
{
    return LocalLabel { std::to_underlying(label) };
}

/// Emits @p function, allocated, with @p frame: the prologue, the body in @p order with @p forms, the
/// out-of-line paths. What both the encoder and Arm64Target's code-limit check run.
/// @return The body's bytes: what layoutBranches() sized as codeBytes.
uint64_t emitFunction(machine::MachineFunction const& function,
                      machine::FrameLayout const& frame,
                      machine::ModuleLabels const& labels,
                      machine::BlockOrder const& order,
                      std::span<BranchForm const> forms,
                      IAssembler& assembler,
                      std::pmr::memory_resource& memory);

// --- Selection-time sequences (P6 Task 10)
// ---------------------------------------------------------------------------------------------------

/// Appends machine instructions to one block of a machine function during selection, over virtual registers:
/// what the selector and the selection-time sequences write through.
class Writer
{
  public:
    /// A writer appending to @p block of @p function.
    Writer(machine::MachineFunction& function, machine::BlockId block) noexcept:
        _function { &function }, _block { block }
    {
    }

    /// The block appended to.
    [[nodiscard]] machine::BlockId block() const noexcept { return _block; }

    /// Appends to @p block from now on.
    void moveTo(machine::BlockId block) noexcept { _block = block; }

    /// A new virtual register of @p registerClass.
    [[nodiscard]] machine::VirtualRegister create(machine::RegisterClass registerClass) const
    {
        return _function->createVirtualRegister(registerClass);
    }

    /// @p reg, read.
    [[nodiscard]] machine::MachineOperand use(machine::VirtualRegister reg) const
    {
        return machine::RegisterOperand { .name = _function->name(reg), .role = machine::OperandRole::Use };
    }

    /// @p reg, written.
    [[nodiscard]] machine::MachineOperand def(machine::VirtualRegister reg) const
    {
        return machine::RegisterOperand { .name = _function->name(reg), .role = machine::OperandRole::Def };
    }

    /// @p reg, read and written.
    [[nodiscard]] machine::MachineOperand useDef(machine::VirtualRegister reg) const
    {
        return machine::RegisterOperand { .name = _function->name(reg),
                                          .role = machine::OperandRole::UseDef };
    }

    /// The memory operand [@p base, #@p displacement].
    [[nodiscard]] machine::MachineOperand at(machine::VirtualRegister base, int64_t displacement = 0) const
    {
        return machine::MemoryOperand { .base = _function->name(base), .displacement = displacement };
    }

    /// The memory operand [@p base, @p index, lsl #log2(@p scale)].
    [[nodiscard]] machine::MachineOperand indexed(machine::VirtualRegister base,
                                                  machine::VirtualRegister index,
                                                  uint8_t scale) const
    {
        return machine::MemoryOperand { .base = _function->name(base),
                                        .index = _function->name(index),
                                        .scale = scale };
    }

    /// Appends @p pseudo with @p operands.
    /// @return The instruction's index.
    [[nodiscard]] uint32_t append(Pseudo pseudo, std::span<machine::MachineOperand const> operands) const
    {
        return _function->append(_block, opcodeOf(pseudo), operands);
    }

    /// Appends @p mnemonic with @p operands.
    void emit(Mnemonic mnemonic, std::initializer_list<machine::MachineOperand> operands) const
    {
        std::ignore =
            _function->append(_block, opcodeOf(mnemonic), std::span { operands.begin(), operands.size() });
    }

    /// Appends @p pseudo with @p operands.
    void emit(Pseudo pseudo, std::span<machine::MachineOperand const> operands) const
    {
        std::ignore = _function->append(_block, opcodeOf(pseudo), operands);
    }

    /// @copydoc emit(Pseudo, std::span<machine::MachineOperand const>) const
    void emit(Pseudo pseudo, std::initializer_list<machine::MachineOperand> operands) const
    {
        std::ignore =
            _function->append(_block, opcodeOf(pseudo), std::span { operands.begin(), operands.size() });
    }

  private:
    machine::MachineFunction* _function;
    machine::BlockId _block;
};

/// The width of a float a sequence works on.
enum class FloatWidth : uint8_t
{
    Single, ///< F32: the S forms.
    Double, ///< F64: the D forms.
};

/// The forms and constants of the sequences over a float of one width: a row of FloatFormTable.
struct FloatForms
{
    FloatWidth width;       ///< The width; equal to the row's index.
    OperandWidth bits;      ///< The General register width that holds its bits.
    Mnemonic compare;       ///< fcmp.
    Mnemonic select;        ///< fcsel.
    Mnemonic toGeneral;     ///< fmov of its bits into a General register.
    Mnemonic toFloat;       ///< fmov of a General register's bits into it.
    Mnemonic fromImmediate; ///< fmov of an 8-bit float immediate.
    Mnemonic andImmediate;  ///< and of a bit mask, at bits' width.
    Mnemonic orr;           ///< orr of two registers, at bits' width.
    uint64_t signMask;      ///< Its sign bit.
    uint64_t canonicalNan;  ///< Its canonical NaN: positive, quiet, the payload's top bit alone.
};

/// Every float width's forms, in FloatWidth order.
inline constexpr auto FloatFormTable = std::to_array<FloatForms>({
    { .width = FloatWidth::Single,
      .bits = OperandWidth::W32,
      .compare = Mnemonic::FcmpS,
      .select = Mnemonic::FcselS,
      .toGeneral = Mnemonic::FmovWS,
      .toFloat = Mnemonic::FmovSW,
      .fromImmediate = Mnemonic::FmovSImmediate,
      .andImmediate = Mnemonic::AndImmediateW,
      .orr = Mnemonic::OrrW,
      .signMask = 0x8000'0000,
      .canonicalNan = 0x7FC0'0000 },
    { .width = FloatWidth::Double,
      .bits = OperandWidth::X64,
      .compare = Mnemonic::FcmpD,
      .select = Mnemonic::FcselD,
      .toGeneral = Mnemonic::FmovXD,
      .toFloat = Mnemonic::FmovDX,
      .fromImmediate = Mnemonic::FmovDImmediate,
      .andImmediate = Mnemonic::AndImmediateX,
      .orr = Mnemonic::OrrX,
      .signMask = 0x8000'0000'0000'0000,
      .canonicalNan = 0x7FF8'0000'0000'0000 },
});

static_assert(std::to_underlying(FloatFormTable[0].width) == 0
                  && std::to_underlying(FloatFormTable[1].width) == 1,
              "FloatFormTable must hold Single's forms, then Double's");

/// The forms of @p width.
[[nodiscard]] constexpr FloatForms const& floatFormsOf(FloatWidth width) noexcept
{
    return FloatFormTable[std::to_underlying(width)];
}

/// The float width of @p type (Require: F32 or F64).
[[nodiscard]] FloatWidth floatWidthOf(intermediate::Type type) noexcept;

/// The trap at a trap site of @p code, taken on @p condition of the flags before it (Pseudo::TrapIf).
void trapIf(Writer const& writer, ConditionCode condition, runtime::TrapCode code);

/// The trap at a trap site of @p code, taken when @p value, at @p width, is zero: cbz (Pseudo::TrapIfZero).
void trapIfZero(Writer const& writer,
                OperandWidth width,
                machine::VirtualRegister value,
                runtime::TrapCode code);

/// The float constant of @p bits at @p width into @p result: fmov's immediate where it stands for the bits
/// exactly, the zero register's for +0, else the bits synthesized in a General register and moved.
void floatConstant(Writer const& writer, FloatWidth width, uint64_t bits, machine::VirtualRegister result);

/// @p value, or the canonical NaN of its width when it is a NaN: fcmp of it with itself, fcsel on vs. What
/// Deterministic mode follows every NaN-producing operation with.
[[nodiscard]] machine::VirtualRegister canonicalizeNan(Writer const& writer,
                                                       FloatWidth width,
                                                       machine::VirtualRegister value);

/// The magnitude of @p magnitude with the sign of @p sign, on their bits through General registers: a NaN
/// keeps its payload, as Wasm's copysign must.
[[nodiscard]] machine::VirtualRegister copySign(Writer const& writer,
                                                FloatWidth width,
                                                machine::VirtualRegister magnitude,
                                                machine::VirtualRegister sign);

/// A trapping float-to-integer truncation: its conversion and the open interval it converts.
struct CheckedTruncation
{
    FloatWidth source = FloatWidth::Single; ///< The float it reads.
    Mnemonic convert = Mnemonic::FcvtzsWS;  ///< fcvtzs or fcvtzu at the result's width.
    uint64_t lowerBits = 0; ///< The exclusive lower bound's bits (intermediate::TruncationBoundTable).
    uint64_t upperBits = 0; ///< The exclusive upper bound's bits.
};

/// The trapping truncation @p truncation of @p value: a NaN traps InvalidConversionToInteger, a value at or
/// below the lower bound or at or above the upper one IntegerOverflow, in that order, as numerics:: checks;
/// then fcvtz*, exact on every value left.
[[nodiscard]] machine::VirtualRegister truncateChecked(Writer const& writer,
                                                       CheckedTruncation const& truncation,
                                                       machine::VirtualRegister value);

/// An integer division or remainder: arm64's sdiv and udiv trap on nothing, so the sequence checks.
struct Division
{
    OperandWidth width = OperandWidth::W32;                  ///< The operands' width.
    Mnemonic divide = Mnemonic::SdivW;                       ///< sdiv or udiv.
    std::optional<Mnemonic> remainder {};                    ///< msub, for a remainder: a − quotient × b.
    DivisionOverflow overflow = DivisionOverflow::Unchecked; ///< Whether the minimum by −1 traps.
};

/// @p a divided by @p b as @p division says: a zero @p b traps IntegerDivideByZero (cbz); under
/// DivisionOverflow::Trapped, the minimum by −1 traps IntegerOverflow (cmn b, #1; csel of a or 0; cmp of it
/// with #1, whose subtraction overflows exactly for the minimum; b.vs); then the division, and for a
/// remainder msub. The minimum rem −1 is 0 with no special case: sdiv gives the minimum, and the minimum less
/// itself is 0.
[[nodiscard]] machine::VirtualRegister divide(Writer const& writer,
                                              Division const& division,
                                              machine::VirtualRegister a,
                                              machine::VirtualRegister b);

} // namespace isoline::compiler::arm64
