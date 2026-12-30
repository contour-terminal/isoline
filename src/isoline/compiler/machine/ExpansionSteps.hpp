// SPDX-License-Identifier: Apache-2.0
#pragma once

// #528's E8: the post-allocation step dialect. A pseudo-instruction that the register allocator sees as one
// instruction, with its operand constraints, and that expands into several after allocation (arm64's
// exclusive retry loops) states its body as ExpansionSteps: instructions over its allocated operands, the
// target's fixed scratch registers and immediates, and local labels bound and branched to. The steps name no
// virtual register, so no spill or reload can fall between two of them; isWellFormedExpansion() checks at
// build time that nothing else that touches memory stands between a load-exclusive and the store-exclusive
// that closes its pair, where it could clear the exclusive monitor and the loop never succeed. Each target
// interprets the steps (its expandSteps(), over runExpansion() and ExpansionInterpreter.hpp's operands).
//
// #541's E20 grows it into the one way code is emitted after allocation: role registers (ExpansionRole),
// frame quantities (FrameQuantity) and execution-state fields that C++ computes and steps read, physical
// registers, a variadic operand tail, steps present only under expansion facts (ExpansionFact: `when`,
// `unless`), and loops over a list (ExpansionIteration: ForEach, EndForEach), each body checked once, since
// every iteration begins as the first.
//
// #541's E21 adds what a body places out of line and what it records: out-of-line sections (Defer, EndDefer),
// emitted after the body where their DeferredOrder places them, entered at their local label and returning to
// FunctionLabel::Resume; branches to the function's labels (FunctionLabel: a trap site, the pending and
// unwound exits, a block, the trap exit); records made where the step stands (ExpansionRecord); runtime stub
// calls after allocation (StubCall); and verbatim code rows (EmitCode, ExpansionCode). Memory operands
// compose a base register with a displacement C++ computes: an execution-state field (StateAddress,
// StateField) or a frame quantity (FrameAddress).

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

namespace isoline::compiler::machine
{

/// What an ExpansionStep does.
enum class ExpansionStepKind : uint8_t
{
    Instruction, ///< A target instruction of `form` (expansionTableForm(): one its pseudo's operands choose).
    Bind,        ///< Binds the local label `label` here; emits nothing.
    BranchTo, ///< A branch instruction of `form` to the local label `label`: an ExpansionSlot::Label operand.
    /// Opens a loop over the elements of `iteration`: the steps up to its EndForEach, once per element, each
    /// with ExpansionSlot::Element that element. Emits nothing itself.
    ForEach,
    EndForEach, ///< Closes the open ForEach.
    /// Opens an out-of-line section: the steps up to its EndDefer, emitted after the body where `order`
    /// places them (DeferredOrder), each section in the order its Defer was emitted, entered at the local
    /// label `label`, bound at its start. Emits nothing in line. Its operands, at most MaxSectionRejoins, are
    /// the body's labels (ExpansionSlot::Label, `value` the label) the section rejoins (FunctionLabel::Rejoin
    /// `index` names operand `index`; #541's L7).
    Defer,
    EndDefer, ///< Closes the open Defer.
    /// Makes the record `form` (ExpansionRecord) of the code here, its operands what that record reads; emits
    /// nothing.
    Record,
    /// Calls the runtime stub `form` (a RuntimeStub) as the target's callStubNow() does: its exit frame where
    /// the function records exits, the stub's entry, the call; its operands the stub's words.
    StubCall,
    EmitCode, ///< Emits the code row `form` (ExpansionCode) of the target's architecture, as it is.
    /// Binds here the Resume (FunctionLabel::Resume) of every section the body deferred before it, rather
    /// than past its last step: a prologue's entry poll, whose slow path goes back to the rest of the
    /// prologue (#541's L3). Emits nothing; in the body alone, outside a loop, under no facts.
    BindResume,
};

/// Where an out-of-line section (ExpansionStepKind::Defer) is placed after the function's body: the order
/// today's encoders place their out-of-line paths in.
enum class DeferredOrder : uint8_t
{
    Body,       ///< With the body's paths, in body order: a subject trap, a slow path, a host call.
    AfterExits, ///< After the body's exits, in a range of its own: a tail call's shuffle.
    Last,       ///< Last, before the frame: the entry poll's slow path.
};

/// A label of the function a branch may name (ExpansionSlot::FunctionLabel), rather than one of its body's:
/// the target says where it is, by the function's out-of-line paths and the module's labels.
enum class FunctionLabel : uint8_t
{
    TrapSite,    ///< The shared trap site of the trap whose code is the pseudo's operand `index`.
    PendingExit, ///< The pending exit every failed stub of the function branches to.
    UnwoundExit, ///< The unwound exit a stub's status that may be Resume branches to.
    Block,       ///< The label of the pseudo's successor `index`.
    JumpTable,   ///< The pseudo's jump table.
    TrapExit,    ///< The module's trap exit, which every trap site leaves through.
    /// Where an out-of-line section returns to: just past the in-line steps of the body that deferred it.
    Resume,
    /// The entry trampoline's return sequence, which its trap exit resumes at (#541's Task L8: a routine
    /// binds it, machine::expansion::bindFunction()).
    TrampolineReturn,
    PastSigning,    ///< The prologue past its call target's hardening: the entry's poll (#541's L3).
    NativeCheck,    ///< The prologue's check of the native stack, past the frame's charge.
    VectorConstant, ///< The pseudo's constant in the module's pool.
    // A call's (#541's L4).
    Callee,      ///< The entry of the module's function its operand `index` names by its code index.
    HostPath,    ///< A dispatched call's path for a host function's row, placed with the body's paths.
    HostResume,  ///< Where that path goes back to: past the callee's pop of its stack arguments taken back.
    ReturnSite,  ///< The return address of the call just emitted, which its host path records as its exit.
    HostAdapter, ///< The module's typed leaf adapter of the call's signature.
    /// A label of the body that deferred the section, its Defer's operand `index` names (#541's L7): one the
    /// body binds (a slow path's way back into the middle of the body, before the steps past it), or the
    /// entry of another section of the body. Where a section goes on to that is not its Resume.
    Rejoin,
    // A dispatched tail call's (#541's L5).
    UntailedPath, ///< Its path for a row without a tail entry, which releases the frame itself.
    TargetKnown,  ///< Where that path goes back to: the callee's code known.
    /// A host adapter's entry for a context callable, out of line past its ways out (arm64's, whose tbnz to
    /// it a large signature puts past its reach).
    ContextEntry,
    /// A host adapter's way out to the generic path, past its ways out (arm64's, whose b.cc and cbnz to it a
    /// large signature puts past their reach): a function label, so that its branches are relaxed.
    HostGeneric,
};

/// A record an ExpansionStepKind::Record step makes of the code where it stands.
enum class ExpansionRecord : uint8_t
{
    ReturnAddress, ///< The return address of the call just emitted, the pseudo's instruction's.
    FaultSite,     ///< A guard-page fault site of the next instruction.
    Safepoint,     ///< A safepoint of the pseudo's instruction.
    ExceptionSite, ///< An exception site: a landing pad of the pseudo's instruction.
    /// An unwind step of the open frame: operand 0 its UnwindOperation, operand 1 the register it saves or
    /// establishes, operand 2 its bytes.
    UnwindStep,
    FrameRecord, ///< Opens a frame description here: operand 0 its ReturnAddressSigning.
};

/// A code row an ExpansionStepKind::EmitCode step emits: whole instruction words its target's table carries
/// encoded (machine::ShadowStackRow's), empty where the target's encoder renders the sequence instead.
enum class ExpansionCode : uint8_t
{
    ShadowStackSave,   ///< The trampoline's read of the shadow-stack pointer (ShadowStackRow::saveCode).
    ShadowStackUnwind, ///< The trap exit's pop back to it (ShadowStackRow::unwindCode).
    ShadowStackPop,    ///< An exception's resume's pop (ShadowStackRow::popCode).
};

/// An execution-state field a memory operand's displacement names (ExpansionSlot::StateField, StateAddress):
/// its offset is the runtime's layout's, the same on every target.
enum class StateField : uint8_t
{
    StepsLeft,      ///< The step countdown (ExecutionStateField::StepsLeft).
    Pending,        ///< The pending abrupt's first word: kind, code and subject presence (one 32-bit store).
    PendingSubject, ///< The pending abrupt's subject bits (PendingAbruptField::SubjectBits).
    InterruptFlag,  ///< The interrupt flag's address (ExecutionStateField::InterruptFlag, #541's L2).
    FaultResume,    ///< Where a guard-page fault resumes (ExecutionStateField::FaultResume).
    EntryStackPointer, ///< The entry's frame bottom the trap exit resets rsp to (EntryStackPointer).
    PendingKind,       ///< The pending abrupt's kind byte (PendingAbruptField::Kind).
    ShadowStackSave,   ///< Whether an entry reads the shadow-stack pointer
                       ///< (ExecutionStateField::ShadowStackSave).
    StackValuesLeft,   ///< The stack values left (ExecutionStateField::StackValuesLeft).
    Stubs,             ///< The runtime stubs' table (ExecutionStateField::Stubs).
    TypedHostFrame,    ///< The typed host call's frame (ExecutionStateField::TypedHostFrame).
    /// The native stack's floor, the limit with the stubs' reserve folded in (ExecutionStateField::
    /// NativeStackFloor, #541's L3).
    NativeStackFloor,
    CallDepthLeft,    ///< The call depth left (ExecutionStateField::CallDepthLeft).
    ExitFramePointer, ///< The exit frame an unwinder starts at, its return address the next word (#541's L4).
    HostScratch,      ///< The host scratch's cells' address (ExecutionStateField::HostScratch).
    /// The exit frame's return address, the word past ExitFramePointer
    /// (ExecutionStateField::ExitReturnAddress: x86-64 stores it alone, #541's L4).
    ExitReturnAddress,
    // What the unwinder leaves for the frame that catches (ExecutionStateField::Resume, #541's L6).
    ResumePhysicalFrames, ///< How many native frames it leaves (ResumeTargetField::PhysicalFrames).
    ResumeStackPointer,   ///< The catching frame's stack pointer (StackPointer).
    ResumeFramePointer,   ///< Its frame pointer (FramePointer).
    ResumeLandingPad,     ///< The landing pad it enters (LandingPad).
};

/// A value an ExpansionStep's operand names.
enum class ExpansionSlot : uint8_t
{
    Operand0,  ///< The pseudo-instruction's first operand, as the register allocator left it.
    Operand1,  ///< Its second operand.
    Operand2,  ///< Its third operand.
    Operand3,  ///< Its fourth operand.
    Operand4,  ///< Its fifth operand.
    Operand5,  ///< Its sixth operand.
    Scratch0,  ///< The target's first scratch register, which no allocated value holds.
    Scratch1,  ///< Its second scratch register.
    Zero,      ///< The zero register, read (or written, the value discarded).
    Immediate, ///< The immediate `value`.
    /// An immediate of the target's table, `value` which, chosen by the pseudo's operands as its table forms
    /// are (a narrow compare's zero-extension's top bit): no number of the row's.
    TableImmediate,
    Label, ///< The branch's local label, the step's `label`.
    /// Operand `value` of the pseudo-instruction's operands, counted from its first: a variadic tail's, past
    /// the six Operand slots.
    OperandList,
    Role,       ///< The register of the role `value` (ExpansionRole), its `index`th (a stub's argument k).
    FrameValue, ///< The frame quantity `value` (FrameQuantity), an immediate the target computes.
    StateField, ///< The displacement of the execution-state field `value` (StateField).
    Physical,   ///< The physical register numbered `value` in the target's General register file.
    /// The element of the enclosing ForEach's iteration (only inside one): its register `value`, 0 but for
    /// the second of a pair's (ExpansionElement::part).
    Element,
    /// The function label `value` (FunctionLabel), its argument `index`: a branch's target, which the step's
    /// `label` then does not name.
    FunctionLabel,
    /// The memory operand at the execution state's register (ExpansionRole::ExecutionState) and the
    /// displacement of the field `value` (StateField).
    StateAddress,
    /// The memory operand at the register of role `index` (ExpansionRole) and the displacement of the frame
    /// quantity `value` (FrameQuantity).
    FrameAddress,
    /// An operand of the target's table, `value` which, computed by the trait from the pseudo's operands: a
    /// memory operand of its registers (a jump table's entry), a constant's (the jump table's address), no
    /// number of the row's (#541's L1).
    TableOperand,
    /// The memory operand where the enclosing ForEach's element is kept: its slot (only inside one; #541's
    /// L2).
    ElementAddress,
    None, ///< No value: an unused operand.
};

/// A register a role names (ExpansionSlot::Role): the target says which it is, by its RegisterRoles, its
/// conventions and the pseudo's call.
enum class ExpansionRole : uint8_t
{
    ExecutionState,  ///< The register holding the invocation's ExecutionState*.
    InstanceContext, ///< The register holding the running function's InstanceContext*.
    Countdown,       ///< The register holding the live step countdown, where one does.
    StackPointer,    ///< The stack pointer.
    FramePointer,    ///< The frame pointer.
    Link,            ///< The link register, where the target has one.
    Scratch,         ///< The target's scratch register `index`, which no allocated value holds.
    StubArgument,    ///< The host convention's argument register `index` of a stub call.
    Result,          ///< The convention's result register `index`.
};

/// A quantity of the function's frame (ExpansionSlot::FrameValue), computed by the target's C++ from the
/// frame's layout and read by steps as an immediate.
enum class FrameQuantity : uint8_t
{
    FrameBytes,    ///< The frame's bytes below its record.
    SavesOffset,   ///< Where the callee-saved registers' saves start.
    OutgoingBytes, ///< The outgoing argument area's bytes.
    PoppedBytes,   ///< The bytes a return pops (a callee-cleanup convention's arguments).
    PushedBytes,   ///< The bytes the prologue pushes.
    KeptBytes,     ///< The bytes a slow path keeps its live registers in.
    ProbePages,    ///< The pages a large frame's probe touches.
    /// The bytes the prologue allocates past its pushes (#541's L3): the frame's body less what it pushed.
    AllocatedBytes,
    FrameCost, ///< The stack values the function's entry charges or checks (its Entry's cost).
};

/// A fact of the function, its target or its OS ABI that selects an expansion's steps (`when`, `unless`):
/// a space of its own, apart from the selection dialect's machine::Fact.
enum class ExpansionFact : uint8_t
{
    HasFrame,      ///< The function sets up a frame.
    Leaf,          ///< It calls nothing.
    Probes,        ///< Its frame is large enough to probe.
    LargeFrame,    ///< Its frame's bytes exceed one adjustment's immediate.
    IntelCet,      ///< Code for Intel CET: endbr64 at indirect-branch targets, a shadow stack.
    ArmBti,        ///< Code for Arm BTI: landing pads at indirect-branch targets.
    ArmPac,        ///< Code that signs its return addresses (Arm PAC).
    ArmGcs,        ///< Code under Arm's guarded control stack.
    RecordsExits,  ///< It records an exit frame where it leaves for the runtime.
    Charged,       ///< It charges the step countdown at its entry.
    CalleeCleanup, ///< Its convention pops its stack arguments in the callee.
    WindowsAbi,    ///< Its OS ABI is Windows x64's or Arm64's.
    /// The pseudo names the step countdown's register as its last operand: its trap site stores it first.
    CountdownOperand,
    /// A switch's clamp is followed by its speculation barrier (arm64's SpeculationBarrier::AfterClamp: csdb;
    /// #541's L1).
    SwitchBarrier,
    /// A switch's count of targets takes a second instruction to make (arm64: a movk past its low halfword).
    SwitchCountWide,
    /// A branch's true edge is the block emitted next, which it falls through to (#541's L1).
    TrueEdgeNext,
    /// A branch's false edge is the block emitted next.
    FalseEdgeNext,
    /// The flags hold the zero test of a branch's condition already: the instruction just before set them by
    /// the condition's register (x86-64's ConditionFlags::ZeroOfCondition).
    ConditionFlagsSet,
    /// A switch bounds its index by a branch to its fallback past its targets (x86-64's SwitchGuard::Branch).
    SwitchBranches,
    /// A switch clamps its index to its fallback's entry past its targets (x86-64's SwitchGuard::Clamp).
    SwitchClamps,
    /// A poll's site charges a step (its PollSiteTable row): it counts the countdown down and goes slow where
    /// it borrows, else only tests it for 0 (#541's L2).
    ChargesStep,
    /// The function holds vectors, so that a slow path keeps a Float register's 16 bytes whole (arm64's
    /// machine::WideValues::Yes; #541's L2).
    KeepsVectors,
    /// Its allocation past a page leaves a rest that, with what lies below it, reaches past a page: the new
    /// stack pointer is touched too.
    TouchesBottom,
    HiddenResult,     ///< Its call passes the result area's pointer first (the convention's resultPointer).
    PopsArguments,    ///< Its callee popped stack arguments (a callee-cleanup convention's, non-zero).
    MovesInRegisters, ///< A typed entry that moves every argument from register to register.
    KeepsRecord,      ///< A typed entry that keeps its record in a preserved register across the call.
    ResultsInCells,   ///< Its results are stored into cells.
    AllocatesStack,   ///< Its frame allocates below its pushes (a non-zero size).
    VectorResult,     ///< Its one result is a v128.
    NativeVectors,    ///< Its host convention passes and returns a v128 in a vector register (System V's).
    // The facts of a ForEach's element (a trait's elementFacts()), united with the walk's for its body's
    // steps.
    ElementInRegister,       ///< The element's source place is a register.
    ElementTargetInRegister, ///< Its target place is a register.
    ElementVector,           ///< It is a v128.
    ElementReference,        ///< It is a reference.
    ElementMoves,            ///< Its source and target registers differ.
    ElementClobbered,        ///< Its register is one the call clobbers: restored after it.
    ElementGeneral,          ///< Its source place is a General register.
    ElementHighHalf,         ///< It is a v128's high word.
    // A function's entry and frame (#541's L3).
    ChargesFrame,      ///< Its entry charges the call depth and its frame's stack values.
    ChecksFrame,       ///< Its entry only checks them, storing neither (a frame only checked).
    ChecksNativeStack, ///< Its prologue checks the native stack before it allocates.
    EmptyFrame,        ///< Its frame has no body below its record.
    Allocates,         ///< Its prologue allocates past its pushes.
    LargeAllocation,   ///< What it allocates past its pushes exceeds one adjustment's immediate.
    /// The rest past its probe's pages and what lies below the frame together pass a page: the new stack
    /// pointer is touched too.
    ProbesBelow,
    LargeFrameCost, ///< Its entry's cost exceeds one adjustment's immediate.
    /// A vector constant is an idiom of its register with itself (all zeros, all ones), no pool entry.
    VectorIdiom,
    VexEncoded,    ///< The function's vector instructions are VEX-encoded: a three-operand form.
    AccountsFrame, ///< Its entry charges its frame or only checks it: ChargesFrame or ChecksFrame.
    KeepsContext,  ///< Its frame has the context slot, which its prologue stores the instance context into.
    LargeCleanup,  ///< The stack arguments its return pops exceed what an adjustment's immediates reach.
    /// A stack parameter's slot lies past its load's reach, its address made in two parts (arm64: the high
    /// one added into a scratch register, the low one the load's displacement).
    SlotPastReach,
    SlotAddressWhole, ///< Its address is made whole in a scratch register, the load's displacement 0.
    // Facts of one element of a ForEach (a trait's elementFacts()), which hold for its iteration alone.
    PairedElement, ///< The element is two registers in adjacent slots (arm64's stp and ldp).
    FloatElement,  ///< The element is of the Float file.
    /// The element's cell is past what the cells' base reaches: the base moves on first (#541's L4).
    ElementAdvances,
    // A call (#541's L4).
    ContextAlwaysLoaded, ///< A dispatched call loads its row's context whether or not it differs.
    LeavesExitFrame,     ///< A stub may unwind: the call records the exit frame first.
    TypedLeaf,           ///< The call's signature is one a typed leaf host function may have.
    // A bulk memory operation's (#541's L7).
    WithinOneMemory, ///< A memory.copy's source and destination are one memory.
    OffsetSpan,      ///< Its ends below its offset span reach no bound (a span past 0): checked by an or.
    CountClamped,    ///< Its count is clamped to the function's 0 (the Spectre guard).
    DestinationMemoryZero, ///< Its destination memory is memory 0, whose view the instance holds itself.
    SourceMemoryZero,      ///< Its source memory is memory 0.
    // A tail call (#541's L5).
    LeavesRelease,  ///< It leaves its frame's release to its callee's tail entry.
    ReleasesFrame,  ///< It releases its frame itself, its cost and one call given back, before it leaves.
    NamesFrameCost, ///< It makes a cost in a register: what it gives back, or what it hands that entry.
    MovesArguments, ///< It moves stack arguments into its caller's incoming area.
    CoversFrame,    ///< They may move over its saves and its frame record, which is read first.
    ElementLowPart, ///< An element's offset has low bits, which its address adds last.
    ElementStored,  ///< The element is written to its place, rather than read from it (#541's L8).
    // x86-64's tail calls (#541's L5).
    /// Its frame link's move opens the function's link-only range: the first such move's section records
    /// the frame it is in.
    OpensLinkRange,
    JumpsToCallee, ///< It jumps to its callee by a jmp rel32: a direct tail call of another function.
    LoadsCallee,   ///< It loads its callee's address into a register first: a direct one of the function
                   ///< itself.
    /// A subject trap's subject is an i32, whose register's high half may hold anything: its site
    /// zero-extends it (arm64's TrapIfZeroSubject, #576).
    WordSubject,
};

/// The last ExpansionFact enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastExpansionFact = ExpansionFact::WordSubject;

/// How many ExpansionFacts there are.
inline constexpr auto ExpansionFactCount = std::size_t { std::to_underlying(LastExpansionFact) + 1 };

/// The most ExpansionFacts a set of them holds: one bit of its 128 each (#541's L5, widened from 64).
inline constexpr auto ExpansionFactCapacity = std::size_t { 128 };

static_assert(ExpansionFactCount <= ExpansionFactCapacity, "ExpansionFacts holds a bit per fact in 128 bits");

/// The bits of an ExpansionFacts, in words of 64: bit k of word w for the fact of value 64 × w + k.
using ExpansionFactBits = std::array<uint64_t, 2>;

/// A set of ExpansionFacts: one bit per fact, in two words, as machine::Facts is.
class ExpansionFacts
{
  public:
    constexpr ExpansionFacts() noexcept = default;

    /// The set of exactly @p facts.
    /// @param facts The facts it holds.
    template <std::same_as<ExpansionFact>... Members>
    constexpr explicit ExpansionFacts(Members... facts) noexcept:
        _low { (uint64_t { 0 } | ... | lowBitOf(facts)) }, _high { (uint64_t { 0 } | ... | highBitOf(facts)) }
    {
    }

    /// @return This set and @p fact.
    [[nodiscard]] constexpr ExpansionFacts with(ExpansionFact fact) const noexcept
    {
        return fromWords(_low | lowBitOf(fact), _high | highBitOf(fact));
    }

    /// @return Whether the set holds @p fact.
    [[nodiscard]] constexpr bool contains(ExpansionFact fact) const noexcept
    {
        return ((_low & lowBitOf(fact)) | (_high & highBitOf(fact))) != 0;
    }

    /// @return Whether the set holds every fact of @p facts.
    [[nodiscard]] constexpr bool containsAll(ExpansionFacts facts) const noexcept
    {
        return (_low & facts._low) == facts._low && (_high & facts._high) == facts._high;
    }

    /// @return Whether the set holds some fact of @p facts.
    [[nodiscard]] constexpr bool intersects(ExpansionFacts facts) const noexcept
    {
        return ((_low & facts._low) | (_high & facts._high)) != 0;
    }

    /// @return Whether the set holds no fact.
    [[nodiscard]] constexpr bool empty() const noexcept { return (_low | _high) == 0; }

    /// @return This set and every fact of @p facts.
    [[nodiscard]] constexpr ExpansionFacts unitedWith(ExpansionFacts facts) const noexcept
    {
        return fromWords(_low | facts._low, _high | facts._high);
    }

    /// @return This set without the facts of @p facts.
    [[nodiscard]] constexpr ExpansionFacts without(ExpansionFacts facts) const noexcept
    {
        return fromWords(_low & ~facts._low, _high & ~facts._high);
    }

    /// @return The facts both this set and @p facts hold.
    [[nodiscard]] constexpr ExpansionFacts intersectedWith(ExpansionFacts facts) const noexcept
    {
        return fromWords(_low & facts._low, _high & facts._high);
    }

    /// @return The set's bits, bit k of word w for the ExpansionFact of value 64 × w + k.
    [[nodiscard]] constexpr ExpansionFactBits bits() const noexcept { return { _low, _high }; }

    /// @return The set whose bits are @p bits.
    [[nodiscard]] static constexpr ExpansionFacts fromBits(ExpansionFactBits bits) noexcept
    {
        return fromWords(bits[0], bits[1]);
    }

    [[nodiscard]] constexpr bool operator==(ExpansionFacts const&) const noexcept = default;

  private:
    /// @return The set of the words @p low (facts 0 to 63) and @p high (64 to 127).
    [[nodiscard]] static constexpr ExpansionFacts fromWords(uint64_t low, uint64_t high) noexcept
    {
        auto facts = ExpansionFacts {};
        facts._low = low;
        facts._high = high;
        return facts;
    }

    /// @return @p fact's bit in the low word, 0 for a fact of the high one.
    [[nodiscard]] static constexpr uint64_t lowBitOf(ExpansionFact fact) noexcept
    {
        auto const value = std::to_underlying(fact);
        return value < 64U ? uint64_t { 1 } << value : 0;
    }

    /// @return @p fact's bit in the high word, 0 for a fact of the low one.
    [[nodiscard]] static constexpr uint64_t highBitOf(ExpansionFact fact) noexcept
    {
        auto const value = std::to_underlying(fact);
        return value < 64U ? 0 : uint64_t { 1 } << (value - 64U);
    }

    uint64_t _low = 0;  ///< Facts 0 to 63.
    uint64_t _high = 0; ///< Facts 64 to 127.
};

/// What a ForEach iterates over: a list its target computes for the function or the pseudo-instruction.
enum class ExpansionIteration : uint8_t
{
    SavedRegisters,     ///< The callee-saved registers the frame saves.
    KeptRegisters,      ///< The registers a slow path keeps across its call.
    StackArgumentWords, ///< A call's argument words on the stack.
    TailWords,          ///< The words a tail call moves into the caller's frame.
    Parameters,         ///< The function's parameters.
    ResultCells,        ///< The cells of its results.
    /// The Float registers a slow path keeps across its call, kept first, each slot 16 bytes (#541's L2).
    KeptFloatRegisters,
    KeptGeneralRegisters, ///< The General registers it keeps, after the Float ones, each slot 8 bytes.
    SavedFloatRegisters,  ///< The Float registers a frame saves apart from its General ones (a routine's).
    RegisterMoves,        ///< A parallel move's register moves, in the order they are made.
    /// The registers the epilogue restores, in reverse of their saves (SavedRegisters; #541's L3).
    RestoredRegisters,
    // The parts of a number an instruction's immediate cannot hold whole (#541's L3), none for 0: each
    // element's register 0 its immediate, 1 its shift, 2 the bytes it stands for. Where the number is past
    // what such immediates reach, the instructions that make it in a scratch register, past the first.
    CostParts,       ///< The frame's cost in stack values.
    FrameParts,      ///< The frame's bytes.
    AllocationParts, ///< The bytes the prologue allocates past its pushes.
    ProbePageParts,  ///< The count of the pages its probe touches: what makes it, past its first instruction.
    PoppedParts,     ///< The bytes of the stack arguments a return pops.
    ConstantParts,   ///< A constant's: what makes it, past its first instruction.
    /// One element, the exit a host path records (FunctionLabel::ReturnSite): its address from where the walk
    /// stands, which its facts say how to reach (#541's L4).
    ExitAddress,
    // A tail call's addresses (#541's L5), each an element's base register moved by an offset.
    TailMoveEnds, ///< The ends its stack arguments move from and to, none where it moves none.
    EntryStack,   ///< The stack pointer its function was entered with, which signed its return address.
    CalleeStack,  ///< The stack pointer its callee enters with, none where it is that already.
    // A generated routine's (#541's L8), each of at most one element but the first two.
    HostArguments, ///< A typed entry's arguments as the host passes them, its record first.
    RoutineInputs, ///< What an entry adapter keeps of its inputs: the cells' address and the function's code.
    RoutineFunction, ///< The function's code, read back from there.
    RoutineCells,    ///< The cells' address, read back.
    ResultAreaBase,  ///< The address of the result area the routine passes, none where it passes none.
};

/// What an ExpansionStep does to memory: what isWellFormedExpansion() judges a body by.
enum class ExpansionAccess : uint8_t
{
    None,           ///< No access: a register operation, a compare, a branch, clrex.
    LoadExclusive,  ///< A load-exclusive, which opens an exclusive pair (arm64's ldaxr).
    StoreExclusive, ///< A store-exclusive, which closes it (arm64's stlxr).
    Memory,         ///< Any other load or store.
    Spill,          ///< A spill or a reload.
};

/// One operand of an ExpansionStep.
struct ExpansionOperand
{
    ExpansionSlot slot = ExpansionSlot::None; ///< The value it names.
    /// Immediate: the value; TableImmediate: which; OperandList: the operand's position; Role: the
    /// ExpansionRole; FrameValue: the FrameQuantity; StateField: the field; Physical: the register's number.
    int32_t value = 0;
    uint8_t index = 0; ///< Role: which register of the role (a stub's argument k).
};

/// The most operands an ExpansionStep takes.
inline constexpr auto MaxExpansionOperands = std::size_t { 6 };

/// The most local labels one body binds.
inline constexpr auto MaxExpansionLabels = std::size_t { 16 };

/// The most steps one body has, a ForEach's body counted once: a shared memory.copy's, its sections, its
/// checks in line or out of line and its rep movsb, is the longest (#541's L7).
inline constexpr auto MaxExpansionSteps = std::size_t { 96 };

/// The most body labels one out-of-line section rejoins (FunctionLabel::Rejoin, its Defer's operands).
inline constexpr auto MaxSectionRejoins = std::size_t { 2 };

/// The first form value that names a form of the target's table rather than an instruction of its own: the
/// form the pseudo's operands choose (the access's width, the operation), expansionTableForm()'s.
inline constexpr auto ExpansionTableFormBase = uint16_t { 0xFF00 };

/// The form value of the target's table form @p which.
[[nodiscard]] constexpr uint16_t expansionTableForm(uint8_t which) noexcept
{
    return static_cast<uint16_t>(ExpansionTableFormBase + which);
}

/// @return Whether @p form names a form of the target's table (expansionTableForm()).
[[nodiscard]] constexpr bool isExpansionTableForm(uint16_t form) noexcept
{
    return form >= ExpansionTableFormBase;
}

/// Whether an out-of-line section goes back to the body that deferred it (FunctionLabel::Resume).
enum class SectionReturn : uint8_t
{
    Unknown, ///< Not made at build time (measure()).
    Never,   ///< No step of it names Resume.
    Resumes, ///< One does.
};

/// One step of an expanded pseudo-instruction's body.
struct ExpansionStep
{
    ExpansionStepKind kind = ExpansionStepKind::Instruction;        ///< What it does.
    uint16_t form = 0;                                              ///< Its target form.
    std::array<ExpansionOperand, MaxExpansionOperands> operands {}; ///< Its operands; the first `count`.
    uint8_t count = 0;                                              ///< How many operands it takes.
    uint8_t label = 0;                                              ///< Bind's and BranchTo's label.
    ExpansionAccess access = ExpansionAccess::None;                 ///< What it does to memory.
    ExpansionFacts when {};   ///< The facts that must all hold for the step to be emitted.
    ExpansionFacts unless {}; ///< The facts none of which may hold for it to be emitted.
    ExpansionIteration iteration = ExpansionIteration::SavedRegisters; ///< ForEach's list.
    DeferredOrder order = DeferredOrder::Body;                         ///< Defer's placement.
    /// A ForEach's and a Defer's: how many steps its body has, up to its end, made at build time (measure()),
    /// so that no walk searches for it; 0 where it was not, or for an empty body, which a walk then searches
    /// for.
    uint8_t extent = 0;
    /// A Defer's: whether a step of its section names FunctionLabel::Resume (measure();
    /// SectionReturn::Unknown where it was not made, which a walk then asks the steps).
    SectionReturn sectionReturn = SectionReturn::Unknown;

    /// @return Whether the step is emitted under @p facts: all its `when`, none of its `unless`.
    [[nodiscard]] constexpr bool holdsUnder(ExpansionFacts facts) const noexcept
    {
        return facts.containsAll(when) && !facts.intersects(unless);
    }
};

/// Whether a body is well formed, or what is wrong with it.
enum class ExpansionWellFormedness : uint8_t
{
    Ok,                         ///< Well formed.
    MemoryBetweenExclusivePair, ///< A memory or spill step stands between a load-exclusive and its store.
    UnpairedExclusive, ///< A load-exclusive in an open pair, a store-exclusive outside one, or one open.
    LabelOutOfRange,   ///< A label at or past MaxExpansionLabels.
    LabelBoundTwice,   ///< A label bound twice.
    LabelNeverBound,   ///< A branch to a label no step binds.
    TooManyOperands,   ///< A step of more than MaxExpansionOperands operands.
    TooManySteps,      ///< A body of more than MaxExpansionSteps steps.
    /// A label whose bind and branches are present under different facts (`when`, `unless`), or exclusive
    /// accesses of one pair that are.
    LabelConditionsDiffer,
    LabelBoundInForEach, ///< A label bound inside a ForEach's body: it would be bound once per iteration.
    /// A ForEach inside another, one never closed, an EndForEach without one, or either under facts.
    MalformedForEach,
    ElementOutsideForEach, ///< An ExpansionSlot::Element outside a ForEach's body.
    /// A Defer inside another or inside a ForEach, one never closed, an EndDefer without one, either under
    /// facts, an exclusive pair open at either, or more than MaxExpansionSections sections.
    MalformedDefer,
    /// A label named across a section's bounds: a branch to a label bound in another section or in the body
    /// (but to the section's own entry, which its Defer binds), or a branch to a section's entry before its
    /// Defer.
    LabelCrossesSection,
    /// A label bound between a load-exclusive and its store-exclusive that a branch from outside that pair
    /// names: the branch would reach the store-exclusive without its load-exclusive.
    BranchIntoExclusivePair,
    /// An out-of-line section whose entry no branch names and that no entered section of its order falls
    /// into (its Defer right after that section's EndDefer): dead code.
    SectionNeverEntered,
};

/// The most out-of-line sections (Defer) one body has.
inline constexpr auto MaxExpansionSections = std::size_t { 7 };

namespace detail
{
    /// isWellFormedExpansion()'s walk: what it has seen of a body so far, a step at a time.
    class ExpansionCheck
    {
      public:
        /// @return What is wrong with @p step after the steps before it; none where nothing is.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> step(
            ExpansionStep const& step) noexcept
        {
            _followsEndDefer = std::exchange(_closedLast, false);
            if (step.count > MaxExpansionOperands)
                return ExpansionWellFormedness::TooManyOperands;
            if (!_loopOpenedPair.has_value()
                && std::ranges::any_of(std::span { step.operands }.first(step.count),
                                       [](ExpansionOperand const& operand) {
                                           return operand.slot == ExpansionSlot::Element
                                                  || operand.slot == ExpansionSlot::ElementAddress;
                                       }))
                return ExpansionWellFormedness::ElementOutsideForEach;
            if (auto const structure = structureOf(step))
                return structure;
            return accessOf(step);
        }

        /// @return What is wrong with the body once its last step is seen; none where nothing is.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> finish() const noexcept
        {
            if (_open.has_value())
                return ExpansionWellFormedness::UnpairedExclusive;
            if (_loopOpenedPair.has_value())
                return ExpansionWellFormedness::MalformedForEach;
            if (_section != 0)
                return ExpansionWellFormedness::MalformedDefer;
            for (auto const label: std::views::iota(std::size_t { 0 }, MaxExpansionLabels))
            {
                if (!_branched[label].has_value())
                    continue;
                if (!_bound[label].has_value())
                    return ExpansionWellFormedness::LabelNeverBound;
                // A section is emitted apart from the body: what it names of the body's labels is its own
                // entry alone, and the body names none of its labels but that entry.
                auto const entry = _entryOf[label] != 0 ? sectionBit(_entryOf[label]) : uint8_t { 0 };
                auto const allowed = static_cast<uint8_t>(sectionBit(_boundIn[label]) | entry);
                if ((_branchedFrom[label] & static_cast<uint8_t>(~allowed)) != 0U)
                    return ExpansionWellFormedness::LabelCrossesSection;
                // A section's entry is bound where its Defer is, under no facts: a branch under any finds it.
                if (_entryOf[label] == 0 && !sameFacts(*_bound[label], *_branched[label]))
                    return ExpansionWellFormedness::LabelConditionsDiffer;
                // A label inside an exclusive pair is a branch target of that pair alone.
                if (_pairOf[label] != 0 && _branchedOutsidePair[label])
                    return ExpansionWellFormedness::BranchIntoExclusivePair;
            }
            // A label a section rejoins is the body's: bound in it, where it is emitted under any facts.
            for (auto const label: std::views::iota(std::size_t { 0 }, MaxExpansionLabels))
            {
                if ((_rejoined & (1U << label)) == 0U)
                    continue;
                if (!_bound[label].has_value())
                    return ExpansionWellFormedness::LabelNeverBound;
                if (_boundIn[label] != 0 || !_bound[label]->when.empty() || !_bound[label]->unless.empty())
                    return ExpansionWellFormedness::LabelCrossesSection;
            }
            // Each section is entered by a branch to its entry, or by falling out of the section before it:
            // the last check, so that a body that is only a section another body enters fails it alone.
            auto entered = false;
            for (auto const section: std::views::iota(std::size_t { 1 }, std::size_t { _sections } + 1U))
            {
                entered = _branched[_sectionEntry[section]].has_value() || (_fallsInto[section] && entered);
                if (!entered)
                    return ExpansionWellFormedness::SectionNeverEntered;
            }
            return std::nullopt;
        }

      private:
        /// @return Whether @p first and @p second are emitted under the same facts.
        [[nodiscard]] static constexpr bool sameFacts(ExpansionStep const& first,
                                                      ExpansionStep const& second) noexcept
        {
            return first.when == second.when && first.unless == second.unless;
        }

        /// @return The bit of section @p section (0 the body) in a label's set of sections.
        [[nodiscard]] static constexpr uint8_t sectionBit(uint8_t section) noexcept
        {
            return static_cast<uint8_t>(1U << section);
        }

        /// @return Whether @p step names a function label (ExpansionSlot::FunctionLabel), which it branches
        /// to
        ///         instead of a local one.
        [[nodiscard]] static constexpr bool namesFunctionLabel(ExpansionStep const& step) noexcept
        {
            return std::ranges::any_of(
                std::span { step.operands }.first(std::min<std::size_t>(step.count, MaxExpansionOperands)),
                [](ExpansionOperand const& operand) { return operand.slot == ExpansionSlot::FunctionLabel; });
        }

        /// @return What is wrong with @p step's out-of-line section: a Defer's or an EndDefer's.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> sectionOf(
            ExpansionStep const& step) noexcept
        {
            auto const isConditional = !step.when.empty() || !step.unless.empty();
            if (isConditional || _loopOpenedPair.has_value() || _open.has_value())
                return ExpansionWellFormedness::MalformedDefer;
            if (step.kind == ExpansionStepKind::EndDefer)
            {
                if (_section == 0)
                    return ExpansionWellFormedness::MalformedDefer;
                _section = 0;
                _closedLast = true;
                return std::nullopt;
            }
            if (_section != 0 || _sections >= MaxExpansionSections || step.count > MaxSectionRejoins)
                return ExpansionWellFormedness::MalformedDefer;
            for (auto const& rejoin: std::span { step.operands }.first(step.count))
            {
                if (rejoin.slot != ExpansionSlot::Label || rejoin.value < 0
                    || std::cmp_greater_equal(rejoin.value, MaxExpansionLabels))
                    return ExpansionWellFormedness::LabelOutOfRange;
                _rejoined = static_cast<uint16_t>(_rejoined | (1U << rejoin.value));
            }
            _rejoins = step.count;
            if (step.label >= MaxExpansionLabels)
                return ExpansionWellFormedness::LabelOutOfRange;
            if (_bound[step.label].has_value())
                return ExpansionWellFormedness::LabelBoundTwice;
            if (_branched[step.label].has_value())
                return ExpansionWellFormedness::LabelCrossesSection;
            _section = ++_sections;
            _sectionEntry[_section] = step.label;
            _fallsInto[_section] = _followsEndDefer && _lastOrder == step.order;
            _lastOrder = step.order;
            _bound[step.label] = step;
            _boundIn[step.label] = 0;
            _entryOf[step.label] = _section;
            return std::nullopt;
        }

        /// @return What is wrong with @p step's loop, section or label.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> structureOf(
            ExpansionStep const& step) noexcept
        {
            auto const isConditional = !step.when.empty() || !step.unless.empty();
            switch (step.kind)
            {
                case ExpansionStepKind::Instruction:
                case ExpansionStepKind::Record:
                case ExpansionStepKind::StubCall:
                case ExpansionStepKind::EmitCode: return std::nullopt;
                case ExpansionStepKind::BindResume:
                    if (isConditional || _section != 0 || _loopOpenedPair.has_value())
                        return ExpansionWellFormedness::MalformedDefer;
                    return std::nullopt;
                case ExpansionStepKind::Defer:
                case ExpansionStepKind::EndDefer: return sectionOf(step);
                case ExpansionStepKind::ForEach:
                    if (_loopOpenedPair.has_value() || isConditional)
                        return ExpansionWellFormedness::MalformedForEach;
                    _loopOpenedPair = _open.has_value();
                    return std::nullopt;
                case ExpansionStepKind::EndForEach:
                    if (!_loopOpenedPair.has_value() || isConditional)
                        return ExpansionWellFormedness::MalformedForEach;
                    if (*_loopOpenedPair != _open.has_value())
                        return ExpansionWellFormedness::UnpairedExclusive;
                    _loopOpenedPair.reset();
                    return std::nullopt;
                case ExpansionStepKind::BranchTo:
                    if (namesFunctionLabel(step))
                        return rejoinOf(step);
                    return labelOf(step);
                case ExpansionStepKind::Bind:
                    if (namesFunctionLabel(step))
                        return isConditional
                                   ? std::optional { ExpansionWellFormedness::LabelConditionsDiffer }
                                   : std::nullopt;
                    return labelOf(step);
            }
            return std::nullopt; // uncovered(exhaustive-switch)
        }

        /// @return What is wrong with @p step's branch to a function label: a Rejoin outside a section,
        ///         or one past its Defer's rejoins.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> rejoinOf(
            ExpansionStep const& step) const noexcept
        {
            for (auto const& operand:
                 std::span { step.operands }.first(std::min<std::size_t>(step.count, MaxExpansionOperands)))
                if (operand.slot == ExpansionSlot::FunctionLabel
                    && std::cmp_equal(operand.value, std::to_underlying(FunctionLabel::Rejoin))
                    && (_section == 0 || operand.index >= _rejoins))
                    return ExpansionWellFormedness::LabelCrossesSection;
            return std::nullopt;
        }

        /// @return What is wrong with @p step's label: a Bind's or a BranchTo's.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> labelOf(
            ExpansionStep const& step) noexcept
        {
            if (step.label >= MaxExpansionLabels)
                return ExpansionWellFormedness::LabelOutOfRange;
            if (step.kind == ExpansionStepKind::BranchTo)
            {
                auto& branched = _branched[step.label];
                if (branched.has_value() && _entryOf[step.label] == 0 && !sameFacts(*branched, step))
                    return ExpansionWellFormedness::LabelConditionsDiffer;
                branched = step;
                _branchedFrom[step.label] =
                    static_cast<uint8_t>(_branchedFrom[step.label] | sectionBit(_section));
                // A branch before the label's bind, or after it, from another pair than the one it is bound
                // in (or from none): finish() refuses it where the label is bound inside a pair.
                auto const pair = _open.has_value() ? _pairs : uint8_t { 0 };
                if (_branchPairOf[step.label].has_value() && *_branchPairOf[step.label] != pair)
                    _branchedOutsidePair[step.label] = true;
                _branchPairOf[step.label] = pair;
                if (_bound[step.label].has_value() && _pairOf[step.label] != pair)
                    _branchedOutsidePair[step.label] = true;
                return std::nullopt;
            }
            if (_bound[step.label].has_value())
                return ExpansionWellFormedness::LabelBoundTwice;
            if (_loopOpenedPair.has_value())
                return ExpansionWellFormedness::LabelBoundInForEach;
            _bound[step.label] = step;
            _boundIn[step.label] = _section;
            _pairOf[step.label] = _open.has_value() ? _pairs : uint8_t { 0 };
            if (_branchPairOf[step.label].has_value() && *_branchPairOf[step.label] != _pairOf[step.label])
                _branchedOutsidePair[step.label] = true;
            return std::nullopt;
        }

        /// @return What is wrong with @p step's access to memory.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> accessOf(
            ExpansionStep const& step) noexcept
        {
            // A stub call touches memory, whatever its step says.
            if (step.kind == ExpansionStepKind::StubCall && _open.has_value())
                return ExpansionWellFormedness::MemoryBetweenExclusivePair;
            switch (step.access)
            {
                case ExpansionAccess::LoadExclusive:
                    if (_open.has_value())
                        return ExpansionWellFormedness::UnpairedExclusive;
                    _open = step;
                    ++_pairs;
                    return std::nullopt;
                case ExpansionAccess::StoreExclusive:
                    if (!_open.has_value())
                        return ExpansionWellFormedness::UnpairedExclusive;
                    if (!sameFacts(*_open, step))
                        return ExpansionWellFormedness::LabelConditionsDiffer;
                    _open.reset();
                    return std::nullopt;
                case ExpansionAccess::Memory:
                case ExpansionAccess::Spill:
                    if (_open.has_value())
                        return ExpansionWellFormedness::MemoryBetweenExclusivePair;
                    return std::nullopt;
                case ExpansionAccess::None: return std::nullopt;
            }
            return std::nullopt; // uncovered(exhaustive-switch)
        }

        std::optional<ExpansionStep> _open {};  ///< The open pair's load-exclusive, if any.
        std::optional<bool> _loopOpenedPair {}; ///< In a ForEach: whether a pair was open at it.
        std::array<std::optional<ExpansionStep>, MaxExpansionLabels> _bound {};    ///< Each label's Bind.
        std::array<std::optional<ExpansionStep>, MaxExpansionLabels> _branched {}; ///< A BranchTo to it.
        uint8_t _section = 0;  ///< The open section's number, from 1; 0 in the body.
        uint8_t _sections = 0; ///< The sections opened so far.
        std::array<uint8_t, MaxExpansionLabels> _boundIn {};      ///< Each label's section where bound.
        std::array<uint8_t, MaxExpansionLabels> _entryOf {};      ///< The section a label enters; 0 for none.
        std::array<uint8_t, MaxExpansionLabels> _branchedFrom {}; ///< The sections branching to it, by bit.
        uint16_t _rejoined = 0; ///< The labels some section rejoins (FunctionLabel::Rejoin), by bit.
        uint8_t _rejoins = 0;   ///< How many labels the open section rejoins.
        uint8_t _pairs = 0;     ///< The exclusive pairs opened so far: the open one's number, from 1.
        std::array<uint8_t, MaxExpansionLabels> _pairOf {}; ///< The pair a label is bound in; 0 for none.
        /// The pair the last branch to each label came from (0 for none); none before its first branch.
        std::array<std::optional<uint8_t>, MaxExpansionLabels> _branchPairOf {};
        std::array<bool, MaxExpansionLabels> _branchedOutsidePair {}; ///< A branch to it from another pair.
        std::array<uint8_t, MaxExpansionSections + 1>
            _sectionEntry {}; ///< Each section's entry label, from 1.
        /// Whether each section, from 1, follows the one before it at once, of its order: falls out of it.
        std::array<bool, MaxExpansionSections + 1> _fallsInto {};
        DeferredOrder _lastOrder = DeferredOrder::Body; ///< The order of the section opened last.
        bool _closedLast = false;                       ///< Whether the step seen last was an EndDefer.
        bool _followsEndDefer = false;                  ///< Whether the step being seen follows an EndDefer.
    };
} // namespace detail

/// @return Whether @p steps are a well-formed body: no memory or spill step between a load-exclusive and the
/// store-exclusive that closes its pair, every pair closed, no pair opened in another, the two under the same
/// facts; each label bound once, outside any loop, and bound where a branch names it, under the branch's
/// facts; each ForEach closed, none inside another and neither end under facts, its body checked once (every
/// iteration begins as the first: a pair open at its EndForEach that was not at its ForEach is unpaired); an
/// element named only inside a loop; each Defer closed, none inside another or a loop, neither end under
/// facts nor inside an exclusive pair, a section naming of the body's labels only its own entry and the body
/// none of a section's labels but its entry, named after its Defer; each section's entry branched to; and a
/// label bound inside an exclusive pair branched to only from inside that pair.
[[nodiscard]] constexpr ExpansionWellFormedness isWellFormedExpansion(std::span<ExpansionStep const> steps,
                                                                      std::size_t mostSteps) noexcept
{
    if (steps.size() > mostSteps)
        return ExpansionWellFormedness::TooManySteps;
    auto check = detail::ExpansionCheck {};
    for (auto const& step: steps)
        if (auto const failure = check.step(step))
            return *failure;
    return check.finish().value_or(ExpansionWellFormedness::Ok);
}

/// @return Whether @p steps are a well-formed body of at most MaxExpansionSteps steps (the overload above).
[[nodiscard]] constexpr ExpansionWellFormedness isWellFormedExpansion(
    std::span<ExpansionStep const> steps) noexcept
{
    return isWellFormedExpansion(steps, MaxExpansionSteps);
}

/// @return The steps between the ForEach or the Defer at @p position of @p steps and its end.
[[nodiscard]] constexpr std::span<ExpansionStep const> bodyAt(std::span<ExpansionStep const> steps,
                                                              std::size_t position) noexcept
{
    auto const& opening = steps[position];
    auto const rest = steps.subspan(position + 1);
    if (opening.extent != 0)
        return rest.first(opening.extent);
    auto const end = opening.kind == ExpansionStepKind::Defer ? ExpansionStepKind::EndDefer
                                                              : ExpansionStepKind::EndForEach;
    return rest.first(
        static_cast<std::size_t>(std::ranges::find(rest, end, &ExpansionStep::kind) - rest.begin()));
}

/// The element of a ForEach's iteration a step of its body is emitted for.
struct ExpansionElement
{
    ExpansionIteration iteration; ///< The list.
    std::size_t index = 0;        ///< Which of its elements.
    /// Which part of the element the step names: its ExpansionSlot::Element operand's `value`. The trait
    /// gives each part's operand: the first or second register of a pair (arm64's stp and ldp of kept
    /// registers), or a routine's parameter's register, cell or stack slot.
    int32_t part = 0;
};

/// Walks a well-formed body (isWellFormedExpansion()) as a target's expandSteps() emits it: each step that
/// holds under @p facts (ExpansionStep::holdsUnder()), in order, and each ForEach's body once per element of
/// its list, @p countOf's count of them. ForEach and EndForEach themselves are not visited. A Defer is
/// visited itself, in line, and its section's steps are not: they are walked apart, where the section is
/// placed (deferredSectionOf()).
/// @param steps The body.
/// @param facts The facts of the function, its target and its OS ABI.
/// @param countOf How many elements an ExpansionIteration has: `std::size_t(ExpansionIteration)`.
/// @param visit What emits a step: `void(ExpansionStep const&, std::optional<ExpansionElement>)`, the
///        element only inside a ForEach's body.
/// @param elementFactsOf The facts of each element, united with @p facts for its ForEach's body:
///        `ExpansionFacts(ExpansionElement)`.
template <typename CountOf, typename Visit, typename ElementFactsOf>
constexpr void runExpansion(std::span<ExpansionStep const> steps,
                            ExpansionFacts facts,
                            CountOf const& countOf,
                            Visit const& visit,
                            ElementFactsOf const& elementFactsOf)
{
    // Past a ForEach's EndForEach, where the walk resumes; its body runs at the ForEach.
    auto position = std::size_t { 0 };
    while (position < steps.size())
    {
        auto const& step = steps[position];
        if (step.kind != ExpansionStepKind::ForEach && step.kind != ExpansionStepKind::Defer)
        {
            if (step.holdsUnder(facts))
                visit(step, std::optional<ExpansionElement> {});
            ++position;
            continue;
        }
        auto const body = bodyAt(steps, position);
        position += body.size() + 2;
        if (step.kind == ExpansionStepKind::Defer)
        {
            visit(step, std::optional<ExpansionElement> {});
            continue;
        }
        for (auto const index:
             std::views::iota(std::size_t { 0 }, static_cast<std::size_t>(countOf(step.iteration))))
        {
            auto const element = ExpansionElement { .iteration = step.iteration, .index = index };
            auto const held = facts.unitedWith(elementFactsOf(element));
            for (auto const& inner: body)
                if (inner.holdsUnder(held))
                    visit(inner, std::optional { element });
        }
    }
}

/// runExpansion() of elements with no facts of their own.
template <typename CountOf, typename Visit>
constexpr void runExpansion(std::span<ExpansionStep const> steps,
                            ExpansionFacts facts,
                            CountOf const& countOf,
                            Visit const& visit)
{
    runExpansion(steps, facts, countOf, visit, [](ExpansionElement const&) { return ExpansionFacts {}; });
}

/// @return The steps of the out-of-line section of @p steps (a well-formed body) whose Defer's label is
///         @p entry: those between its Defer and its EndDefer; none where no Defer has that label.
[[nodiscard]] constexpr std::span<ExpansionStep const> deferredSectionOf(std::span<ExpansionStep const> steps,
                                                                         uint8_t entry) noexcept
{
    auto const defer = std::ranges::find_if(steps, [entry](ExpansionStep const& step) {
        return step.kind == ExpansionStepKind::Defer && step.label == entry;
    });
    if (defer == steps.end())
        return {};
    return bodyAt(steps, static_cast<std::size_t>(defer - steps.begin()));
}

/// @return The function label @p step names (ExpansionSlot::FunctionLabel), its branch's target; none where
/// it
///         names none.
[[nodiscard]] constexpr std::optional<ExpansionOperand> functionLabelOf(ExpansionStep const& step) noexcept
{
    for (auto const& operand:
         std::span { step.operands }.first(std::min<std::size_t>(step.count, MaxExpansionOperands)))
        if (operand.slot == ExpansionSlot::FunctionLabel)
            return operand;
    return std::nullopt;
}

/// @return Whether a step of @p steps names the function label @p label.
[[nodiscard]] constexpr bool namesFunctionLabel(std::span<ExpansionStep const> steps,
                                                FunctionLabel label) noexcept
{
    return std::ranges::any_of(steps, [label](ExpansionStep const& step) {
        auto const named = functionLabelOf(step);
        return named.has_value() && std::cmp_equal(named->value, std::to_underlying(label));
    });
}

/// @return Whether the section the Defer at @p position of @p steps opens names FunctionLabel::Resume.
[[nodiscard]] constexpr bool sectionResumes(std::span<ExpansionStep const> steps,
                                            std::size_t position) noexcept
{
    auto const& defer = steps[position];
    if (defer.sectionReturn != SectionReturn::Unknown)
        return defer.sectionReturn == SectionReturn::Resumes;
    return namesFunctionLabel(bodyAt(steps, position), FunctionLabel::Resume);
}

/// Makes the extent of every ForEach and Defer of @p steps, a well-formed body, and whether each section
/// resumes: what a target's table does to its rows at build time, so that each walk of them only reads it.
constexpr void measure(std::span<ExpansionStep> steps) noexcept
{
    for (auto const position: std::views::iota(std::size_t { 0 }, steps.size()))
    {
        auto& step = steps[position];
        if (step.kind != ExpansionStepKind::ForEach && step.kind != ExpansionStepKind::Defer)
            continue;
        step.extent = 0;
        step.extent = static_cast<uint8_t>(bodyAt(steps, position).size());
        if (step.kind == ExpansionStepKind::Defer)
            step.sectionReturn = namesFunctionLabel(bodyAt(steps, position), FunctionLabel::Resume)
                                     ? SectionReturn::Resumes
                                     : SectionReturn::Never;
    }
}

/// @return Whether each ForEach's and Defer's measurement in @p steps, a well-formed body, is what a walk
///         finds without it: its extent unmade (0) or its body's length up to its end, and its section's
///         return unmade (SectionReturn::Unknown) or whether a step of the section names
///         FunctionLabel::Resume.
[[nodiscard]] constexpr bool isMeasuredAlike(std::span<ExpansionStep const> steps) noexcept
{
    for (auto const position: std::views::iota(std::size_t { 0 }, steps.size()))
    {
        auto const& step = steps[position];
        if (step.kind != ExpansionStepKind::ForEach && step.kind != ExpansionStepKind::Defer)
            continue;
        auto const rest = steps.subspan(position + 1);
        auto const end = step.kind == ExpansionStepKind::Defer ? ExpansionStepKind::EndDefer
                                                               : ExpansionStepKind::EndForEach;
        auto const scanned =
            static_cast<std::size_t>(std::ranges::find(rest, end, &ExpansionStep::kind) - rest.begin());
        if (step.extent != 0 && step.extent != scanned)
            return false;
        if (step.kind == ExpansionStepKind::Defer && step.sectionReturn != SectionReturn::Unknown
            && (step.sectionReturn == SectionReturn::Resumes)
                   != namesFunctionLabel(rest.first(scanned), FunctionLabel::Resume))
            return false;
    }
    return true;
}

/// @return @p steps, measured (measure()).
template <std::size_t Count>
[[nodiscard]] consteval std::array<ExpansionStep, Count> measured(
    std::array<ExpansionStep, Count> steps) noexcept
{
    measure(steps);
    return steps;
}

/// The spelling of a body's steps.
namespace expansion
{
    /// The operand @p slot.
    consteval ExpansionOperand slot(ExpansionSlot slot) noexcept
    {
        return { .slot = slot };
    }

    /// The immediate @p value.
    consteval ExpansionOperand imm(int32_t value) noexcept
    {
        return { .slot = ExpansionSlot::Immediate, .value = value };
    }

    /// The target's table immediate @p which.
    consteval ExpansionOperand tableImmediate(int32_t which) noexcept
    {
        return { .slot = ExpansionSlot::TableImmediate, .value = which };
    }

    /// The target's table operand @p which (ExpansionSlot::TableOperand).
    consteval ExpansionOperand tableOperand(int32_t which) noexcept
    {
        return { .slot = ExpansionSlot::TableOperand, .value = which };
    }

    /// The branch's label.
    consteval ExpansionOperand label() noexcept
    {
        return { .slot = ExpansionSlot::Label };
    }

    /// Operand @p position of the pseudo-instruction's operands (a variadic tail's).
    consteval ExpansionOperand operandList(int32_t position) noexcept
    {
        return { .slot = ExpansionSlot::OperandList, .value = position };
    }

    /// The register of @p role, its @p index th.
    consteval ExpansionOperand role(ExpansionRole role, uint8_t index = 0) noexcept
    {
        return { .slot = ExpansionSlot::Role, .value = std::to_underlying(role), .index = index };
    }

    /// The frame quantity @p quantity.
    consteval ExpansionOperand frameValue(FrameQuantity quantity) noexcept
    {
        return { .slot = ExpansionSlot::FrameValue, .value = std::to_underlying(quantity) };
    }

    /// The displacement of the execution-state field @p field.
    consteval ExpansionOperand stateField(StateField field) noexcept
    {
        return { .slot = ExpansionSlot::StateField, .value = std::to_underlying(field) };
    }

    /// The physical General register numbered @p number.
    consteval ExpansionOperand physical(int32_t number) noexcept
    {
        return { .slot = ExpansionSlot::Physical, .value = number };
    }

    /// The memory operand where the enclosing ForEach's element is kept.
    consteval ExpansionOperand elementAddress() noexcept
    {
        return { .slot = ExpansionSlot::ElementAddress };
    }

    /// The part @p part of the enclosing ForEach's element (ExpansionElement::part): a pair's second register
    /// for 1, a routine parameter's register, cell or stack slot.
    consteval ExpansionOperand element(int32_t part = 0) noexcept
    {
        return { .slot = ExpansionSlot::Element, .value = part };
    }

    /// The function label @p label, of argument @p index: a branch's target.
    consteval ExpansionOperand functionLabel(FunctionLabel label, uint8_t index = 0) noexcept
    {
        return { .slot = ExpansionSlot::FunctionLabel, .value = std::to_underlying(label), .index = index };
    }

    /// The memory operand at the execution state's register and the displacement of @p field.
    constexpr ExpansionOperand stateAddress(StateField field) noexcept
    {
        return { .slot = ExpansionSlot::StateAddress, .value = std::to_underlying(field) };
    }

    /// The memory operand at the register of @p base and the displacement of @p quantity.
    constexpr ExpansionOperand frameAddress(ExpansionRole base, FrameQuantity quantity) noexcept
    {
        return { .slot = ExpansionSlot::FrameAddress,
                 .value = std::to_underlying(quantity),
                 .index = std::to_underlying(base) };
    }

    /// The instruction @p form of @p operands, doing @p access to memory.
    consteval ExpansionStep instruction(uint16_t form,
                                        std::initializer_list<ExpansionOperand> operands,
                                        ExpansionAccess access = ExpansionAccess::None) noexcept
    {
        auto step = ExpansionStep { .kind = ExpansionStepKind::Instruction,
                                    .form = form,
                                    .count = static_cast<uint8_t>(operands.size()),
                                    .access = access };
        auto position = std::size_t { 0 };
        for (auto const& operand: operands)
            if (position < MaxExpansionOperands)
                step.operands[position++] = operand;
        return step;
    }

    /// The branch @p form of @p operands (label() among them) to the local label @p target.
    consteval ExpansionStep branchTo(uint16_t form,
                                     std::initializer_list<ExpansionOperand> operands,
                                     uint8_t target) noexcept
    {
        auto step = instruction(form, operands);
        step.kind = ExpansionStepKind::BranchTo;
        step.label = target;
        return step;
    }

    /// The local label @p target bound here.
    consteval ExpansionStep bind(uint8_t target) noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::Bind, .label = target };
    }

    /// A loop over @p iteration's elements, up to the next endForEach().
    consteval ExpansionStep forEach(ExpansionIteration iteration) noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::ForEach, .iteration = iteration };
    }

    /// The end of the open forEach().
    consteval ExpansionStep endForEach() noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::EndForEach };
    }

    /// An out-of-line section placed in @p order, entered at the local label @p entry, up to the next
    /// endDefer().
    consteval ExpansionStep defer(DeferredOrder order, uint8_t entry) noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::Defer, .label = entry, .order = order };
    }

    /// An out-of-line section placed in @p order, entered at the local label @p entry, up to the next
    /// endDefer(), which rejoins the body's labels @p rejoins (FunctionLabel::Rejoin k names the k-th).
    consteval ExpansionStep deferRejoining(DeferredOrder order,
                                           uint8_t entry,
                                           std::initializer_list<uint8_t> rejoins) noexcept
    {
        auto step = defer(order, entry);
        for (auto const rejoin: rejoins)
            if (step.count < MaxExpansionOperands)
                step.operands[step.count++] =
                    ExpansionOperand { .slot = ExpansionSlot::Label, .value = rejoin };
        return step;
    }

    /// The end of the open defer().
    consteval ExpansionStep endDefer() noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::EndDefer };
    }

    /// The branch @p form of @p operands, a functionLabel() among them, to that function label.
    consteval ExpansionStep branchToFunction(uint16_t form,
                                             std::initializer_list<ExpansionOperand> operands) noexcept
    {
        auto step = instruction(form, operands);
        step.kind = ExpansionStepKind::BranchTo;
        return step;
    }

    /// The record @p record of the code here, of @p operands.
    consteval ExpansionStep record(ExpansionRecord record,
                                   std::initializer_list<ExpansionOperand> operands = {}) noexcept
    {
        auto step = instruction(std::to_underlying(record), operands);
        step.kind = ExpansionStepKind::Record;
        return step;
    }

    /// A call of the runtime stub numbered @p stub (a RuntimeStub), its words @p operands.
    consteval ExpansionStep stubCall(uint16_t stub,
                                     std::initializer_list<ExpansionOperand> operands = {}) noexcept
    {
        auto step = instruction(stub, operands, ExpansionAccess::Memory);
        step.kind = ExpansionStepKind::StubCall;
        return step;
    }

    /// The function label @p label (FunctionLabel) bound here: one the target hands its body, which binds it.
    consteval ExpansionStep bindFunction(FunctionLabel label, uint8_t index = 0) noexcept
    {
        auto step = ExpansionStep { .kind = ExpansionStepKind::Bind, .count = 1 };
        step.operands[0] = functionLabel(label, index);
        return step;
    }

    /// The Resume of every section deferred so far, bound here.
    consteval ExpansionStep bindResume() noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::BindResume };
    }

    /// The code row @p code, emitted as it is.
    consteval ExpansionStep emitCode(ExpansionCode code) noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::EmitCode, .form = std::to_underlying(code) };
    }

    /// @p step, emitted only where every fact of @p facts holds (and its own `when`).
    consteval ExpansionStep when(ExpansionFacts facts, ExpansionStep step) noexcept
    {
        step.when = step.when.unitedWith(facts);
        return step;
    }

    /// @p step, emitted only where no fact of @p facts holds (nor of its own `unless`).
    consteval ExpansionStep unless(ExpansionFacts facts, ExpansionStep step) noexcept
    {
        step.unless = step.unless.unitedWith(facts);
        return step;
    }
} // namespace expansion

} // namespace isoline::compiler::machine
