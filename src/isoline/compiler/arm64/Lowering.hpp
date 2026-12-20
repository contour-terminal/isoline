// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's lowering sequences, of two kinds by when they run.
//
// Selection-time sequences (P6 Tasks 10 and 11) append machine instructions over virtual registers through a
// Writer: the exact float, conversion and division lowerings, and the memory, table and reference sequences
// with their Spectre clamps (LoweringMemory.cpp), that a selection row names (Selection.def) where one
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
//   [frame record x29, x30][context slot, a module's that reloads its context][saved x19–x26, d8–d15
//   ascending][a pad word when they are odd]                           save area: N bytes, a multiple of 16
//   [spill slots][outgoing area]                                       body: totalBytes − N, sp at its bottom
//
// The prologue is the canonical form P7's unwind information is built from (P6 "What P6 produces for P7"):
// stp x29, x30, [sp, #-N]!; stp (or str, for an odd last one) of each saved register into the save area;
// mov x29, sp; the body allocated by one sub or the probe loop. x29 is set last of the saves because Windows
// undoes the codes in reverse wherever it unwinds past the prologue: set_fp then restores sp from x29 before
// any save is read, so sp may move in the body (the poll slow path's saves below it) unrecorded. Before it,
// the entry's steps in the reference's order: the FunctionEntry poll, the call depth, the stack values, then
// the native stack check of sp − totalBytes against ExecutionState::nativeStackFloor (the limit with
// StubReserveBytes folded in), so that nothing is allocated past the limit. The epilogue reverses it: mov sp,
// x29 (none without a body, sp being x29 already), the saves, ldp x29, x30, [sp], #N, then the stack
// arguments the caller passed popped (StackArgumentCleanup::Callee: add sp after the autiasp, so that it
// authenticates at the sp the entry signed against), ret. A caller subtracts them again after its call. A
// tail call (P5b Decision D7, FunctionLowering::tailCall()) restores the saves and the frame record the same
// way, moves its stack arguments into its caller's incoming area from the top down, and branches with sp
// where its callee's caller expects it: b to a function of the module, br x16 to a row's code, moved into x16
// right before it (verifyTailBranches()); the code from the restored frame to the branch is a frame
// description of its own, recording nothing, and the function's resumes after it.
//
// Windows arm64 unwinding wants a contiguous prologue (Task 1's carry C12, settled with P7): the entry's
// steps use x16, x17 and the entry countdown's x15 alone (EntryCountdown) and leave sp, x29 and every
// callee-saved register as the caller left them, so
// the prologue above is one unbroken run its unwind codes describe on their own. The out-of-line
// FunctionEntry poll slow path pushes a frame record of its own and gets its own description (Task 16,
// recorded in P7's ledger too).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/GcSelection.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/arm64/AtomicInstructions.hpp>
#include <isoline/compiler/arm64/DivisionOverflow.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/FrameAccounting.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/ConstantDivision.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/HostAdapterTable.hpp>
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
    { .type = intermediate::Type::V128, .load = Mnemonic::LdrQ, .store = Mnemonic::StrQ },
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
/// from [x29, #16] up (past the context slot, [x29, #16], in a frame that has one: contextSlot()), all inside
/// the save area, which a pad word rounds to 16 when they are odd (the frame rule's saveAreaAlignment
/// reserved it).
/// @param frame The allocator's frame.
/// @param memory What the saves allocate from.
[[nodiscard]] FrameShape frameShapeOf(machine::FrameLayout const& frame, std::pmr::memory_resource& memory);

/// What a save or a restore does.
enum class SaveTransfer : uint8_t
{
    Restore, ///< Loads.
    Save,    ///< Stores.
};

/// Saves or restores @p saves at their offsets above @p base: adjacent registers of one file in adjacent
/// slots as a pair (stp, ldp), any other one alone (str, ldr), so that a recorded save is one an unwind
/// code describes.
/// @param recording Whether each save is recorded (a prologue's: Require: @p base is sp, @p transfer Save).
void transferSaves(IAssembler& assembler,
                   std::span<SavedRegister const> saves,
                   GeneralRegister base,
                   SaveTransfer transfer,
                   UnwindRecording recording);

/// Stores @p value to, or loads it from, the slot at @p offset from sp: [sp, #offset] within the scaled
/// immediate's reach, through x16 past it (expandMove()), so that a slot of any offset encodes. A 32-bit
/// value moves as its word: its slot is a word, and only its low half is read. A V128 moves its 16 bytes
/// (ldr q, str q: P5b Decision D4), never a word of them.
/// @param assembler Where it is emitted.
/// @param value The register.
/// @param offset The slot's offset from sp (Require: within 32 bits).
/// @param transfer Save stores, Restore loads.
/// @param width The value's width: Vector for a V128 (in a Float register), Word for every other value.
void transferSlot(IAssembler& assembler,
                  machine::PhysicalRegister value,
                  int64_t offset,
                  SaveTransfer transfer,
                  machine::ValueWidth width);

/// Which way sp moves.
enum class StackDirection : uint8_t
{
    Down, ///< Toward lower addresses: sub.
    Up,   ///< Toward higher addresses: add.
};

/// Moves sp by @p bytes in @p direction (Require: below 2^32): one or two add or sub immediates, the high one
/// shifted by 12, below 2^24; past it the bytes in w17 (movz, movk), added or subtracted zero-extended, so
/// that x17 is the only register written and what x16 holds survives it. Nothing for no bytes. A callee's pop
/// of its stack arguments, and its caller's subtraction of them again (StackArgumentCleanup::Callee).
/// @param assembler Where it is emitted.
/// @param bytes The bytes.
/// @param direction Up (add) or Down (sub).
void adjustStackPointer(IAssembler& assembler, uint64_t bytes, StackDirection direction);

/// The stack the entry poll's slow path takes before the frame, at most: the frame record and every
/// argument register of the internal convention (x0–x8, v0–v7) it keeps across PollSlow, rounded to 16.
/// With the stub's own budget it must fit StubReserveBytes, which every caller's native check keeps free.
/// In a function of vectors (@p wide Yes) the float argument registers are kept as q, a v128 argument's 16
/// bytes (#210's review, S2).
/// @param wide Whether the function involves a v128.
[[nodiscard]] uint64_t entryPathBytes(machine::WideValues wide) noexcept;

/// Where the FunctionEntry poll leaves the step countdown it stored, its slow path too: x15, which no
/// internal argument passes and the prologue keeps, so that the body takes it from there (the selection's
/// copy out of it) instead of loading it back right after the store.
inline constexpr auto EntryCountdown = GeneralRegister::X15;

/// The frame counts as one pair of words of the execution state, which one ldp loads and one stp stores:
/// the stack values left, then the call depth left with the four bytes of padding after it
/// (ExecutionState::callDepthPadding, written back as they were read, or as zero by a 32-bit operation on the
/// depth: padding either way, and no field, which ContextLayout.hpp asserts).
inline constexpr auto FrameCountPair =
    std::to_array({ ExecutionStateField::StackValuesLeft, ExecutionStateField::CallDepthLeft });

static_assert(layoutOf(FrameCountPair[1]).offset == layoutOf(FrameCountPair[0]).offset + 8
                  && layoutOf(FrameCountPair[0]).size == 8 && layoutOf(FrameCountPair[1]).size == 4
                  && layoutOf(ExecutionStateField::NativeStackFloor).offset
                         == layoutOf(FrameCountPair[1]).offset + 8
                  && layoutOf(FrameCountPair[0]).offset % 8 == 0
                  && layoutOf(ExecutionStateField::CallDepthPadding).offset
                         == layoutOf(FrameCountPair[1]).offset + 4,
              "the stack values and the call depth must be adjacent words, padding after the depth");

/// What Pseudo::Entry's prologue does with the frame counts (its second operand): nothing, the charge, or
/// the charge's check alone, which stores nothing (intermediate::FrameAccounting::CheckedOnly).
enum class EntryFrame : uint8_t
{
    None,   ///< The function's entry block does not open with its frame's charge.
    Charge, ///< The prologue charges the frame: an ldp, the subs and traps, an stp.
    Check,  ///< The prologue checks the frame: the ldp, the subs and traps, no stp.
};

/// The EntryFrame of a function whose frame is accounted for as @p accounting says.
[[nodiscard]] constexpr EntryFrame entryFrameOf(intermediate::FrameAccounting accounting) noexcept
{
    switch (accounting)
    {
        case intermediate::FrameAccounting::Charged: return EntryFrame::Charge;
        case intermediate::FrameAccounting::CheckedOnly: break;
    }
    return EntryFrame::Check;
}

/// The position of @p field in FrameCountPair (Require: one of it).
[[nodiscard]] constexpr std::size_t framePairSlotOf(ExecutionStateField field) noexcept
{
    auto const found = std::ranges::find(FrameCountPair, field);
    Require(found != FrameCountPair.end());
    return static_cast<std::size_t>(found - FrameCountPair.begin());
}

/// The registers a poll's slow path keeps around its host call: every allocatable register the host
/// convention clobbers, which the Safepoint convention preserves (x0–x15, then v0–v7 and v16–v31), General
/// then Float, each in its allocation order; in a function of vectors every allocatable Float register,
/// v8–v15 too, whose upper halves the host call clobbers (#210's review, S1).
/// @param memory What the list allocates from.
/// @param wide Whether the function involves a v128.
/// @return The registers.
[[nodiscard]] std::pmr::vector<machine::PhysicalRegister> pollKeptRegisters(std::pmr::memory_resource& memory,
                                                                            machine::WideValues wide);

/// The stack a poll's slow path takes below its function's frame: a word per pollKeptRegisters() register,
/// in a function of vectors a q (16 bytes) per Float one, rounded to 16. With the stub's own budget it must
/// fit StubReserveBytes, which every native check keeps free below its frame.
/// @param wide Whether the function involves a v128.
[[nodiscard]] uint64_t pollPathBytes(machine::WideValues wide) noexcept;

/// What the lowering of a pseudo-instruction emits around its pseudo-instruction, and what it defers: a
/// function's encode-time emitter over one IAssembler at a time. Constructed per function; the layout's
/// passes and the encoder each run beginBody() before the body, so that what one pass deferred is not
/// emitted by another.
class FunctionLowering final: public IPseudoExpander
{
  public:
    /// The lowering of @p function in @p frame, reaching @p labels, hardened as @p hardening asks: its call
    /// target's placement first in the prologue, its jump targets' at every br_table target block, its
    /// placement before a return before the ret.
    FunctionLowering(machine::MachineFunction const& function,
                     machine::FrameLayout const& frame,
                     machine::ModuleLabels const& labels,
                     OsHardeningRow const& hardening,
                     std::pmr::memory_resource& memory);

    /// The prologue: the call target's placement, the entry's steps, the native check, the frame. What it
    /// defers is kept by every beginBody() after it.
    void prologue(IAssembler& assembler) override;

    void beginBody() override;

    void enterBlock(IAssembler& assembler, machine::BlockId block) override;

    [[nodiscard]] bool entersWithCode(machine::BlockId block) const override;

    void expand(IAssembler& assembler,
                uint32_t instruction,
                Pseudo pseudo,
                std::span<machine::MachineOperand const> operands) override;

    /// Every deferred path and trap site, after the body.
    void finish(IAssembler& assembler) override;

    /// Where the last emission placed each direct tail call's b (Pseudo::TailCallDirect), as the assembler's
    /// offsets: the branches leaving the function that verifyTailBranches() checks beside every br x16.
    [[nodiscard]] std::span<uint64_t const> directTailBranches() const noexcept
    {
        return _directTailBranches;
    }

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
            /// A dispatched tail call's host-call path: the host function called from this frame, then this
            /// function returns its results (P5b Decision D7: only a host row takes call-then-return).
            HostTailCall,
            /// A dispatched tail call that left its frame's release to the callee's Dispatched tail entry,
            /// through a row without one (runtime::FunctionDispatch::tailCode null): the frame released
            /// here, then the row's code entered as an untailed callee's, or its host-call path taken.
            UntailedRow,
        };

        Kind kind = Kind::TrapSubject; ///< Which.
        LocalLabel label {};           ///< Where it starts.
        LocalLabel resume {};          ///< Where it returns to.
        LocalLabel host {};            ///< UntailedRow: the tail call's host-call path.
        /// HostCall, where the function records exception sites: the offset of the return address of the
        /// dispatched call's in-line call, its site, which the host path's CallHost records as its exit (P5b
        /// Decision D15), in the assembler that emitted it.
        std::optional<uint64_t> site {};
        uint32_t instruction = 0;      ///< The instruction it belongs to.
        runtime::TrapCode code {};     ///< TrapSubject: its trap.
        runtime::PollSite pollSite {}; ///< PollSlow: the poll's site.
        std::optional<machine::PhysicalRegister>
            reg {}; ///< TrapSubject: the subject; PollSlow: the countdown.
        /// TrapSubject: the step countdown it stores first; none when the state holds it.
        std::optional<machine::PhysicalRegister> countdown {};
    };

    /// How a block is entered.
    enum class BlockEntry : uint8_t
    {
        Direct,          ///< By branches and fall-through alone.
        JumpTableTarget, ///< By a br_table's br too.
        /// An exception's landing pad (P5b Decision D15): by the resume sequence's br, from any frame.
        LandingPad,
    };

    /// A trap site: its code, the step countdown its path stores first (none: the state holds it), and
    /// where it starts. One per code and countdown.
    struct TrapSite
    {
        runtime::TrapCode code {};                          ///< Its trap.
        std::optional<machine::PhysicalRegister> countdown; ///< What it stores first, if any.
        LocalLabel label {};                                ///< Where it starts.
    };

    [[nodiscard]] LocalLabel trapSiteOf(IAssembler& assembler,
                                        runtime::TrapCode code,
                                        std::optional<machine::PhysicalRegister> countdown);
    [[nodiscard]] LocalLabel pendingExit(IAssembler& assembler);
    /// The label of the path a stub's status that may be Resume (P5b Decision D15) takes when it is not
    /// StubSucceeded, in x0: on to the resume sequence for Resume, else to the pending exit.
    [[nodiscard]] LocalLabel unwoundExit(IAssembler& assembler);
    /// Whether the function records exception sites, so that its stub calls that may unwind record the exit
    /// frame and take Resume (P5b Decisions D15, D17): where it has safepoints at all.
    [[nodiscard]] bool recordsExits() const noexcept { return !_function->safepoints().empty(); }
    /// Calls stub @p stub, its arguments in x0–x2 already, as one that may unwind (P5b Decisions D15, D17):
    /// the exit frame recorded first (x29, and the return address at offset @p exit of the assembler, or the
    /// call's own where none), then the call, whose return address is instruction @p site's site where given.
    void callUnwindingStub(IAssembler& assembler,
                           RuntimeStub stub,
                           std::optional<uint64_t> exit,
                           std::optional<uint32_t> site);
    void resumeSequence(IAssembler& assembler);
    void entryPoll(IAssembler& assembler);
    void entryCharge(IAssembler& assembler, uint64_t frameCost, EntryFrame frame);
    void nativeStackCheck(IAssembler& assembler);
    void buildFrame(IAssembler& assembler);
    void leaveFrame(IAssembler& assembler);
    /// Moves sp from the body's bottom back to x29, at the save area: mov sp, x29, nothing when the frame has
    /// no body (sp is x29 already).
    void releaseBody(IAssembler& assembler) const;
    /// A Pseudo::Poll's registers: its countdown, decremented in place, and the interrupt flag's address; a
    /// Pseudo::PollCountdown's countdown alone, which tests no flag.
    struct PollRegisters
    {
        machine::PhysicalRegister steps; ///< The countdown.
        /// The interrupt flag's address (Operation::InterruptFlagAddress); none for a PollCountdown.
        std::optional<machine::PhysicalRegister> flag;
    };
    void poll(IAssembler& assembler, uint32_t instruction, std::optional<PollRegisters> registers);
    void pollSlowPath(IAssembler& assembler, OutOfLinePath const& path);
    void entrySlowPath(IAssembler& assembler, OutOfLinePath const& path);
    void dispatchedTailTarget(IAssembler& assembler, uint32_t instruction);
    void untailedRowPath(IAssembler& assembler, OutOfLinePath const& path);
    void tailEntry(IAssembler& assembler);
    void tailEntryOf(IAssembler& assembler, machine::TailEntryKind kind, machine::CodeLabel entry);
    void moveTailEnteredCounts(IAssembler& assembler, machine::TailEntryKind kind, LocalLabel slow) const;
    void releasePendingFrame(IAssembler& assembler,
                             std::optional<uint64_t> cost,
                             machine::TailEntryKind kind);
    void trapSite(IAssembler& assembler,
                  runtime::TrapCode code,
                  std::optional<machine::PhysicalRegister> subject,
                  std::optional<machine::PhysicalRegister> countdown);
    void switchTable(IAssembler& assembler, std::span<machine::MachineOperand const> operands);
    void callDispatched(IAssembler& assembler, uint32_t instruction);
    void hostCallPath(IAssembler& assembler, OutOfLinePath const& path);
    /// Whether a typed leaf host function may have the signature @p parameters to @p results: numbers and
    /// V128s alone (runtime::IsTypedHostSignature).
    [[nodiscard]] static bool typedLeafSignature(std::span<intermediate::Type const> parameters,
                                                 std::span<intermediate::Type const> results);
    /// A host-call path's typed leaf branch (docs/design/typed-host-functions.md): when the row's context is
    /// a runtime::TypedHostRecord, bl to the module's adapter of the signature (emitHostAdapter()), then on
    /// to
    /// @p cellResults (results in cells), the path's end, the generic path @p generic or the pending exit, as
    /// its status says; otherwise on to @p generic.
    void typedLeafSite(IAssembler& assembler,
                       OutOfLinePath const& path,
                       std::span<intermediate::Type const> parameters,
                       std::span<intermediate::Type const> results,
                       LocalLabel cellResults,
                       LocalLabel generic);
    void tailCall(IAssembler& assembler, uint32_t instruction, Pseudo pseudo);
    void moveTailArguments(IAssembler& assembler, uint64_t outgoing);
    void describeBuiltFrame(IAssembler& assembler);
    void authenticateAwayFromEntry(IAssembler& assembler);
    void reloadContext(IAssembler& assembler);
    /// Records the return address of the Wasm call just emitted, instruction @p instruction's, where the
    /// function has safepoints (P5b Decision D16).
    void recordReturnAddress(IAssembler& assembler, uint32_t instruction) const;
    void loadVectorConstant(IAssembler& assembler, std::span<machine::MachineOperand const> operands);
    void loadIncoming(IAssembler& assembler,
                      std::span<machine::MachineOperand const> operands,
                      Pseudo pseudo);

    machine::MachineFunction const* _function;
    machine::FrameLayout const* _frame;
    machine::ModuleLabels const* _labels;
    OsHardeningRow _hardening;
    std::pmr::memory_resource* _memory;
    std::pmr::vector<BlockEntry> _blockEntries; ///< Per block, how it is entered.
    FrameShape _shape;
    /// The bytes of the stack arguments the function's caller passed, which its returns and tail calls pop
    /// (StackArgumentCleanup::Callee): Pseudo::Entry's fourth operand, 0 without one.
    uint64_t _incomingStackBytes = 0;
    std::pmr::vector<TrapSite> _trapSites;
    std::pmr::vector<OutOfLinePath> _deferred;
    std::pmr::vector<uint64_t> _directTailBranches; ///< directTailBranches().
    std::optional<LocalLabel> _pendingExit {};
    std::optional<LocalLabel> _unwoundExit {}; ///< unwoundExit(), once named.
    std::size_t _prologueTrapSites = 0;        ///< The trap sites the prologue named, which every body keeps.
    std::size_t _prologueDeferred = 0;         ///< The paths the prologue deferred, which every body keeps.
    /// What the prologue's entry did, which the tail entry (tailEntry()) repeats: whether it polled, how it
    /// accounted for the frame and at what cost, and where its poll and its native check begin.
    struct EntryShape
    {
        bool polls = false;                  ///< Whether it runs the FunctionEntry poll.
        EntryFrame frame = EntryFrame::None; ///< How it accounts for the frame.
        uint64_t cost = 0;                   ///< The frame's cost in stack values.
        LocalLabel afterSigning {};          ///< Right after the call target's hardening: the poll.
        LocalLabel nativeCheck {};           ///< The native stack check, after the frame's accounting.
    };
    EntryShape _entry {};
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

/// The register a host-call path passes a typed leaf host adapter the row's runtime::TypedHostRecord in: no
/// argument's (the internal convention passes them in x0–x7 and v0–v7).
inline constexpr auto HostAdapterRecord = GeneralRegister::X13;

using machine::HostAdapterStatus; // returned in x17

/// Emits the typed leaf host adapter of @p parameters to @p results at @p entry
/// (docs/design/typed-host-functions.md): entered by bl from a host-call path, the row's record in
/// HostAdapterRecord, it checks the host frame's stack values and polls at FunctionEntry, calls the record's
/// thunk with the arguments as its words, polls at HostReturn, and places a single result in its register
/// (several, or a V128, the thunk left in the host scratch), returning its HostAdapterStatus in x17.
void emitHostAdapter(IAssembler& assembler,
                     std::span<intermediate::Type const> parameters,
                     std::span<intermediate::Type const> results,
                     LocalLabel entry,
                     OsHardeningRow const& hardening,
                     std::pmr::memory_resource& memory);

/// Calls runtime stub @p stub as callStubNow() does, its third argument the register @p operand.
void callStubWith(IAssembler& assembler, RuntimeStub stub, GeneralRegister operand, LocalLabel failed);

/// Puts the address @p displacement bytes from here into x17: one adr within its 1 MiB reach, else an adr of
/// here less the distance, through x16 (a function past 1 MiB of code, whose sites lie behind).
/// @param assembler The function's assembler.
/// @param displacement The address's distance from the instruction emitted here.
/// @param memory Where a long constant's expansion lives.
void addressAt(IAssembler& assembler, int64_t displacement, std::pmr::memory_resource& memory);

/// The label of code label @p label, as a branch's target through IAssembler::branchTo().
[[nodiscard]] constexpr LocalLabel localOf(machine::CodeLabel label) noexcept
{
    return LocalLabel { std::to_underlying(label) };
}

/// The blocks @p function's jump tables enter: each Switch's fallback and targets, each block once, in
/// BlockId order however often the tables name it, so that the list is bounded by the blocks, not the labels.
/// The one reading of a Switch's operands both the lowering (which pads them) and Arm64Target::encode()
/// (which verifies the pads) share.
/// @param function The function.
/// @param memory What the list is kept in.
/// @return The blocks.
[[nodiscard]] std::pmr::vector<machine::BlockId> jumpTableTargetsOf(machine::MachineFunction const& function,
                                                                    std::pmr::memory_resource& memory);

/// Emits what @p row places at @p site (placementOf()): nothing where it places nothing.
void placeHardening(IAssembler& assembler, OsHardeningRow const& row, HardeningSite site);

/// Opens a frame description at a call target (IAssembler::recordFrame()), signed as @p row asks, and
/// places the target's entry (HardeningSite::CallTarget): the signing instruction recorded where it signs.
/// @param assembler Where it is emitted.
/// @param row The OS's row.
void enterCallTarget(IAssembler& assembler, OsHardeningRow const& row);

/// Pushes the frame record with @p bytes reserved for it and the saves (`stp x29, x30, [sp, #-bytes]!`),
/// recorded; setFramePointer() points x29 at it once the saves are stored.
/// @param assembler Where it is emitted.
/// @param bytes The bytes reserved (Require: a multiple of 16, at most 512: save_fplr_x's reach).
void pushFrameRecord(IAssembler& assembler, uint64_t bytes);

/// Points x29 at the frame record just pushed (`mov x29, sp`), recorded: after the prologue's saves, sp
/// still at the record, so that an unwinder undoing the codes in reverse restores sp from x29 before it
/// reads a save, wherever sp stands in the body.
/// @param assembler Where it is emitted.
void setFramePointer(IAssembler& assembler);

/// Emits @p function, allocated, through @p lowering: the prologue, the body in @p order, the out-of-line
/// paths, every branch in its form of @p layout (emitFunctionWith()). What both the encoder and
/// Arm64Target's code-limit check run, with the lowering the layout's passes ran: its prologue starts it
/// afresh, so no emission copies its per-block state.
/// @return Where the body lies: its bytes are what layoutBranches() sized as codeBytes.
BodyExtent emitFunction(machine::MachineFunction const& function,
                        machine::BlockOrder const& order,
                        BranchLayout const& layout,
                        IAssembler& assembler,
                        std::pmr::memory_resource& memory,
                        FunctionLowering& lowering);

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

    /// A new virtual Float register that holds a V128 (P5b Decision D4): a vector's 16 bytes are what its
    /// moves and spills keep.
    [[nodiscard]] machine::VirtualRegister createVector() const
    {
        return _function->createVirtualRegister(machine::RegisterClass::Float, machine::ValueWidth::Vector);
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

    /// @p reg, written before the instruction's uses are read (an early clobber).
    [[nodiscard]] machine::MachineOperand early(machine::VirtualRegister reg) const
    {
        return machine::RegisterOperand { .name = _function->name(reg), .role = machine::OperandRole::Early };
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

    /// Appends @p mnemonic with @p operands.
    void emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) const
    {
        std::ignore = _function->append(_block, opcodeOf(mnemonic), operands);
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

    /// Names the step countdown the trap sites written from now on store as they trap (TrapCountdown); none
    /// once the execution state holds the live one, or the block ends.
    void trapsStore(std::optional<machine::VirtualRegister> countdown) noexcept
    {
        _trapCountdown = countdown;
    }

    /// The step countdown trapsStore() named, as a memory operand that may fault names it
    /// (machine::MemoryOperand::countdown); kind None where none is named and the execution state holds it.
    [[nodiscard]] machine::RegisterName trapCountdownName() const
    {
        return _trapCountdown ? _function->name(*_trapCountdown) : machine::RegisterName {};
    }

    /// Appends a trap site, Trap, TrapIf, TrapIfSubject or TrapIfZero, with @p operands, then the countdown
    /// its trap path stores (trapsStore()), if one is named.
    void emitTrap(Pseudo pseudo, std::initializer_list<machine::MachineOperand> operands) const;

  private:
    machine::MachineFunction* _function;
    machine::BlockId _block;
    std::optional<machine::VirtualRegister> _trapCountdown {}; ///< What trapsStore() named.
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

/// div_u or rem_u of a 32-bit @p a by a constant, as @p plan computes it (machine/ConstantDivision.hpp): no
/// udiv and no trap (the divisor is nonzero), and a's low word alone read. A power of two is a lsr, or an and
/// of the low bits (a remainder by 1 is 0); otherwise umull of a by the multiplier, and the product's lsr,
/// with for a 33-bit multiplier the product's high word plus a (add, uxtw) in between; a remainder is a less
/// the quotient times the divisor (msub).
[[nodiscard]] machine::VirtualRegister divideUnsignedByConstant(Writer const& writer,
                                                                machine::UnsignedDivision32 const& plan,
                                                                DivisionResult result,
                                                                machine::VirtualRegister a);

// --- Memories, tables, references and the Spectre guard (P6 Task 11)
// ---------------------------------------------------------------------------------------------------
//
// A memory pointer's register holds the end of the access it was checked for: checkMemory's is base + index
// + offset + size, the very value its bounds check compares, and under SpectreGuard::Enabled the value its
// csel zeroes (P6 Decision "Bounds checks and the Spectre guard on arm64": the clamp covers the final
// effective address). An access reaches its address back by a negative displacement alone, ldur/stur [p,
// #−bias], where the bias is the size of the guard at the root of its pointer's chain (pointerBiasOf()); a
// pointer whose clamp left 0 reaches −bias, which no EL0 mapping holds, never a byte the guest chose.
// guardAddress keeps its operand's bias and clamps again; inBoundsAddress, which no guest index reaches, has
// a bias of 0. No offset the guest chose is ever added to a register after its csel and csdb (Guards.hpp's
// rule, tested by Arm64Memory.clampCoversTheStaticOffset). checkMemoryContained, a store's check under guard
// pages whose every address the layout's reservation contains
// (intermediate::PointerClamp::WithinReservation), is lowered as checkMemory under SpectreGuard::Disabled:
// the compare and the trap, no csel, no csdb; a guardAddress of its pointer keeps no select either (the
// selector's spectreOf()).
//
// Every memory32 address computation reads the index through uxtw (Review Focus 2: an I32's register is
// trusted for its low 32 bits only). A memory64 end is computed with adds and its carry folded into all ones
// (csinv), so that one compare decides both the trap and the clamp: a wrapped end never passes the clamp
// under a mispredicted overflow branch.

/// Whether a checkMemory forms its pointer, or leaves its address to the one access that uses it.
enum class AddressUse : uint8_t
{
    Formed, ///< The pointer: the end, base + it, clamped under SpectreGuard::Enabled.
    /// None: its access addresses [base, index] itself (offset 0, unclamped: SpectreGuard::Disabled, or a
    /// check that needs no select).
    FoldedIntoUser,
};

/// One checkMemory's operands and immediates.
struct MemoryCheck
{
    machine::VirtualRegister index {};            ///< The index, the memory's address type.
    machine::VirtualRegister base {};             ///< The memory's base.
    machine::VirtualRegister bound {};            ///< The memory's size in bytes.
    uint64_t offset = 0;                          ///< The access's static offset.
    uint64_t size = 0;                            ///< The access's width in bytes: the pointer's bias.
    SpectreGuard spectre = SpectreGuard::Enabled; ///< Whether the pointer is clamped.
    /// Whether its clamp is followed by csdb.
    SpeculationBarrier barrier = SpeculationBarrier::None;
    AddressUse address = AddressUse::Formed; ///< Whether the pointer is formed.
    /// An upper bound on a 32-bit memory's index (intermediate::knownBitsOf()): where index + offset + size
    /// stays below 2^32, checkMemory32() forms the end with one W add.
    uint64_t indexMaximum = std::numeric_limits<uint32_t>::max();
    /// A 32-bit memory's index zero-extended into a register of its own (a W move), which the selector
    /// shares among the checks of one index in a block, or the index itself where a W write defined it
    /// (the selector's isZeroExtendedI32()): where no W add forms the end, an X add of it and the encodable
    /// offset + size does, so that the reach needs no register of its own; an index-clamped check adds it to
    /// the base.
    std::optional<machine::VirtualRegister> widenedIndex {};
    /// What the clamp replaces (intermediate::memoryClampOf()): Index only for a 32-bit memory's check of
    /// offset 0 whose size the memory's declared minimum holds, which the caller vouches for
    /// (indexClampsOf()).
    intermediate::MemoryClamp clamp = intermediate::MemoryClamp::Pointer;
    /// MemoryClamp::Index's bound − size, which the selector shares among a block's checks of one bound and
    /// size; required with it.
    std::optional<machine::VirtualRegister> limit {};
};

/// Whether @p check takes MemoryClamp::Index's form in checkMemory32(): `cmp limit, wIndex, uxtw; b.lo trap`,
/// the index clamped by a W csel (zero under misspeculation, which reads the memory's own first bytes), then
/// base + it: a pointer of bias 0. Its clamp must be Index and its offset 0, so that no guest offset is added
/// past the clamp, and its pointer formed (no register-offset access folds it).
[[nodiscard]] constexpr bool indexClampsOf(intermediate::MemoryClamp clamp,
                                           uint64_t offset,
                                           AddressUse address) noexcept
{
    return clamp == intermediate::MemoryClamp::Index && offset == 0 && address == AddressUse::Formed;
}

/// Whether checkMemory32() would form @p check's end of a widened index: no W add of its index forms it, and
/// its offset + size encodes as an add immediate.
[[nodiscard]] bool takesAWidenedIndex(MemoryCheck const& check) noexcept;

/// checkMemory of a 32-bit memory: end = (offset + size, synthesized) + wIndex, uxtw, which never wraps, or,
/// where check.indexMaximum + offset + size stays below 2^32 and offset + size encodes as an add immediate,
/// `add wEnd, wIndex, #(offset + size)`, which cannot wrap either and zero-extends, or else, given a widened
/// index and an encodable offset + size, `add xEnd, xWidened, #(offset + size)`; `cmp end, bound; b.hi
/// trap`; then, when the pointer is formed, base + end, and under SpectreGuard::Enabled `csel …, xzr, ls;
/// csdb`. An index-clamped check (indexClampsOf()) compares the index with check.limit instead (bound − size,
/// which the memory's minimum keeps from wrapping) and clamps the index, not the pointer: base + uxtw(index),
/// of bias 0.
/// @return The pointer, of bias check.size (0 when index-clamped); none when its address is folded into its
///         user.
[[nodiscard]] std::optional<machine::VirtualRegister> checkMemory32(Writer const& writer,
                                                                    MemoryCheck const& check);

/// checkMemory of a 64-bit memory: end = index + (offset + size) by adds, a carry folded into all ones by
/// `csinv …, xzr, lo`, so that the one compare, trap and clamp of checkMemory32() cover the overflow too.
/// @return The pointer, of bias check.size; none when its address is folded into its user.
[[nodiscard]] std::optional<machine::VirtualRegister> checkMemory64(Writer const& writer,
                                                                    MemoryCheck const& check);

/// guardAddress: @p pointer + @p offset, and under SpectreGuard::Enabled 0 kept 0 (`cmp pointer, #0; csel
/// …, xzr, ne; csdb`); the bias is @p pointer's.
[[nodiscard]] machine::VirtualRegister guardAddress(Writer const& writer,
                                                    machine::VirtualRegister pointer,
                                                    uint64_t offset,
                                                    SpectreGuard spectre,
                                                    SpeculationBarrier barrier);

// Guard pages (BoundsMode::GuardPages, P7) bound a 32-bit memory by its reservation and guard rather than by
// a compare of the end: an access past the end faults in the guard, and the encoder records a fault site at
// it (machine::MemoryOperand::faultMode). Their addresses are not pointers but base + uxtw(index) + offset
// (IndexedAddress), which an access reads in one instruction where the offset is 0, [base, wIndex, uxtw],
// and through one add of the base and the index otherwise, the offset in the access's own immediate where it
// encodes. Under SpectreGuard::Enabled the index is clamped, not the address (P7's checkMemoryIndex): `csel
// wOwn, wIndex, wzr, hi; csdb`, so a misspeculated access reads base + offset, which the guard holds
// (runtime::StrategyRule::BeyondTheGuard); a dominated clampAddress reuses that clamped index.

/// A guard-page guard's address: base + uxtw(index) + offset, the index's low 32 bits alone read (an I32's
/// register is trusted for those only).
struct IndexedAddress
{
    machine::VirtualRegister base {};  ///< The memory's base.
    machine::VirtualRegister index {}; ///< The index, read through uxtw; clamped where the guard selects it.
    uint64_t offset = 0;               ///< The static offset, which the guard holds.
};

/// checkMemoryIndex of a 32-bit memory (runtime::BoundsStrategy::IndexOnly): `cmp bound, wIndex, uxtw;
/// b.ls trap`, then under SpectreGuard::Enabled the index clamped (`csel wOwn, wIndex, wzr, hi; csdb`). The
/// offset and size are not compared: they lie within the guard. @p check's size and address are unused.
/// @return The address, its index the clamped one under SpectreGuard::Enabled.
[[nodiscard]] IndexedAddress checkMemoryIndex32(Writer const& writer, MemoryCheck const& check);

/// clampAddress of a 32-bit memory: @p base + the dominating guard's index + @p offset, the index that
/// guard's select left (checkMemoryIndex32() or clampAddress32()), so no instruction of its own.
/// @param dominating The dominating guard's address.
/// @return The address.
[[nodiscard]] IndexedAddress clampAddress32(IndexedAddress const& dominating,
                                            machine::VirtualRegister base,
                                            uint64_t offset) noexcept;

/// unguardedAddress of a 32-bit memory (runtime::BoundsStrategy::Elided): @p base + uxtw(@p index) +
/// @p offset, checked nowhere.
[[nodiscard]] IndexedAddress unguardedAddress32(machine::VirtualRegister base,
                                                machine::VirtualRegister index,
                                                uint64_t offset) noexcept;

/// Which column of its LoadForm or StoreForm an access takes: how its instruction addresses memory.
enum class AccessForm : uint8_t
{
    Unscaled,       ///< ldur*, stur*: a signed 9-bit byte displacement.
    Scaled,         ///< ldr*, str* [address, #offset]: 12 unsigned bits in units of the access's size.
    RegisterOffset, ///< ldr*, str* [base, index]: no displacement.
};

/// The mnemonic of @p form's column @p column (a LoadForm or a StoreForm).
template <typename Form>
[[nodiscard]] constexpr Mnemonic mnemonicOf(Form const& form, AccessForm column) noexcept
{
    // In AccessForm's order.
    constexpr auto Columns = std::to_array({ &Form::unscaled, &Form::scaled, &Form::registerOffset });
    return form.*Columns[std::to_underlying(column)];
}

/// An access's memory operand and the form that reads it (indexedAccess()).
struct IndexedOperand
{
    machine::MemoryOperand operand;         ///< The address.
    AccessForm form = AccessForm::Unscaled; ///< The column that encodes it.
};

/// The memory operand an access of @p address reads and its form: [base, wIndex, uxtw] for an offset of 0,
/// else [sum, #offset] with sum = base + uxtw(index) (`add sum, base, wIndex, uxtw`), the offset folded
/// into the access where it encodes (unscaled up to 255 bytes, else scaled: a multiple of @p size within
/// 4095 of them), else added to the sum first. It may fault (FaultMode::MayFault) in @p memory, with the
/// countdown Writer::trapsStore() named.
/// @param memory The linear memory the access reads or writes.
/// @param size The bytes it reads or writes: the scaled form's unit.
/// @return The operand and its form.
[[nodiscard]] IndexedOperand indexedAccess(Writer const& writer,
                                           IndexedAddress const& address,
                                           uint32_t memory,
                                           uint8_t size);

/// inBoundsAddress: @p base + @p offset, a pointer of bias 0 (no index the guest chose reaches it): @p base
/// itself for an offset of 0, which an access then takes as [Xn] with no copy.
[[nodiscard]] machine::VirtualRegister inBoundsAddress(Writer const& writer,
                                                       machine::VirtualRegister base,
                                                       uint64_t offset);

/// @p value + @p constant into a new register: one add immediate where it encodes, else the constant
/// synthesized and added.
[[nodiscard]] machine::VirtualRegister addConstant(Writer const& writer,
                                                   machine::VirtualRegister value,
                                                   uint64_t constant);

/// One load form: a load of @p size bytes into a value of @p type, extended as @p extension says.
struct LoadForm
{
    intermediate::Type type;           ///< The loaded value's type.
    uint8_t size;                      ///< The bytes read.
    intermediate::Extension extension; ///< How a narrower access widens (Zero for a full-width one).
    Mnemonic unscaled;                 ///< ldur*: [pointer, #−bias].
    Mnemonic scaled;                   ///< ldr* [address, #offset], the offset in units of size.
    Mnemonic registerOffset;           ///< ldr* [base, index]: an unclamped access at offset 0.
};

/// Every load a Load's immediates name: each type's widths and extensions, a full-width access under both
/// extensions (it has nothing to extend).
inline constexpr auto LoadFormTable = std::to_array<LoadForm>({
    { intermediate::Type::I32,
      1,
      intermediate::Extension::Zero,
      Mnemonic::LdurB,
      Mnemonic::LdrB,
      Mnemonic::LdrBRegister },
    { intermediate::Type::I32,
      1,
      intermediate::Extension::Sign,
      Mnemonic::LdursbW,
      Mnemonic::LdrsbW,
      Mnemonic::LdrsbWRegister },
    { intermediate::Type::I32,
      2,
      intermediate::Extension::Zero,
      Mnemonic::LdurH,
      Mnemonic::LdrH,
      Mnemonic::LdrHRegister },
    { intermediate::Type::I32,
      2,
      intermediate::Extension::Sign,
      Mnemonic::LdurshW,
      Mnemonic::LdrshW,
      Mnemonic::LdrshWRegister },
    { intermediate::Type::I32,
      4,
      intermediate::Extension::Zero,
      Mnemonic::LdurW,
      Mnemonic::LdrW,
      Mnemonic::LdrWRegister },
    { intermediate::Type::I32,
      4,
      intermediate::Extension::Sign,
      Mnemonic::LdurW,
      Mnemonic::LdrW,
      Mnemonic::LdrWRegister },
    { intermediate::Type::I64,
      1,
      intermediate::Extension::Zero,
      Mnemonic::LdurB,
      Mnemonic::LdrB,
      Mnemonic::LdrBRegister },
    { intermediate::Type::I64,
      1,
      intermediate::Extension::Sign,
      Mnemonic::LdursbX,
      Mnemonic::LdrsbX,
      Mnemonic::LdrsbXRegister },
    { intermediate::Type::I64,
      2,
      intermediate::Extension::Zero,
      Mnemonic::LdurH,
      Mnemonic::LdrH,
      Mnemonic::LdrHRegister },
    { intermediate::Type::I64,
      2,
      intermediate::Extension::Sign,
      Mnemonic::LdurshX,
      Mnemonic::LdrshX,
      Mnemonic::LdrshXRegister },
    { intermediate::Type::I64,
      4,
      intermediate::Extension::Zero,
      Mnemonic::LdurW,
      Mnemonic::LdrW,
      Mnemonic::LdrWRegister },
    { intermediate::Type::I64,
      4,
      intermediate::Extension::Sign,
      Mnemonic::Ldursw,
      Mnemonic::Ldrsw,
      Mnemonic::LdrswRegister },
    { intermediate::Type::I64,
      8,
      intermediate::Extension::Zero,
      Mnemonic::LdurX,
      Mnemonic::LdrX,
      Mnemonic::LdrXRegister },
    { intermediate::Type::I64,
      8,
      intermediate::Extension::Sign,
      Mnemonic::LdurX,
      Mnemonic::LdrX,
      Mnemonic::LdrXRegister },
    { intermediate::Type::F32,
      4,
      intermediate::Extension::Zero,
      Mnemonic::LdurS,
      Mnemonic::LdrS,
      Mnemonic::LdrSRegister },
    { intermediate::Type::F64,
      8,
      intermediate::Extension::Zero,
      Mnemonic::LdurD,
      Mnemonic::LdrD,
      Mnemonic::LdrDRegister },
});

/// One store form: a store of @p size bytes of a value of @p type.
struct StoreForm
{
    intermediate::Type type; ///< The stored value's type.
    uint8_t size;            ///< The bytes written: its own width, or an integer's narrower low bytes.
    Mnemonic unscaled;       ///< stur*: [pointer, #−bias].
    Mnemonic scaled;         ///< str* [address, #offset], the offset in units of size.
    Mnemonic registerOffset; ///< str* [base, index]: an unclamped access at offset 0.
};

/// Every store a Store names.
inline constexpr auto StoreFormTable = std::to_array<StoreForm>({
    { intermediate::Type::I32, 1, Mnemonic::SturB, Mnemonic::StrB, Mnemonic::StrBRegister },
    { intermediate::Type::I32, 2, Mnemonic::SturH, Mnemonic::StrH, Mnemonic::StrHRegister },
    { intermediate::Type::I32, 4, Mnemonic::SturW, Mnemonic::StrW, Mnemonic::StrWRegister },
    { intermediate::Type::I64, 1, Mnemonic::SturB, Mnemonic::StrB, Mnemonic::StrBRegister },
    { intermediate::Type::I64, 2, Mnemonic::SturH, Mnemonic::StrH, Mnemonic::StrHRegister },
    { intermediate::Type::I64, 4, Mnemonic::SturW, Mnemonic::StrW, Mnemonic::StrWRegister },
    { intermediate::Type::I64, 8, Mnemonic::SturX, Mnemonic::StrX, Mnemonic::StrXRegister },
    { intermediate::Type::F32, 4, Mnemonic::SturS, Mnemonic::StrS, Mnemonic::StrSRegister },
    { intermediate::Type::F64, 8, Mnemonic::SturD, Mnemonic::StrD, Mnemonic::StrDRegister },
    { intermediate::Type::V128, 16, Mnemonic::SturQ, Mnemonic::StrQ, Mnemonic::StrQRegister },
});

/// The load form of a @p size byte access into @p type, extended by @p extension (Require: one exists).
[[nodiscard]] LoadForm const& loadFormOf(intermediate::Type type,
                                         uint8_t size,
                                         intermediate::Extension extension) noexcept;

/// The store form of a @p size byte access of a @p type value (Require: one exists).
[[nodiscard]] StoreForm const& storeFormOf(intermediate::Type type, uint8_t size) noexcept;

/// The field of @p bytes (1, 2, 4 or 8) at @p offset in the record @p record points at, zero-extended: the
/// scaled unsigned offset where it reaches, else the offset synthesized and the register-offset form, so that
/// a field of any index (a table's view, a global's cell, a function's address) is reached.
[[nodiscard]] machine::VirtualRegister loadField(Writer const& writer,
                                                 machine::VirtualRegister record,
                                                 uint64_t offset,
                                                 std::size_t bytes);

/// What a guard knows of an I32 index's upper half: nothing, so that it zero-extends the index by a W move
/// first, or that it is 0, its definition having written a W register (the selector's isZeroExtendedI32()),
/// so that it reads the register as it is.
enum class IndexHighHalf : uint8_t
{
    Unknown, ///< An argument's, say: AAPCS64 leaves it unspecified.
    Zero,    ///< A W register's write zeroed it.
};

/// One checkTable's operands: the index and the table's view, loaded.
struct TableCheck
{
    machine::VirtualRegister index {};                      ///< The index.
    intermediate::Type indexType = intermediate::Type::I32; ///< I32 for a 32-bit table, I64 for a 64-bit one.
    IndexHighHalf indexHighHalf = IndexHighHalf::Unknown;   ///< An I32 index's upper half.
    machine::VirtualRegister data {};                       ///< TableView::data.
    machine::VirtualRegister size {};                       ///< TableView::size.
    runtime::TrapCode code =
        runtime::TrapCode::Unreachable; ///< The trap: UndefinedElement names the index as its subject.
    SpectreGuard spectre = SpectreGuard::Enabled;          ///< Whether the pointer is clamped.
    SpeculationBarrier barrier = SpeculationBarrier::None; ///< Whether its clamp is followed by csdb.
};

/// checkTable: an I32 index zero-extended by a W move unless its upper half is 0, `cmp index, size; b.hs
/// trap`, the element's address data + index << log2(sizeof(RefSlot)), and under SpectreGuard::Enabled `csel
/// …, xzr, lo; csdb`. Its fields are then read at their RefSlot offsets, within the slot or the first bytes
/// past 0.
[[nodiscard]] machine::VirtualRegister checkTable(Writer const& writer, TableCheck const& check);

/// One loadTableRow's operands.
struct TableRowLoad
{
    machine::VirtualRegister slot {};  ///< The slot: checkTable's guarded address.
    machine::VirtualRegister index {}; ///< The slot's index, which the trap names.
    int64_t rowOffset = 0;             ///< Where the slot's row lies (runtime::RefSlotLayout::rowOffset).
    runtime::TrapCode code =
        runtime::TrapCode::Unreachable; ///< The trap of a null row: UninitializedElement.
};

/// loadTableRow: the dispatch row a table slot holds, in one load (ldur x), then `cbz row` to a trap
/// naming the index where it is null. Nothing selects the row, under either SpeculationBarrier: the store
/// formed it within its rows where it made the slot (runtime::Store::slotOf(), storeRef's clamp and its
/// csdb), and the slot's pointer is checkTable's, 0 under SpectreGuard::Enabled ahead of a mispredicted
/// check. A misspeculated null row reaches only the first page.
[[nodiscard]] machine::VirtualRegister loadTableRow(Writer const& writer, TableRowLoad const& load);

/// One checkFunctionReference's operands.
/// Whether a function reference's check tests it for null.
enum class ReferenceNullness : uint8_t
{
    Unknown,      ///< It may be null: tested, a null one trapping.
    KnownNonNull, ///< A test or a trap that dominates the check ruled null out: not tested again.
};

struct FunctionReferenceCheck
{
    machine::VirtualRegister reference {};                   ///< The Ref's word, null or not.
    ReferenceNullness nullness = ReferenceNullness::Unknown; ///< Whether it may be null.
    machine::VirtualRegister rows {};                        ///< The store's dispatch rows.
    /// Their capacity (ExecutionState::dispatchCapacity), which SpectreGuard::Enabled compares against;
    /// unread under SpectreGuard::Disabled.
    machine::VirtualRegister capacity {};
    runtime::TrapCode code = runtime::TrapCode::Unreachable; ///< The trap of a null reference.
    SpectreGuard spectre = SpectreGuard::Enabled;            ///< Whether the row is clamped.
    SpeculationBarrier barrier = SpeculationBarrier::None;   ///< Whether its clamp is followed by csdb.
};

/// checkFunctionReference: a null reference's kind byte traps (`tst …, #0xff; b.eq trap`) unless it is
/// ReferenceNullness::KnownNonNull, then the row of
/// the reference's address (word >> 32), rows + address × 24 (P5b Decision D8). The address is never compared
/// to trap, as the store issued it; under SpectreGuard::Enabled it is compared against the rows' capacity,
/// and at or past it `csel …, xzr, lo` (then csdb under SpeculationBarrier::AfterClamp) replaces the row's
/// address by 0.
[[nodiscard]] machine::VirtualRegister checkFunctionReference(Writer const& writer,
                                                              FunctionReferenceCheck const& check);

/// The dispatch row of function address @p address (a valid one, zero-extended) in @p rows: rows + address ×
/// sizeof(FunctionDispatch), as `add row, rows, a, lsl #5`. What checkFunctionReference
/// and an import's call reach.
[[nodiscard]] machine::VirtualRegister dispatchRowOf(Writer const& writer,
                                                     machine::VirtualRegister rows,
                                                     machine::VirtualRegister address);

/// Where a table slot's fields lie (runtime::RefSlot): the immediates of loadTableElement and
/// storeTableElement.
struct RefSlotOffsets
{
    int64_t word = 0; ///< The reference's word.
    int64_t row = 0;  ///< Its function's dispatch row.
};

/// loadTableElement: a table slot's word at @p pointer in one load (ldur x): the Ref's word as it is.
[[nodiscard]] machine::VirtualRegister loadRef(Writer const& writer,
                                               machine::VirtualRegister pointer,
                                               RefSlotOffsets const& offsets);

/// One storeTableElement's operands.
struct RefStore
{
    machine::VirtualRegister pointer {}; ///< The slot, checkTable's guarded address.
    machine::VirtualRegister word {};    ///< The Ref's word.
    machine::VirtualRegister rows {};    ///< The store's dispatch rows (ExecutionState::dispatchRows).
    /// Their capacity (ExecutionState::dispatchCapacity), which SpectreGuard::Enabled compares against;
    /// unread under SpectreGuard::Disabled.
    machine::VirtualRegister capacity {};
    RefSlotOffsets offsets {};                             ///< Where the slot's fields lie.
    SpectreGuard spectre = SpectreGuard::Enabled;          ///< Whether the row is clamped.
    SpeculationBarrier barrier = SpeculationBarrier::None; ///< Whether its clamp is followed by csdb.
};

/// The row a table slot holding the word has, as the store makes it (runtime::Store::slotOf()):
/// checkFunctionReference's row of the word's address, clamped as it clamps it (`csel …, xzr, lo`, then
/// csdb under SpeculationBarrier::AfterClamp), replaced by 0 (`uxtb`, `cmp #Func`, `csel …, xzr, eq`, then
/// csdb under SpectreGuard::Enabled and AfterClamp, as every select of the zero register takes) unless the
/// word's kind is a function's. The address comes from a register a guest chose, so the row, which a
/// later call_indirect jumps through, is formed only within the rows. RefStore's pointer and offsets are
/// unread.
/// @param writer Where the instructions go.
/// @param store The word, the rows, their capacity and the modes.
/// @return The row, or 0.
[[nodiscard]] machine::VirtualRegister slotRowOf(Writer const& writer, RefStore const& store);

/// storeTableElement: the word written in one store (stur x), then the slot's row (slotRowOf()).
void storeRef(Writer const& writer, RefStore const& store);

// --- Garbage collection (P20b Task 24; LoweringAggregates.cpp)
// ---------------------------------------------------------------------------------------------------
//
// Task 23's x86-64 sequences on P6's forms. An object's offset is its Ref word's address (lsr #32), and every
// access of it is [base + uxtw(offset), #field]: one add extended, the field's displacement folded into the
// access where it encodes. Each is checked against the active half's bound first (D12); an array's element
// address is formed from its index clamped by csel of the zero register, then csdb under
// SpeculationBarrier::AfterClamp, as checkTable's pointer is.

/// The GC heap as one heapBase loads it (runtime::GcHeapView, through ExecutionState::gcHeap): its base, and
/// the active half's start and bound its accesses are checked against (D12). Every field is read again at
/// every heapBase, which translation emits anew after every collection site.
struct HeapRegisters
{
    machine::VirtualRegister view {}; ///< The view's address.
    /// The active half's first byte less its first offset: heapBase's value.
    machine::VirtualRegister base {};
    machine::VirtualRegister start {}; ///< The active half's first offset, zero-extended.
    machine::VirtualRegister bound {}; ///< The active half's region size.
};

/// Loads the GC heap's view: four loads, the view's address (through x28) first.
/// @param writer Where the instructions go.
/// @return Its registers.
[[nodiscard]] HeapRegisters loadHeap(Writer const& writer);

/// The heap offset of the object @p reference names: its Ref word's address (D2), by lsr #32.
/// @param writer Where the instructions go.
/// @param reference The Ref's word.
/// @return The offset, zero-extended.
[[nodiscard]] machine::VirtualRegister objectOffsetOf(Writer const& writer,
                                                      machine::VirtualRegister reference);

/// The heap offset of the object @p reference names, checked against the heap's bound (D12): a trap
/// (HeapCorrupted, which valid code never meets) unless offset - start + @p reach <= bound, the subtraction a
/// W one, so that an offset below the active half fails too.
/// @param writer Where the instructions go.
/// @param heap The heap's registers.
/// @param reference The Ref's word.
/// @param reach The bytes past the object's start the access reaches: a field's offset and size.
/// @return The offset, zero-extended.
[[nodiscard]] machine::VirtualRegister checkedObjectOffset(Writer const& writer,
                                                           HeapRegisters const& heap,
                                                           machine::VirtualRegister reference,
                                                           uint64_t reach);

/// An object's offset checked against the heap's bound (D12), as checkObject() left it: what a later access
/// of the same object under the same heapBase reuses rather than checking again (P20b).
struct CheckedObject
{
    machine::VirtualRegister offset {};   ///< The object's offset, zero-extended (objectOffsetOf()).
    machine::VirtualRegister relative {}; ///< The offset less the active half's start, zero-extended.
    uint64_t reach = 0;                   ///< The bytes past the object's start checked so far.
    /// The object's first byte off heapBase (objectPointer()), once a struct access formed it.
    std::optional<machine::VirtualRegister> pointer;
    /// An array's length, once an access loaded it (checkedArrayLength()): an array's length never changes.
    std::optional<machine::VirtualRegister> length;
};

/// The heap offset of the object @p reference names, checked as checkedObjectOffset() checks it, with the
/// registers a later access reuses.
/// @param writer Where the instructions go.
/// @param heap The heap's registers.
/// @param reference The Ref's word.
/// @param reach The bytes past the object's start the access reaches: a field's offset and size.
/// @return The offset, its half-relative form and the reach checked.
[[nodiscard]] CheckedObject checkObject(Writer const& writer,
                                        HeapRegisters const& heap,
                                        machine::VirtualRegister reference,
                                        uint64_t reach);

/// Checks @p object, checked before for its reach, for @p reach as well, where that reaches further: a
/// trap (HeapCorrupted) unless its half-relative offset + @p reach <= bound.
/// @param writer Where the instructions go.
/// @param heap The heap's registers, those @p object was checked against.
/// @param object The object, its reach raised to @p reach where that is further.
/// @param reach The bytes past the object's start the access reaches.
void extendObjectReach(Writer const& writer,
                       HeapRegisters const& heap,
                       CheckedObject& object,
                       uint64_t reach);

/// @p base + uxtw(@p offset): `add x, base, w, uxtw`, an object's first byte off heapBase (or an element's
/// off checkArrayIndex's address).
/// @param writer Where the instructions go.
/// @param base heapBase, or an element's address.
/// @param offset An object's offset.
/// @return The pointer.
[[nodiscard]] machine::VirtualRegister objectPointer(Writer const& writer,
                                                     machine::VirtualRegister base,
                                                     machine::VirtualRegister offset);

/// A field access's memory operand and the column of its LoadForm or StoreForm that encodes it.
struct FieldOperand
{
    machine::MachineOperand operand {};     ///< [pointer, #displacement].
    AccessForm form = AccessForm::Unscaled; ///< Unscaled or Scaled.
};

/// The operand of an access of @p size bytes at @p pointer + @p displacement: unscaled up to 255 bytes, else
/// scaled where it is a multiple of the size within 4095 of them, else the displacement added first.
/// @param writer Where the instructions go.
/// @param pointer objectPointer()'s.
/// @param displacement The field's offset in its object.
/// @param size The access's bytes: 1, 2, 4, 8 or 16.
/// @return The operand and its form.
[[nodiscard]] FieldOperand fieldOperand(Writer const& writer,
                                        machine::VirtualRegister pointer,
                                        uint64_t displacement,
                                        uint8_t size);

/// An array's length (arrayLength): its header checked against the heap's bound (extendObjectReach() of
/// @p array to the header), then its u32 length, loaded once per checked array (CheckedObject::length).
/// @param writer Where the instructions go.
/// @param heap The heap's registers.
/// @param array The array, as checkObject() checked it for any reach; its reach covers the header after.
/// @return The length, an I32.
[[nodiscard]] machine::VirtualRegister checkedArrayLength(Writer const& writer,
                                                          HeapRegisters const& heap,
                                                          CheckedObject& array);

/// checkArrayIndex's operands.
struct ArrayIndexCheck
{
    HeapRegisters heap {};             ///< The heap's registers.
    CheckedObject const* array {};     ///< The array, its header checked and its length loaded.
    machine::VirtualRegister index {}; ///< The index, an I32 (its register's upper half unknown).
    uint64_t elementBytes = 0;         ///< An element's size: 1, 2, 4, 8 or 16.
    runtime::TrapCode code {};         ///< The trap of an index at or past the length.
    SpectreGuard spectre {};           ///< Whether the index is clamped to 0 under misspeculation.
    SpeculationBarrier barrier {};     ///< Whether its clamp is followed by csdb.
};

/// checkArrayIndex: the index checked against the length of the array, whose header was checked against the
/// heap's bound (checkedArrayLength()), the index against its length
/// (`cmp wIndex, wLength; b.hs trap`, check.code), then under SpectreGuard::Enabled `csel wIndex', wIndex,
/// wzr, lo` (and csdb under SpeculationBarrier::AfterClamp), else the index zero-extended by a W move; the
/// element's end against the heap's bound (D12); and the element's address formed from that index.
/// @param writer Where the instructions go.
/// @param check The check.
/// @return heapBase + index << log2(elementBytes): the address the element's loadField and storeField take.
[[nodiscard]] machine::VirtualRegister checkArrayIndex(Writer const& writer, ArrayIndexCheck const& check);

/// copyArrayInline's operands (P20b).
struct ArrayCopyCheck
{
    HeapRegisters heap {};                         ///< The heap's registers.
    CheckedObject const* destination {};           ///< The destination array, its length loaded.
    CheckedObject const* source {};                ///< The source array, its length loaded.
    machine::VirtualRegister destinationOffset {}; ///< The destination's first element, an I32.
    machine::VirtualRegister sourceOffset {};      ///< The source's first element, an I32.
    machine::VirtualRegister count {};             ///< The elements copied, an I32.
    uint64_t elementBytes = 0;                     ///< An element's size: 1, 2, 4, 8 or 16.
};

/// What copyArrayInline's checks leave for its copy.
struct ArrayCopyPlan
{
    machine::VirtualRegister copied {};      ///< 1 where the checks passed and the step was charged, else 0.
    machine::VirtualRegister destination {}; ///< The heap offset of the destination's first byte copied.
    machine::VirtualRegister source {};      ///< The heap offset of the source's first byte copied.
    machine::VirtualRegister bytes {};       ///< The bytes copied: 0 where the checks failed.
};

/// copyArrayInline's checks, without a branch: each array whole against the heap's bound (D12, a trap), then
/// both ranges within their lengths, 1 to one granule of elements, a step in the stored countdown and no
/// interrupt flagged; where all hold, the step is charged to the stored countdown. The bytes are 0 where they
/// do not, so that the copy the caller then calls copies nothing.
/// @param writer Where the instructions go.
/// @param check The copy.
/// @return Its outcome and its copy's operands.
[[nodiscard]] ArrayCopyPlan checkArrayCopy(Writer const& writer, ArrayCopyCheck const& check);

/// What a defined-type cast reads its referent's TypeId from (D11).
enum class CastReferent : uint8_t
{
    Object,   ///< A struct or an array: its header's TypeId.
    Function, ///< A function: its dispatch row's TypeId.
};

/// A cast to a defined type: testCast of a concrete heap.
struct DefinedCast
{
    HeapRegisters heap {};                            ///< The heap's registers.
    machine::VirtualRegister reference {};            ///< The Ref's word.
    machine::VirtualRegister target {};               ///< The target type's TypeId.
    uint32_t depth = 0;                               ///< The target type's depth: its declared supertypes.
    CastReferent referent = CastReferent::Object;     ///< What the referent's TypeId lies in.
    binary::Nullable nullable = binary::Nullable::No; ///< Whether a null passes.
    machine::VirtualRegister rows {};     ///< The store's dispatch rows, for CastReferent::Function.
    machine::VirtualRegister capacity {}; ///< Their capacity, read under SpectreGuard::Enabled alone.
    SpectreGuard spectre {};              ///< Whether a function's row is clamped.
    SpeculationBarrier barrier {};        ///< Whether that clamp is followed by csdb.
};

/// testCast of an abstract heap: 1 where the reference's kind is one of @p kinds (bit k for RefKind k, bit 0
/// a null's), else 0: the mask shifted right by the kind (lsrv), and #1.
/// @param writer Where the instructions go.
/// @param reference The Ref's word.
/// @param kinds The kinds that pass.
/// @return 1 or 0, an I32.
[[nodiscard]] machine::VirtualRegister testKinds(Writer const& writer,
                                                 machine::VirtualRegister reference,
                                                 uint32_t kinds);

/// testCast of a defined type, without a branch: the referent's TypeId is read where its kind keeps it (a
/// header, or a dispatch row), from the view's zero word for any other kind (csel), and passes where the
/// target is in its supertype display at the target's depth (D11), the display's index 0 where the display
/// is shallower, so that it is never read past its end; a null passes where @p cast.nullable says.
/// @param writer Where the instructions go.
/// @param cast The cast.
/// @return 1 or 0, an I32.
[[nodiscard]] machine::VirtualRegister testDefinedCast(Writer const& writer, DefinedCast const& cast);

/// reserveObject (P20b): the inline fast path of an allocation of @p reservation's bytes, without a branch.
/// Where the view's bump pointer plus the bytes stays within its limit, the step countdown the execution
/// state holds is at least the allocation's steps, and the interrupt flag is clear, it stores the bump
/// pointer advanced and the countdown less the steps (csel of the old values elsewhere, so that both are
/// stored either way) and is the new object's Ref word; elsewhere a null's word, 0.
/// @param writer Where the instructions go.
/// @param reservation The object's bytes, steps and word bits.
/// @return The Ref word, or 0.
[[nodiscard]] machine::VirtualRegister reserveObject(Writer const& writer,
                                                     ObjectReservation const& reservation);

/// reserveArray (P20b): reserveObject's fast path for an array of a length the guest computes, its bytes in
/// @p bytes and its steps worked out from them, ⌈bytes / runtime::AllocationStepBytes⌉ (D5), as the runtime's
/// poll at PollSite::Allocation charges them.
/// @param writer Where the instructions go.
/// @param bytes The array's bytes, an i64 translation keeps from wrapping.
/// @param kindBits The Ref word's kind and view (ObjectReservation::kindBits).
/// @return The Ref word, or 0.
[[nodiscard]] machine::VirtualRegister reserveArray(Writer const& writer,
                                                    machine::VirtualRegister bytes,
                                                    uint64_t kindBits);

/// ref.eq: 1 where both words are equal but for their views' bytes (D2), else 0: eor, then tst of every
/// other bit.
[[nodiscard]] machine::VirtualRegister referencesEqual(Writer const& writer,
                                                       machine::VirtualRegister lhs,
                                                       machine::VirtualRegister rhs);

/// ref.i31: the Ref word of an i31 whose payload is @p value's low 31 bits (ubfiz), viewed by any (D2).
[[nodiscard]] machine::VirtualRegister boxI31(Writer const& writer, machine::VirtualRegister value);

/// i31.get_s or i31.get_u (@p extension): the payload of the i31 @p reference, sign-extended from bit 30
/// (sbfx of the W register) or not, an I32.
[[nodiscard]] machine::VirtualRegister unboxI31(Writer const& writer,
                                                machine::VirtualRegister reference,
                                                intermediate::Extension extension);

/// convertView: @p reference with its view's byte @p top, or @p bottom for a null (D2).
[[nodiscard]] machine::VirtualRegister convertView(Writer const& writer,
                                                   machine::VirtualRegister reference,
                                                   binary::AbstractHeapType top,
                                                   binary::AbstractHeapType bottom);

// --- Atomics (P21 Task 17)
// ---------------------------------------------------------------------------------------------------
//
// The threads proposal's accesses of a shared memory, sequentially consistent by the C++11 mapping (P21 D3):
// ldar and stlr for a load and a store, dmb ish for a fence, and a read-modify-write or compare-exchange by
// FEAT_LSE's acquire-release forms where the target has CpuFeature::Lse (ldaddal, ldclral of the inverted
// operand for and, ldsetal, ldeoral, swpal, casal; ldaddal of the negated operand for sub), else by an LL/SC
// loop of ldaxr and stlxr. Each LL/SC loop is one pseudo-instruction (Pseudo::ExclusiveReadModifyWrite,
// Pseudo::ExclusiveCompareExchange) that expandExclusiveLoop() expands after register allocation, with the
// scratch pair x16 and w17 for its own values, so that no spill, reload or move ever falls between ldaxr and
// stlxr, where it could clear the exclusive monitor and the loop never succeed; verifyExclusivePairs() checks
// the emitted code for exactly that. Every form addresses [Xn] alone: the access's start, its pointer less
// its bias (Lowering.hpp's memory section). A narrow form zero-extends what it reads and stores the low bytes
// of its operand; a narrow LL/SC compare-exchange compares the expected value wrapped to its width (uxtb,
// uxth), as casalb and casalh do by themselves (P21 Review Focus 4).

/// The atomic forms of one access width.
struct AtomicWidthForms
{
    uint8_t bytes;            ///< The width: 1, 2, 4 or 8.
    OperandWidth registers;   ///< The width of the registers it reads and writes: W up to 4 bytes.
    Mnemonic acquireLoad;     ///< ldar.
    Mnemonic releaseStore;    ///< stlr.
    Mnemonic exclusiveLoad;   ///< ldaxr.
    Mnemonic exclusiveStore;  ///< stlxr.
    Mnemonic compareAndSwap;  ///< casal.
    uint8_t zeroExtendTopBit; ///< The top bit a narrow compare keeps (uxtb's 7, uxth's 15); 0 for none.
};

/// Every access width's atomic forms, by log2 of the width.
inline constexpr auto AtomicWidthTable = std::to_array<AtomicWidthForms>({
    { .bytes = 1,
      .registers = OperandWidth::W32,
      .acquireLoad = Mnemonic::LdarB,
      .releaseStore = Mnemonic::StlrB,
      .exclusiveLoad = Mnemonic::LdaxrB,
      .exclusiveStore = Mnemonic::StlxrB,
      .compareAndSwap = Mnemonic::CasalB,
      .zeroExtendTopBit = 7 },
    { .bytes = 2,
      .registers = OperandWidth::W32,
      .acquireLoad = Mnemonic::LdarH,
      .releaseStore = Mnemonic::StlrH,
      .exclusiveLoad = Mnemonic::LdaxrH,
      .exclusiveStore = Mnemonic::StlxrH,
      .compareAndSwap = Mnemonic::CasalH,
      .zeroExtendTopBit = 15 },
    { .bytes = 4,
      .registers = OperandWidth::W32,
      .acquireLoad = Mnemonic::LdarW,
      .releaseStore = Mnemonic::StlrW,
      .exclusiveLoad = Mnemonic::LdaxrW,
      .exclusiveStore = Mnemonic::StlxrW,
      .compareAndSwap = Mnemonic::CasalW,
      .zeroExtendTopBit = 0 },
    { .bytes = 8,
      .registers = OperandWidth::X64,
      .acquireLoad = Mnemonic::LdarX,
      .releaseStore = Mnemonic::StlrX,
      .exclusiveLoad = Mnemonic::LdaxrX,
      .exclusiveStore = Mnemonic::StlxrX,
      .compareAndSwap = Mnemonic::CasalX,
      .zeroExtendTopBit = 0 },
});

/// The forms of an access of @p bytes (Require: 1, 2, 4 or 8).
[[nodiscard]] AtomicWidthForms const& atomicWidthForms(uint64_t bytes) noexcept;

/// One atomic read-modify-write's forms: FEAT_LSE's per width, and the LL/SC loop's operation.
struct AtomicOperationForms
{
    binary::AtomicOperation operation; ///< The operation.
    std::array<Mnemonic, 4> lse;       ///< FEAT_LSE's form, by log2 of the width.
    /// The forms, W and X, that make what the FEAT_LSE form is given from the operand, applied to the zero
    /// register and it: sub's negation (ldaddal of −v, sub from zr), and's complement (ldclral of ~v, orn of
    /// zr); none where it is given the operand as is.
    std::optional<std::array<Mnemonic, 2>> lseTransform;
    std::optional<Mnemonic> exclusiveW; ///< The LL/SC loop's operation at W width; none for exchange.
    std::optional<Mnemonic> exclusiveX; ///< The same at X width.
};

/// Every atomic read-modify-write's forms (binary::AtomicOperation's Add … Exchange).
inline constexpr auto AtomicOperationTable = std::to_array<AtomicOperationForms>({
    { .operation = binary::AtomicOperation::Add,
      .lse = { Mnemonic::LdaddalB, Mnemonic::LdaddalH, Mnemonic::LdaddalW, Mnemonic::LdaddalX },
      .lseTransform = std::nullopt,
      .exclusiveW = Mnemonic::AddW,
      .exclusiveX = Mnemonic::AddX },
    { .operation = binary::AtomicOperation::Sub,
      .lse = { Mnemonic::LdaddalB, Mnemonic::LdaddalH, Mnemonic::LdaddalW, Mnemonic::LdaddalX },
      .lseTransform = std::array { Mnemonic::SubW, Mnemonic::SubX },
      .exclusiveW = Mnemonic::SubW,
      .exclusiveX = Mnemonic::SubX },
    { .operation = binary::AtomicOperation::And,
      .lse = { Mnemonic::LdclralB, Mnemonic::LdclralH, Mnemonic::LdclralW, Mnemonic::LdclralX },
      .lseTransform = std::array { Mnemonic::OrnW, Mnemonic::OrnX },
      .exclusiveW = Mnemonic::AndW,
      .exclusiveX = Mnemonic::AndX },
    { .operation = binary::AtomicOperation::Or,
      .lse = { Mnemonic::LdsetalB, Mnemonic::LdsetalH, Mnemonic::LdsetalW, Mnemonic::LdsetalX },
      .lseTransform = std::nullopt,
      .exclusiveW = Mnemonic::OrrW,
      .exclusiveX = Mnemonic::OrrX },
    { .operation = binary::AtomicOperation::Xor,
      .lse = { Mnemonic::LdeoralB, Mnemonic::LdeoralH, Mnemonic::LdeoralW, Mnemonic::LdeoralX },
      .lseTransform = std::nullopt,
      .exclusiveW = Mnemonic::EorW,
      .exclusiveX = Mnemonic::EorX },
    { .operation = binary::AtomicOperation::Exchange,
      .lse = { Mnemonic::SwpalB, Mnemonic::SwpalH, Mnemonic::SwpalW, Mnemonic::SwpalX },
      .lseTransform = std::nullopt,
      .exclusiveW = std::nullopt,
      .exclusiveX = std::nullopt },
});

/// The forms of read-modify-write @p operation (Require: Add … Exchange).
[[nodiscard]] AtomicOperationForms const& atomicOperationForms(binary::AtomicOperation operation) noexcept;

/// One atomic access, as its selection gives it.
struct AtomicAccess
{
    machine::VirtualRegister address {}; ///< Its start: [Xn].
    uint64_t bytes = 0;                  ///< Its width: 1, 2, 4 or 8.
    /// Whether it may fault in the guard pages or past a shared memory's committed length: MayFault where a
    /// guard-page guard left its address, so that each instruction reaching it records a fault site.
    FaultMode faultMode = FaultMode::CannotFault;
    uint32_t memory = 0; ///< The memory it accesses: what a fault site names.
};

/// The trap UnalignedAtomic unless @p index + @p offset is a multiple of @p span (a power of two): its low
/// bits tested (tst), the offset's added first where they are not 0. Nothing for a span of 1.
void checkAlignment(Writer const& writer, machine::VirtualRegister index, uint64_t offset, uint64_t span);

/// @p result read from @p access by ldar, zero-extended.
void atomicLoad(Writer const& writer, AtomicAccess const& access, machine::VirtualRegister result);

/// @p value's low bytes written to @p access by stlr.
void atomicStore(Writer const& writer, AtomicAccess const& access, machine::VirtualRegister value);

/// @p operation of @p value on @p access, @p result what it held: FEAT_LSE's form or the LL/SC loop's
/// pseudo-instruction, as @p instructions says.
void atomicReadModifyWrite(Writer const& writer,
                           AtomicAccess const& access,
                           binary::AtomicOperation operation,
                           AtomicInstructions instructions,
                           machine::VirtualRegister value,
                           machine::VirtualRegister result);

/// @p replacement written to @p access where it holds @p expected (wrapped to the width), @p result what it
/// held: casal or the LL/SC loop's pseudo-instruction, as @p instructions says.
void atomicCompareExchange(Writer const& writer,
                           AtomicAccess const& access,
                           AtomicInstructions instructions,
                           machine::VirtualRegister expected,
                           machine::VirtualRegister replacement,
                           machine::VirtualRegister result);

/// Where verifyExclusivePairs() found an exclusive pair broken.
struct ExclusivePairFailure
{
    uint64_t offset = 0; ///< The offending instruction's, from the code's start.
};

/// Checks that every exclusive pair in @p code holds only its LL/SC loop's own instructions: between an ldaxr
/// and the stlxr that closes it only the register operations, the compare and the conditional branch the
/// loops are made of, and the compare-exchange's mismatch exit, clrex followed at once by a b out of the pair
/// (landing before its ldaxr or beyond its stlxr; no load, store, call or other branch, which could clear the
/// exclusive monitor), no ldaxr inside another pair, no stlxr outside one, and no pair left open at the end.
/// @param code The instruction words, little-endian (a function's emitted code; its jump-table entries match
///             no exclusive form).
/// @param targetOf Where the b at an offset of @p code lands, as an offset of it: what a fixup will write
///                 into a word not resolved yet (CodeBuffer::fixupTarget()); none to read the word's imm26.
/// @return Nothing; or the first failure.
[[nodiscard]] std::expected<void, ExclusivePairFailure> verifyExclusivePairs(
    std::span<uint8_t const> code, std::function<std::optional<int64_t>(std::size_t)> const& targetOf);

/// verifyExclusivePairs() of resolved @p code: every b's target read from its word's imm26.
[[nodiscard]] std::expected<void, ExclusivePairFailure> verifyExclusivePairs(std::span<uint8_t const> code);

/// The registers the Ref cell sequences name (refWordFromCellOf(), refWordToCellOf()).
enum class RefRegister : uint8_t
{
    Word, ///< The Ref's word.
    Low,  ///< Word 0 of the cell: kind | heap kind << 8.
    High, ///< Word 1 of the cell: the address.
};

/// The Ref word of a RawValue cell whose words are at @p low and @p high into Word: ldrh of the kinds into
/// Low, ldr w of the address into High, Word = Low | High << 32. @p reg names each register in an operand
/// role, @p emit emits a row; Low may name Word's register where they are physical.
template <typename Emit, typename Reg>
void refWordFromCellOf(Emit const& emit,
                       Reg const& reg,
                       machine::MachineOperand const& low,
                       machine::MachineOperand const& high)
{
    using machine::OperandRole;
    emit(Mnemonic::LdrH, { reg(RefRegister::Low, OperandRole::Def), low });
    emit(Mnemonic::LdrW, { reg(RefRegister::High, OperandRole::Def), high });
    emit(Mnemonic::OrrShiftedX,
         { reg(RefRegister::Word, OperandRole::Def),
           reg(RefRegister::Low, OperandRole::Use),
           reg(RefRegister::High, OperandRole::Use),
           machine::Immediate { .value = 0 },
           machine::Immediate { .value = intermediate::RefWordAddressShift } });
}

/// A Ref's word in Word written into a RawValue cell whose words are at @p low and @p high: its kinds (bits
/// 0–15, uxth) through Low into word 0, its address (bits 32–63) through High into word 1:
/// refWordFromCellOf()'s inverse.
template <typename Emit, typename Reg>
void refWordToCellOf(Emit const& emit,
                     Reg const& reg,
                     machine::MachineOperand const& low,
                     machine::MachineOperand const& high)
{
    using machine::OperandRole;
    // uxth is ubfm #0, #15; lsr #32 is ubfm #32, #63.
    emit(Mnemonic::UbfmX,
         { reg(RefRegister::Low, OperandRole::Def),
           reg(RefRegister::Word, OperandRole::Use),
           machine::Immediate { .value = 0 },
           machine::Immediate { .value = 15 } });
    emit(Mnemonic::StrX, { reg(RefRegister::Low, OperandRole::Use), low });
    emit(Mnemonic::UbfmX,
         { reg(RefRegister::High, OperandRole::Def),
           reg(RefRegister::Word, OperandRole::Use),
           machine::Immediate { .value = intermediate::RefWordAddressShift },
           machine::Immediate { .value = 63 } });
    emit(Mnemonic::StrX, { reg(RefRegister::High, OperandRole::Use), high });
}

} // namespace isoline::compiler::arm64
