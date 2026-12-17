// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's machine opcodes: what a MachineInstruction's opcode names on this target. The first MnemonicCount
// are the encoding table's rows, one instruction form each, whose operand constraints follow from the row:
// its explicit operands in its form's order, then the fixed registers it reads or writes without naming them
// (div's rdx:rax, a shift's cl), each a register operand fixed to its register. The stack pointer a push,
// pop, call or ret moves is no operand: no instruction of a function's body moves it (FrameLayout).
//
// The rest are pseudo-instructions: what the encoder expands into encoding rows once registers and the frame
// are known (Lowering.hpp), because they need code out of line (a trap site, a poll's slow path, a call's
// host path, a jump table) or the frame (an incoming stack argument, the return's epilogue). A call's rows
// hold one position per argument register of its convention, in the convention's order (a call that passes
// fewer puts an Immediate in the others, a position whose row is not read), then one clobber position, which
// takes a ClobberOperand naming the convention (every register its row does not preserve,
// forEachClobbered()), then a definition fixed to each result register of the convention (General, then
// Float), an Immediate where the call has no result in it. So every call's constraints are static rows,
// whatever it passes, and its clobbers cost one operand, not one per register.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>

#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

namespace isoline::compiler::x86_64
{

/// x86-64's pseudo-instructions, each expanded by the encoder (Lowering.hpp). Their operands, by position,
/// are PseudoConstraints' rows.
enum class Pseudo : uint8_t
{
    Branch,              ///< Terminator: on a General Use, to its first label if non-zero, else its second.
    CompareBranch,       ///< Terminator: cmp (an Immediate naming the form) of a Use and a Use or an
                         ///< Immediate, then on a condition (an Immediate) to the first label, else the
                         ///< second.
    FloatCompareBranch,  ///< Terminator: CompareBranch's, of two Float Uses: ucomiss or ucomisd, then the
                         ///< condition.
    Switch,              ///< Terminator: on an I32 Use, through a jump table to one of its labels (the
                         ///< fallback first), two Early scratch registers, the count, the SwitchGuard.
    Return,              ///< Terminator: the epilogue and ret, reading the internal result registers, then
                         ///< the function's own stack-argument bytes (an Immediate), which ret pops.
    Trap,                ///< Terminator: jumps to a trap site of its code (an Immediate); a last Use is
                         ///< the step countdown the site stores first (Writer::trapsStore()), as for the
                         ///< next two.
    TrapIf,              ///< On a condition (an Immediate), jumps to a trap site of its code.
    TrapIfSubject,       ///< TrapIf, the site also storing its Use as the trap's subject, zero-extended.
    TrapIfPending,       ///< On a condition, leaves through the trap exit: a stub left its Abrupt pending.
    LoadIncomingGeneral, ///< Defines a General register from an incoming stack argument (its offset).
    LoadIncomingFloat,   ///< Defines a Float register from an incoming stack argument (its offset).
    LoadIncomingVector,  ///< Defines a Float register from an incoming V128 stack argument's 16 bytes.
    Poll,                ///< The poll fast path on its countdown (a UseDef), the slow path out of line.
    /// Poll without the interrupt flag's test: a loop back edge a callee's entry poll covers
    /// (translation/BackEdgePolls.hpp).
    PollCountdown,
    PollStored,     ///< The poll fast path on the stored countdown, the slow path out of line.
    CallDirect,     ///< A call of a function of the module, by its code index, the bytes of stack
                    ///< arguments it pops, which the caller subtracts again, and its ContextOnReturn,
                    ///< which decides the context reload after it (Immediates).
    CallDispatched, ///< A call through a dispatch row (r10): compiled code, or the host-call path, which
                    ///< reads the function address from the row.
    CallStub,       ///< A call of a runtime stub, by its row (an Immediate), under the host
                    ///< convention.
    RestoreInstanceContext, ///< r14 from its Use, after a call that may have set another instance's.
    /// memory.copy of operands below 2^32: its destination and source memory (Immediates), the function's
    /// constant 0 its clamps read (a ConstantOperand; an Immediate without the Spectre guard), its offset
    /// span (an Immediate, copyOffsetSpanOf() of the smaller declared minimum, 0 for none), then
    /// its destination (r10), source (r11) and count (rax), the host convention's clobbers. A copy of one
    /// granule within both memories, a step left and no interrupt raised copies through
    /// ExecutionState::copyBytes inline; every other goes out of line, through copyStored.
    CopyMemory,
    /// memory.copy of operands below 2^32 of which either memory is shared: CopyMemory's operands and checks,
    /// then two Defs fixed to rdi and rsi, which rep movsb takes (Windows x64 keeps them across a call, so
    /// its clobbers do not cover them). A copy of one granule within both memories, a step left and no
    /// interrupt raised copies by rep movsb inline, or, where its destination overlaps its source's end,
    /// through ExecutionState::sharedCopyBytes, the vector kernel, from the end down; every other goes out of
    /// line, through sharedCopyStored. memmove's bytes could race another thread's access; rep movsb's and
    /// the kernel's are the machine's own (D5).
    SharedCopyMemory,
    /// memory.fill of operands below 2^32 of an unshared memory: its memory (an Immediate), the function's
    /// constant 0 its clamp reads (CopyMemory's), its offset span (copyOffsetSpanOf() of its declared
    /// minimum, 0 for none), then its destination (r10), value (r11) and count (rax), the host convention's
    /// clobbers. A fill of one granule within the memory, a step left and no interrupt raised fills through
    /// ExecutionState::fillBytes inline; every other goes out of line, through fillStored.
    FillMemory,
    /// memory.fill of operands below 2^32 of a shared memory: FillMemory's operands and checks, filling
    /// through ExecutionState::sharedFillBytes, the fill kernel (D5), and out of line through
    /// sharedFillStored.
    SharedFillMemory,
    /// An atomic and, or or xor whose result is read (atomicLoop()): its binary::AtomicOperation and its
    /// access's size (Immediates), the access's memory operand, the operand (a Use), what the bytes held (a
    /// UseDef fixed to rax: loaded before, the result after), and a scratch register (Early) the new value
    /// is made in.
    AtomicLoop,
    /// Terminator: a tail call of a function of the module (P5b Decision D7): its code index, its TailJump,
    /// the function's own stack-argument bytes and the callee's (Immediates), then a Wasm call's arguments
    /// and clobbers, no result. Its stack arguments wait in the outgoing area, which it moves above the frame
    /// link before the canonical epilogue and the jump.
    TailCallDirect,
    /// Terminator: a tail call through a dispatch row: the row (r10), the two areas' bytes (Immediates), the
    /// arguments and clobbers, then the signature (CallDispatched's trailing Immediates). Compiled code takes
    /// r14 from the row and is jumped to; a host function (its row's code null) is called out of line, by the
    /// function address its row holds, then the function returns its results.
    TailCallDispatched,
    /// The function's entry, first in its entry block, read by the prologue (enterFrame()), which expands it
    /// before the frame is allocated: whether the FunctionEntry poll runs (an Immediate, 0 or 1), whether the
    /// frame is charged (0 or 1), and its cost. It emits nothing where it stands.
    Entry,
    /// Terminator: after a throw's stub call (P5b Decision D15), its status (a Use fixed to rax): Resume
    /// through the resume sequence to the landing pad the unwinder chose, anything else through the pending
    /// exit. A throw never goes on past its stub.
    ThrowExit,
    /// A V128 constant of the module's pool (P5b Decision D11) into its Def: its low and high 64 bits
    /// (Immediates), loaded RIP-relative (movdqu, vmovdqu under VEX) from the pool's entry, which the
    /// Compiler emits after the module's functions as data.
    LoadVectorConstant,
};

/// The last Pseudo enumerator.
inline constexpr auto LastPseudo = Pseudo::LoadVectorConstant;

/// How a tail call reaches its callee (P5b Decision D7): its TailCallDirect's second Immediate.
enum class TailJump : uint8_t
{
    /// jmp rel32 to another function of the module: past the function's own range, which Windows x64's
    /// unwinder reads as an epilogue's end.
    Relative,
    /// rex.w jmp r11: a dispatch row's code, or the function's own entry, which a jmp rel32 inside its own
    /// range would not reach as an epilogue.
    Register,
};

/// A tail call's pending release where it has none: its function's frame was released before it.
inline constexpr auto NoPendingRelease = int64_t { -1 };

/// TailCallDirect's leading operands: the code index, its TailJump, the function's and the callee's
/// stack-argument bytes, and the frame cost left to the callee's tail entry to release, NoPendingRelease for
/// none.
inline constexpr auto TailDirectLead = std::size_t { 5 };

/// CallDispatched's leading operands: the row.
inline constexpr auto DispatchedLead = std::size_t { 1 };

/// TailCallDispatched's leading operands: the row, the two areas' bytes, and the pending release.
inline constexpr auto TailDispatchedLead = std::size_t { 4 };

/// How many of a tail call's leading operands name its callee, before the two areas' bytes and the release:
/// the code index and the TailJump of a TailCallDirect, the row of a TailCallDispatched.
/// @param lead The tail call's leading operands (TailDirectLead, TailDispatchedLead).
/// @return Them, less the two areas' bytes and the release.
[[nodiscard]] constexpr std::size_t tailCalleeOperands(std::size_t lead) noexcept
{
    return lead - 3;
}

/// How many pseudo-instructions there are.
inline constexpr auto PseudoCount = static_cast<std::size_t>(LastPseudo) + 1;

/// How many machine opcodes x86-64 has: every encoding row, then every pseudo-instruction.
inline constexpr auto MachineOpcodeCount = MnemonicCount + PseudoCount;

/// The machine opcode of @p mnemonic.
[[nodiscard]] constexpr uint16_t opcodeOf(Mnemonic mnemonic) noexcept
{
    return static_cast<uint16_t>(mnemonic);
}

/// The machine opcode of @p pseudo.
[[nodiscard]] constexpr uint16_t opcodeOf(Pseudo pseudo) noexcept
{
    return static_cast<uint16_t>(MnemonicCount + static_cast<std::size_t>(pseudo));
}

/// The encoding row @p opcode names; none for a pseudo-instruction.
[[nodiscard]] constexpr std::optional<Mnemonic> mnemonicOf(uint16_t opcode) noexcept
{
    if (opcode >= MnemonicCount)
        return std::nullopt;
    return static_cast<Mnemonic>(opcode);
}

/// The pseudo-instruction @p opcode names; none for an encoding row or past the last opcode.
[[nodiscard]] constexpr std::optional<Pseudo> pseudoOf(uint16_t opcode) noexcept
{
    if (opcode < MnemonicCount || opcode >= MachineOpcodeCount)
        return std::nullopt;
    return static_cast<Pseudo>(opcode - MnemonicCount);
}

/// The most operands an encoding row's machine instruction has: four explicit (a VEX blend's), or three
/// explicit and two implicit (div's).
inline constexpr auto MaximumMnemonicOperands = std::size_t { 5 };

/// An encoding row's operand constraints, by machine operand position.
struct MnemonicConstraints
{
    std::array<machine::OperandConstraint, MaximumMnemonicOperands> rows {}; ///< The first count used.
    uint8_t count = 0;                                                       ///< How many operands.
};

/// The register class of an explicit operand of @p kind.
[[nodiscard]] constexpr machine::RegisterClass registerClassOf(OperandKind kind) noexcept
{
    return kind == OperandKind::Vector ? machine::RegisterClass::Float : machine::RegisterClass::General;
}

/// What a memory slot of @p kind allows: any memory operand, or one proven 16-byte aligned (M128A).
[[nodiscard]] constexpr machine::AllowsMemory allowedMemoryOf(OperandKind kind) noexcept
{
    return kind == OperandKind::Memory128Aligned ? machine::AllowsMemory::Aligned16
                                                 : machine::AllowsMemory::Yes;
}

/// The registers an explicit register operand of @p kind in @p row may take (P5b D26): an XMM one of a row
/// without an EVEX form only xmm0 to xmm15, which is all its encoding names; any other, its whole class.
[[nodiscard]] constexpr machine::RegisterSubset registerSubsetOf(EncodingRow const& row,
                                                                 OperandKind kind) noexcept
{
    return kind == OperandKind::Vector && !hasEvexForm(row) ? machine::RegisterSubset::Low16
                                                            : machine::RegisterSubset::All;
}

/// The constraints of @p row's machine instruction where it is encoded as @p encoded, a row of the same
/// operands (the VEX form an Assembler emits a legacy form as, P5b D10): each explicit register its role and
/// class (an XMM one within the registers @p encoded names, registerSubsetOf()), a memory operand a
/// memory-capable Use (one proven aligned where the slot is M128A), an immediate, condition or label a row
/// that is not read; then each implicit register but the stack pointer, fixed to it.
[[nodiscard]] constexpr MnemonicConstraints constraintsOf(EncodingRow const& row,
                                                          EncodingRow const& encoded) noexcept
{
    auto constraints = MnemonicConstraints {};
    for (auto const& slot: row.slots)
    {
        if (slot.placement == Placement::Implicit && slot.fixed == physical(Gpr::Rsp))
            continue;
        auto& constraint = constraints.rows[constraints.count++];
        if (slot.placement == Placement::Implicit)
            constraint = machine::OperandConstraint { .role = slot.role,
                                                      .registerClass = slot.fixed->registerClass,
                                                      .fixed = slot.fixed->number };
        else if (isRegisterKind(slot.kind))
            constraint = machine::OperandConstraint { .role = slot.role,
                                                      .registerClass = registerClassOf(slot.kind),
                                                      .subset = registerSubsetOf(encoded, slot.kind) };
        else if (isMemoryKind(slot.kind))
            constraint = machine::OperandConstraint { .role = machine::OperandRole::Use,
                                                      .registerClass = machine::RegisterClass::General,
                                                      .memory = allowedMemoryOf(slot.kind) };
    }
    return constraints;
}

/// The constraints of @p row's machine instruction, encoded as itself (constraintsOf(row, row)).
[[nodiscard]] constexpr MnemonicConstraints constraintsOf(EncodingRow const& row) noexcept
{
    return constraintsOf(row, row);
}

/// Every encoding row's constraints, in Mnemonic order.
inline constexpr auto MnemonicConstraintTable = [] {
    auto table = std::array<MnemonicConstraints, MnemonicCount> {};
    for (auto const& row: EncodingTable)
        table[static_cast<std::size_t>(row.mnemonic)] = constraintsOf(row);
    return table;
}();

/// The constraints of @p mnemonic's machine instruction.
[[nodiscard]] constexpr std::span<machine::OperandConstraint const> constraintsOf(Mnemonic mnemonic) noexcept
{
    auto const& constraints = MnemonicConstraintTable[static_cast<std::size_t>(mnemonic)];
    return std::span { constraints.rows }.first(constraints.count);
}

/// The kind of spill or stack slot a value occupies: what decides its load and store (P5b Decision D4).
enum class SlotClass : uint8_t
{
    General, ///< An integer, pointer or Ref word: an 8-byte slot.
    Float,   ///< An F32 or F64 in an 8-byte slot.
    Vector,  ///< A V128 in a 16-byte slot.
};

/// The last SlotClass enumerator.
inline constexpr auto LastSlotClass = SlotClass::Vector;

/// What a SlotClass loads and stores with.
struct SlotMoveRow
{
    SlotClass slot;      ///< The slot class this row describes.
    Mnemonic load;       ///< Loads a register from a slot of this class.
    Mnemonic store;      ///< Stores a register to a slot of this class.
    Pseudo loadIncoming; ///< Loads a register from an incoming stack argument of this class.
    /// Loads one of xmm16 to xmm31 (P5b D26): a form with an EVEX one, which the encoder takes for them.
    Mnemonic upperLoad;
    Mnemonic upperStore; ///< Stores one of xmm16 to xmm31: a form with an EVEX one.
};

/// One row per SlotClass, indexed by it. A General register is never an upper one: its upper forms are its
/// own.
inline constexpr auto SlotMoveTable = std::to_array<SlotMoveRow>({
    { .slot = SlotClass::General,
      .load = Mnemonic::Mov64RM,
      .store = Mnemonic::Mov64MR,
      .loadIncoming = Pseudo::LoadIncomingGeneral,
      .upperLoad = Mnemonic::Mov64RM,
      .upperStore = Mnemonic::Mov64MR },
    { .slot = SlotClass::Float,
      .load = Mnemonic::MovsdRM,
      .store = Mnemonic::MovsdMR,
      .loadIncoming = Pseudo::LoadIncomingFloat,
      .upperLoad = Mnemonic::VmovsdRM,
      .upperStore = Mnemonic::VmovsdMR },
    { .slot = SlotClass::Vector,
      .load = Mnemonic::MovupsRM,
      .store = Mnemonic::MovupsMR,
      .loadIncoming = Pseudo::LoadIncomingVector,
      .upperLoad = Mnemonic::VmovupsRM,
      .upperStore = Mnemonic::VmovupsMR },
});

static_assert(
    [] {
        // Whether @p form names any XMM operand it has past xmm15: it has none, or an EVEX form.
        auto const namesUpper = [](Mnemonic form) {
            return hasEvexForm(encodingRow(form))
                   || std::ranges::none_of(encodingRow(form).slots, [](OperandSlot const& slot) {
                          return slot.kind == OperandKind::Vector;
                      });
        };
        for (auto const index: std::views::iota(std::size_t { 0 }, SlotMoveTable.size()))
        {
            auto const& row = SlotMoveTable[index];
            if (static_cast<std::size_t>(row.slot) != index || !namesUpper(row.upperLoad)
                || !namesUpper(row.upperStore))
                return false;
        }
        return SlotMoveTable.size() == static_cast<std::size_t>(LastSlotClass) + 1;
    }(),
    "SlotMoveTable must hold one row per SlotClass, in enumerator order, its upper forms naming xmm16 to "
    "xmm31");

/// The slot class of a value of @p width in a register of @p registerClass.
/// @param width The value's width.
/// @param registerClass The value's register class.
/// @return Vector for a vector, else Float for the Float class, else General.
[[nodiscard]] constexpr SlotClass slotClassOf(machine::ValueWidth width,
                                              machine::RegisterClass registerClass) noexcept
{
    if (width == machine::ValueWidth::Vector)
        return SlotClass::Vector;
    if (registerClass == machine::RegisterClass::Float)
        return SlotClass::Float;
    return SlotClass::General;
}

/// The slot class a LoadIncoming pseudo loads.
/// @param pseudo A LoadIncoming pseudo.
/// @return The slot class it loads; General for any other pseudo.
[[nodiscard]] constexpr SlotClass slotClassOf(Pseudo pseudo) noexcept
{
    switch (pseudo)
    {
        case Pseudo::LoadIncomingVector: return SlotClass::Vector;
        case Pseudo::LoadIncomingFloat: return SlotClass::Float;
        default: return SlotClass::General;
    }
}

/// The row of @p slot in SlotMoveTable.
/// @param slot The slot class.
/// @return Its row.
[[nodiscard]] constexpr SlotMoveRow const& slotMoveOf(SlotClass slot) noexcept
{
    return SlotMoveTable[static_cast<std::size_t>(slot)];
}

/// Whether @p reg is one of xmm16 to xmm31, which EVEX alone names (P5b D24).
[[nodiscard]] constexpr bool isUpperVector(machine::PhysicalRegister reg) noexcept
{
    return reg.registerClass == machine::RegisterClass::Float && reg.number >= RegistersPerFile;
}

/// The load of @p reg from a slot of @p slot: the row's, or its upper form for one of xmm16 to xmm31.
[[nodiscard]] constexpr Mnemonic slotLoadOf(SlotClass slot, machine::PhysicalRegister reg) noexcept
{
    return isUpperVector(reg) ? slotMoveOf(slot).upperLoad : slotMoveOf(slot).load;
}

/// The store of @p reg to a slot of @p slot: the row's, or its upper form for one of xmm16 to xmm31.
[[nodiscard]] constexpr Mnemonic slotStoreOf(SlotClass slot, machine::PhysicalRegister reg) noexcept
{
    return isUpperVector(reg) ? slotMoveOf(slot).upperStore : slotMoveOf(slot).store;
}

namespace detail
{
    /// A row at a position that is not read: an Immediate's or a label's.
    inline constexpr auto NotRead = machine::OperandConstraint {};

    /// A General operand of @p role.
    constexpr machine::OperandConstraint general(machine::OperandRole role) noexcept
    {
        return machine::OperandConstraint { .role = role, .registerClass = machine::RegisterClass::General };
    }

    /// A Float operand of @p role in xmm0 to xmm15: a pseudo-instruction's whose expansion names it in a form
    /// without an EVEX one (P5b D26).
    constexpr machine::OperandConstraint lowFloat(machine::OperandRole role) noexcept
    {
        return machine::OperandConstraint { .role = role,
                                            .registerClass = machine::RegisterClass::Float,
                                            .subset = machine::RegisterSubset::Low16 };
    }

    /// An operand of @p role fixed to @p reg.
    constexpr machine::OperandConstraint fixedTo(machine::OperandRole role,
                                                 machine::PhysicalRegister reg) noexcept
    {
        return machine::OperandConstraint { .role = role,
                                            .registerClass = reg.registerClass,
                                            .fixed = reg.number };
    }

    /// The row of a call's clobber position: it takes a ClobberOperand.
    inline constexpr auto ClobberRow = machine::OperandConstraint { .role = machine::OperandRole::Clobber };

    /// Whether a call's rows give its convention's argument or result registers positions.
    enum class Positions : uint8_t
    {
        None, ///< None: a poll passes nothing and returns nothing.
        Each, ///< One per register of the row, General then Float.
    };

    /// The rows of an instruction of @p lead leading rows, then a fixed Use per argument register of @p row
    /// (General, then Float) when @p arguments says so, then the clobber row, then a fixed Def per result
    /// register of @p row (General, then Float) when @p results says so.
    template <std::size_t Count, std::size_t Lead>
    constexpr std::array<machine::OperandConstraint, Count> callRows(
        std::array<machine::OperandConstraint, Lead> const& lead,
        machine::ConventionRow const& row,
        Positions arguments,
        Positions results) noexcept
    {
        auto rows = std::array<machine::OperandConstraint, Count> {};
        auto next = std::size_t { 0 };
        for (auto const& constraint: lead)
            rows[next++] = constraint;
        if (arguments == Positions::Each)
            for (auto const files: { row.integerArguments, row.floatArguments })
                for (auto const reg: files)
                    rows[next++] = fixedTo(machine::OperandRole::Use, reg);
        rows[next++] = ClobberRow;
        if (results == Positions::Each)
            for (auto const files: { row.integerResults, row.floatResults })
                for (auto const reg: files)
                    rows[next++] = fixedTo(machine::OperandRole::Def, reg);
        return rows;
    }

    /// How many argument registers @p row has, both classes.
    constexpr std::size_t argumentCount(machine::ConventionRow const& row) noexcept
    {
        return row.integerArguments.size() + row.floatArguments.size();
    }

    /// How many result registers @p row has, both classes.
    constexpr std::size_t resultCount(machine::ConventionRow const& row) noexcept
    {
        return row.integerResults.size() + row.floatResults.size();
    }
} // namespace detail

/// Where a call's operands lie, by position: the leading operands, then one per argument register of its
/// convention (General, then Float), then its clobber set, then one per result register of its convention
/// (General, then Float).
struct CallLayout
{
    std::size_t lead = 0;      ///< How many leading operands (the target, or the row).
    std::size_t arguments = 0; ///< How many argument positions follow them.
    std::size_t results = 0;   ///< How many result positions follow the clobber set.

    /// The position of argument register @p index (General first, then Float).
    [[nodiscard]] constexpr std::size_t argument(std::size_t index) const noexcept { return lead + index; }

    /// The position of the clobber set.
    [[nodiscard]] constexpr std::size_t clobber() const noexcept { return lead + arguments; }

    /// The position of result register @p index (General first, then Float).
    [[nodiscard]] constexpr std::size_t result(std::size_t index) const noexcept
    {
        return lead + arguments + 1 + index;
    }

    /// How many operands the call has before any trailing Immediates.
    [[nodiscard]] constexpr std::size_t size() const noexcept { return lead + arguments + 1 + results; }
};

/// The position of @p reg among @p row's result registers (General, then Float); none when it is not one.
[[nodiscard]] constexpr std::optional<std::size_t> resultIndexOf(machine::ConventionRow const& row,
                                                                 machine::PhysicalRegister reg) noexcept
{
    auto index = std::size_t { 0 };
    for (auto const files: { row.integerResults, row.floatResults })
        for (auto const candidate: files)
        {
            if (candidate == reg)
                return index;
            ++index;
        }
    return std::nullopt;
}

/// The pseudo-instructions' rows when the host convention is @p Host.
template <machine::ConventionRow const& Host>
struct PseudoConstraints
{
    /// A Wasm call's layout: its leading operands, the internal convention's arguments and clobbers.
    static constexpr auto wasmCall(std::size_t lead) noexcept
    {
        return CallLayout { .lead = lead,
                            .arguments = detail::argumentCount(WasmInternalConvention),
                            .results = detail::resultCount(WasmInternalConvention) };
    }

    /// CallDirect's layout: the code index, the bytes it pops and the callee's ContextOnReturn, then a Wasm
    /// call's.
    static constexpr auto DirectLayout = wasmCall(3);
    /// A Wasm tail call's layout: its leading operands, the internal convention's arguments and clobbers, no
    /// result (the callee returns to the caller's caller).
    static constexpr auto tailCall(std::size_t lead) noexcept
    {
        return CallLayout { .lead = lead,
                            .arguments = detail::argumentCount(WasmInternalConvention),
                            .results = 0 };
    }
    /// TailCallDirect's layout.
    static constexpr auto TailDirectLayout = tailCall(TailDirectLead);
    /// TailCallDispatched's layout.
    static constexpr auto TailDispatchedLayout = tailCall(TailDispatchedLead);
    /// CallDispatched's layout: the row (r10), then a Wasm call's.
    static constexpr auto DispatchedLayout = wasmCall(DispatchedLead);
    /// CallStub's layout: the stub, the host convention's General arguments, its clobbers, its General
    /// results.
    static constexpr auto StubLayout = CallLayout { .lead = 1,
                                                    .arguments = Host.integerArguments.size(),
                                                    .results = Host.integerResults.size() };
    /// Poll's layout: its countdown, the interrupt flag's address and its site, the host convention's
    /// clobbers.
    static constexpr auto PollLayout = CallLayout { .lead = 3, .arguments = 0, .results = 0 };
    /// PollCountdown's layout: its countdown and its site, the host convention's clobbers.
    static constexpr auto PollCountdownLayout = CallLayout { .lead = 2, .arguments = 0, .results = 0 };
    /// PollStored's layout: its site, the host convention's clobbers.
    static constexpr auto PollStoredLayout = CallLayout { .lead = 1, .arguments = 0, .results = 0 };

    static constexpr auto Branch =
        std::to_array({ detail::general(machine::OperandRole::Use), detail::NotRead, detail::NotRead });
    static constexpr auto CompareBranch = std::to_array({ detail::NotRead,
                                                          detail::NotRead,
                                                          detail::general(machine::OperandRole::Use),
                                                          detail::general(machine::OperandRole::Use),
                                                          detail::NotRead,
                                                          detail::NotRead });
    // ucomiss and ucomisd, legacy forms without a VEX one of the same operands: xmm0 to xmm15 (P5b D26).
    static constexpr auto FloatCompareBranch = std::to_array({ detail::NotRead,
                                                               detail::NotRead,
                                                               detail::lowFloat(machine::OperandRole::Use),
                                                               detail::lowFloat(machine::OperandRole::Use),
                                                               detail::NotRead,
                                                               detail::NotRead });
    static constexpr auto Switch = std::to_array({ detail::general(machine::OperandRole::Use),
                                                   detail::general(machine::OperandRole::Early),
                                                   detail::general(machine::OperandRole::Early),
                                                   detail::NotRead,
                                                   detail::NotRead,
                                                   detail::NotRead });
    static constexpr auto Return = std::to_array({
        detail::fixedTo(machine::OperandRole::Use, WasmInternalConvention.integerResults[0]),
        detail::fixedTo(machine::OperandRole::Use, WasmInternalConvention.integerResults[1]),
        detail::fixedTo(machine::OperandRole::Use, WasmInternalConvention.floatResults[0]),
        detail::fixedTo(machine::OperandRole::Use, WasmInternalConvention.floatResults[1]),
        detail::NotRead,
    });
    // A trap site's last row: the step countdown its trap path stores, when the selection named one
    // (Writer::trapsStore()); a site without it has the row's operands but that one.
    static constexpr auto Trap =
        std::to_array({ detail::NotRead, detail::general(machine::OperandRole::Use) });
    static constexpr auto TrapIf =
        std::to_array({ detail::NotRead, detail::NotRead, detail::general(machine::OperandRole::Use) });
    static constexpr auto TrapIfSubject = std::to_array({ detail::NotRead,
                                                          detail::NotRead,
                                                          detail::general(machine::OperandRole::Use),
                                                          detail::general(machine::OperandRole::Use) });
    static constexpr auto TrapIfPending = std::to_array({ detail::NotRead });
    static constexpr auto LoadIncomingGeneral =
        std::to_array({ detail::general(machine::OperandRole::Def), detail::NotRead });
    static constexpr auto LoadIncomingFloat =
        std::to_array({ machine::OperandConstraint { .role = machine::OperandRole::Def,
                                                     .registerClass = machine::RegisterClass::Float },
                        detail::NotRead });
    static constexpr auto LoadIncomingVector = LoadIncomingFloat;
    static constexpr auto Poll =
        detail::callRows<PollLayout.size()>(std::array { detail::general(machine::OperandRole::UseDef),
                                                         detail::general(machine::OperandRole::Use),
                                                         detail::NotRead },
                                            Host,
                                            detail::Positions::None,
                                            detail::Positions::None);
    static constexpr auto PollCountdown = detail::callRows<PollCountdownLayout.size()>(
        std::array { detail::general(machine::OperandRole::UseDef), detail::NotRead },
        Host,
        detail::Positions::None,
        detail::Positions::None);
    static constexpr auto PollStored = detail::callRows<PollStoredLayout.size()>(
        std::array { detail::NotRead }, Host, detail::Positions::None, detail::Positions::None);
    static constexpr auto CallDirect = detail::callRows<DirectLayout.size()>(
        std::array { detail::NotRead, detail::NotRead, detail::NotRead },
        WasmInternalConvention,
        detail::Positions::Each,
        detail::Positions::Each);
    static constexpr auto CallDispatched = detail::callRows<DispatchedLayout.size()>(
        std::array { detail::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)) },
        WasmInternalConvention,
        detail::Positions::Each,
        detail::Positions::Each);
    static constexpr auto CallStub = [] {
        auto rows = std::array<machine::OperandConstraint, StubLayout.size()> {};
        auto next = std::size_t { 0 };
        rows[next++] = detail::NotRead;
        for (auto const reg: Host.integerArguments)
            rows[next++] = detail::fixedTo(machine::OperandRole::Use, reg);
        rows[next++] = detail::ClobberRow;
        for (auto const reg: Host.integerResults)
            rows[next++] = detail::fixedTo(machine::OperandRole::Def, reg);
        return rows;
    }();
    static constexpr auto TailCallDirect = detail::callRows<TailDirectLayout.size()>(
        std::array { detail::NotRead, detail::NotRead, detail::NotRead, detail::NotRead, detail::NotRead },
        WasmInternalConvention,
        detail::Positions::Each,
        detail::Positions::None);
    // Its signature's Immediates follow its clobbers: one row past them, not read, which they all take.
    static constexpr auto TailCallDispatched = detail::callRows<TailDispatchedLayout.size() + 1>(
        std::array { detail::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)),
                     detail::NotRead,
                     detail::NotRead,
                     detail::NotRead },
        WasmInternalConvention,
        detail::Positions::Each,
        detail::Positions::None);
    static constexpr auto Entry = std::to_array({ detail::NotRead, detail::NotRead, detail::NotRead });
    static constexpr auto ThrowExit =
        std::to_array({ detail::fixedTo(machine::OperandRole::Use, Host.integerResults[0]) });
    // movdqu, pxor or pcmpeqd, whose VEX forms have no EVEX one: xmm0 to xmm15 (P5b D26).
    static constexpr auto LoadVectorConstant =
        std::to_array({ detail::lowFloat(machine::OperandRole::Def), detail::NotRead, detail::NotRead });
    static constexpr auto CopyMemory =
        std::to_array({ detail::NotRead,
                        detail::NotRead,
                        detail::NotRead,
                        detail::NotRead,
                        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)),
                        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::R11)),
                        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::Rax)),
                        detail::ClobberRow });
    static constexpr auto SharedCopyMemory = std::to_array({
        detail::NotRead,
        detail::NotRead,
        detail::NotRead,
        detail::NotRead,
        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)),
        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::R11)),
        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::Rax)),
        detail::ClobberRow,
        detail::fixedTo(machine::OperandRole::Def, physical(Gpr::Rdi)),
        detail::fixedTo(machine::OperandRole::Def, physical(Gpr::Rsi)),
    });
    static constexpr auto FillMemory =
        std::to_array({ detail::NotRead,
                        detail::NotRead,
                        detail::NotRead,
                        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)),
                        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::R11)),
                        detail::fixedTo(machine::OperandRole::Use, physical(Gpr::Rax)),
                        detail::ClobberRow });
    static constexpr auto SharedFillMemory = FillMemory;
    static constexpr auto RestoreInstanceContext =
        std::to_array({ detail::general(machine::OperandRole::Use) });
    static constexpr auto AtomicLoop =
        std::to_array({ detail::NotRead,
                        detail::NotRead,
                        machine::OperandConstraint { .role = machine::OperandRole::Use,
                                                     .registerClass = machine::RegisterClass::General,
                                                     .memory = machine::AllowsMemory::Yes },
                        detail::general(machine::OperandRole::Use),
                        detail::fixedTo(machine::OperandRole::UseDef, physical(Gpr::Rax)),
                        detail::general(machine::OperandRole::Early) });

    /// Every pseudo-instruction's rows, in Pseudo order.
    static constexpr auto Table = std::to_array<std::span<machine::OperandConstraint const>>({
        Branch,
        CompareBranch,
        FloatCompareBranch,
        Switch,
        Return,
        Trap,
        TrapIf,
        TrapIfSubject,
        TrapIfPending,
        LoadIncomingGeneral,
        LoadIncomingFloat,
        LoadIncomingVector,
        Poll,
        PollCountdown,
        PollStored,
        CallDirect,
        CallDispatched,
        CallStub,
        RestoreInstanceContext,
        CopyMemory,
        SharedCopyMemory,
        FillMemory,
        SharedFillMemory,
        AtomicLoop,
        TailCallDirect,
        TailCallDispatched,
        Entry,
        ThrowExit,
        LoadVectorConstant,
    });
    static_assert(Table.size() == PseudoCount, "PseudoConstraints::Table must hold one row per Pseudo");
};

/// The name of @p pseudo, for traces and diagnostics.
[[nodiscard]] std::string_view nameOf(Pseudo pseudo) noexcept;

} // namespace isoline::compiler::x86_64
