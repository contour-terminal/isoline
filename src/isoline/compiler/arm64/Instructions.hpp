// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's machine opcodes: what a MachineInstruction's opcode names on this target. The first MnemonicCount
// are the encoding table's rows (Encodings.def), one instruction word each; the rest are pseudo-instructions,
// which expand into rows once registers and the frame are known (Expansion.hpp). Both the branch layout
// (BranchLayout.hpp) and the encoder size and emit a pseudo through that one expansion, so the layout's
// sizes are the encoder's by construction. The selection table (Task 8) and the frame, poll and call
// lowerings (Task 9) append their pseudo-instructions here.
//
// What an opcode asks of its operands (constraintsOf()), which the machine verifier and the register
// allocator read, follows from the rows too: an encoding row's register slots give each operand its class,
// and the field it goes into its role (a destination written, a source read, a load's transfer register
// written and a store's read); a memory slot is a Use of its base. A register list (tbl's table of two) is
// fixed to RegisterListBase, and each register after its first is an operand of its own after the explicit
// ones, which the word names through the first. A pseudo-instruction's are its PseudoTable row's.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/machine/Target.hpp>

namespace isoline::compiler::arm64
{

/// arm64's pseudo-instructions, each expanded into encoding rows (Expansion.hpp, and the frame, poll and call
/// sequences of Lowering.hpp). Their operands, by position, are documented per enumerator; their constraints
/// are PseudoTable's.
enum class Pseudo : uint8_t
{
    /// A General Def, then the constant (an Immediate, its bits), then its OperandWidth (an Immediate): the
    /// steps of synthesizeConstant() (Immediates.hpp), one to four words.
    MoveConstant,
    /// The bytes to allocate below sp (an Immediate, a multiple of 16): one sub, or past ProbePageBytes the
    /// probe loop that touches every page on the way down.
    AllocateStack,
    /// The function's entry, first in its entry block, read by the prologue, which runs it before the frame
    /// is allocated: whether the FunctionEntry poll runs (an Immediate, 0 or 1), whether the frame is charged
    /// (0 or 1), and its cost; then, where the function takes stack arguments, their bytes (an Immediate),
    /// which its returns and tail calls pop (StackArgumentCleanup::Callee). It emits nothing where it stands.
    Entry,
    /// A General Def from an incoming stack argument: its offset above the caller's sp (an Immediate).
    LoadIncomingGeneral,
    /// A Float Def from an incoming stack argument: its offset above the caller's sp (an Immediate).
    LoadIncomingFloat,
    /// A V128 Def (a Float register's 16 bytes) from an incoming stack argument: its offset above the
    /// caller's sp (an Immediate).
    LoadIncomingVector,
    /// A V128 Def from the module's vector constant pool (P5b Decision D11): its low and its high 64 bits
    /// (two Immediates). Expanded as adrp x16 of the constant's page, then ldr q of its offset in it.
    LoadVectorConstant,
    /// The poll fast path on its countdown (a General UseDef) at its site (an Immediate), the slow path out
    /// of line; then the host convention's clobbers (its slow path calls a stub).
    Poll,
    /// Poll without the interrupt flag's test: the countdown (a General UseDef) tested and charged at its
    /// site (an Immediate), the same slow path out of line; then the host convention's clobbers. A loop back
    /// edge a callee's entry poll covers (translation/BackEdgePolls.hpp).
    PollCountdown,
    /// The poll fast path on the stored countdown at its site (an Immediate); then the host's clobbers.
    PollStored,
    /// On a condition (an Immediate) of the flags before it, to a trap site of its code (an Immediate); a
    /// last General Use is the step countdown the site stores first (Writer::trapsStore()), as for
    /// TrapIfSubject, TrapIfZero and Trap.
    TrapIf,
    /// TrapIf, the site also storing its General Use as the trap's subject.
    TrapIfSubject,
    /// A stub's status (a General Use, all 32 bits) other than StubSucceeded leaves through the trap exit.
    TrapIfPending,
    /// To a trap site of its code (an Immediate) when a General Use, at its OperandWidth (an Immediate), is
    /// zero: one cbz, which needs no flags (a division's zero divisor).
    TrapIfZero,
    /// TrapIfZero of a 64-bit General Use, the site also storing its second General Use as the trap's subject
    /// (TrapIfSubject's): one cbz (a table slot's null row, naming its index).
    TrapIfZeroSubject,
    /// Terminator: to a trap site of its code (an Immediate).
    Trap,
    /// Terminator: on an I32 Use, through a jump table of count + 1 entries to one of its labels: the count
    /// (an Immediate), the Spectre guard (an Immediate), the fallback's label, then each target's.
    Switch,
    /// Terminator: the epilogue and ret, reading the internal result registers: x0, x1, v0, v1 (each a Use,
    /// or an Immediate where the function returns less).
    Return,
    /// A call of a function of the module: its code index (an Immediate), then CallLayout's operands, then
    /// the bytes of its stack arguments (an Immediate) where it passes any: the callee pops them, and the
    /// call subtracts them again after it (StackArgumentCleanup::Callee).
    CallDirect,
    /// A call through a dispatch row (a Use in x9): compiled code, or the host-call path, which reads the
    /// function address from the row; then CallLayout's operands, then its signature's types as Immediates.
    CallDispatched,
    /// A call of a runtime stub, by its row (an Immediate), under the host convention: CallLayout's operands.
    CallStub,
    /// x27 from its General Use, after a call that may have set another instance's.
    RestoreInstanceContext,
    /// An atomic read-modify-write without FEAT_LSE, as one LL/SC loop expanded after register allocation
    /// (expandExclusiveLoop()), so that no spill, reload or move falls between its ldaxr and stlxr: a General
    /// Early Def (what memory held, zero-extended), the address (a General Use), the operand (a General
    /// Use), the binary::AtomicOperation and the width in bytes (Immediates), then the access, [Xn] of the
    /// address (a Memory operand, which in guard mode may fault: ldaxr and stlxr each record a site). x16
    /// holds the value stored and w17 the status: the scratch pair, which no allocation reaches.
    ExclusiveReadModifyWrite,
    /// An atomic compare-exchange without FEAT_LSE, as one LL/SC loop expanded after register allocation: a
    /// General Early Def (what memory held, zero-extended), the address, the expected and the replacement
    /// value (General Uses), the width in bytes (an Immediate), then the access, as
    /// ExclusiveReadModifyWrite's. x16 holds the expected value wrapped to the width, w17 the status; a
    /// mismatch leaves through clrex.
    ExclusiveCompareExchange,
    /// Terminator: a tail call of a function of the module (P5b Decision D7): its code index (an Immediate),
    /// then TailDirectLayout's operands, then the bytes of its stack arguments (an Immediate) where it passes
    /// any. The frame is released, the stack arguments moved to the caller's incoming area, and the callee
    /// entered by b, returning to this function's caller.
    TailCallDirect,
    /// Terminator: a tail call through a dispatch row (a Use in x9), then TailDispatchedLayout's operands,
    /// then its signature's types as Immediates (CallDispatched's): compiled code is entered through x16 once
    /// the frame is released; a host function (the row's code null) is called by the function address its
    /// row holds, then this function returns its results.
    TailCallDispatched,
    /// Terminator: after a throw's stub call (P5b Decision D15), its status (a Use in x0): Resume through the
    /// resume sequence to the landing pad the unwinder chose, anything else through the pending exit. A throw
    /// never goes on past its stub.
    ThrowExit,
};

/// The last Pseudo enumerator.
inline constexpr auto LastPseudo = Pseudo::ThrowExit;

/// How many pseudo-instructions there are.
inline constexpr auto PseudoCount = static_cast<std::size_t>(LastPseudo) + 1;

/// How many machine opcodes arm64 has: every encoding row, then every pseudo-instruction.
inline constexpr auto MachineOpcodeCount = MnemonicCount + PseudoCount;

/// The machine opcode of @p mnemonic.
[[nodiscard]] constexpr uint16_t opcodeOf(Mnemonic mnemonic) noexcept
{
    return std::to_underlying(mnemonic);
}

/// The machine opcode of @p pseudo.
[[nodiscard]] constexpr uint16_t opcodeOf(Pseudo pseudo) noexcept
{
    return static_cast<uint16_t>(MnemonicCount + std::to_underlying(pseudo));
}

/// The encoding row machine opcode @p opcode is; nullopt for a pseudo-instruction.
[[nodiscard]] constexpr std::optional<Mnemonic> mnemonicOf(uint16_t opcode) noexcept
{
    if (opcode >= MnemonicCount)
        return std::nullopt;
    return static_cast<Mnemonic>(opcode);
}

/// The pseudo-instruction machine opcode @p opcode is; nullopt for an encoding row (Require: below
/// MachineOpcodeCount).
[[nodiscard]] constexpr std::optional<Pseudo> pseudoOf(uint16_t opcode) noexcept
{
    if (opcode < MnemonicCount)
        return std::nullopt;
    return static_cast<Pseudo>(opcode - MnemonicCount);
}

static_assert(MachineOpcodeCount <= UINT16_MAX, "every machine opcode fits a MachineInstruction's opcode");

/// How many operands @p row's machine instruction has: its explicit operands, then each register of a
/// register list after its first (tbl's v<n + 1>, which the word names through v<n>), the only registers
/// arm64 reads or writes that its word does not name.
[[nodiscard]] constexpr std::size_t constrainedOperandsOf(EncodingRow const& row) noexcept
{
    auto count = row.slots.size();
    for (auto const& slot: row.slots)
        count += std::max(viewRow(slot.view).registers, uint8_t { 1 }) - std::size_t { 1 };
    return count;
}

/// The most operands an opcode's constraints describe: an encoding row's explicit operands and its register
/// list's further registers (constrainedOperandsOf()).
inline constexpr auto MaximumConstrainedOperands = MaximumExplicitOperands;

static_assert(std::ranges::all_of(EncodingTable,
                                  [](EncodingRow const& row) {
                                      return constrainedOperandsOf(row) <= MaximumConstrainedOperands;
                                  }),
              "every EncodingTable row's operands, a register list's further registers among them, must fit "
              "MaximumConstrainedOperands");

/// The register a register list's first register is fixed to: no allocator places a value in consecutive
/// registers, so a list (tbl's table of two) sits at the Float file's end, v30 and v31, each of them fixed.
inline constexpr auto RegisterListBase = physical(FloatRegister::V30);

static_assert(std::ranges::all_of(RegisterViewTable,
                                  [](RegisterViewRow const& view) {
                                      return view.registers <= 1
                                             || std::size_t { RegisterListBase.number } + view.registers
                                                    <= RegistersPerFile;
                                  }),
              "every register list must fit the Float file from RegisterListBase");

/// An opcode's operand constraints, by machine operand position.
struct OpcodeConstraints
{
    std::array<machine::OperandConstraint, MaximumConstrainedOperands> rows {}; ///< The first count used.
    uint8_t count = 0;                                                          ///< How many operands.
};

/// What @p row does with the register of its explicit operand @p operand, by the field it goes into.
[[nodiscard]] constexpr machine::OperandRole registerRoleOf(EncodingRow const& row,
                                                            std::size_t operand) noexcept
{
    switch (operandField(row, operand))
    {
        case Field::Destination:
            return row.destination == DestinationUse::Kept ? machine::OperandRole::UseDef
                                                           : machine::OperandRole::Def;
        case Field::Transfer:
        case Field::SecondTransfer:
            if (!isLoad(row))
                return machine::OperandRole::Use;
            return row.destination == DestinationUse::Kept ? machine::OperandRole::UseDef
                                                           : machine::OperandRole::Def;
        case Field::Status: return machine::OperandRole::Def;
        case Field::Comparand: return machine::OperandRole::UseDef;
        default: return machine::OperandRole::Use;
    }
}

/// What an operand slot of one OperandRole is to the machine layer.
enum class SlotKind : uint8_t
{
    Unread,  ///< An immediate, a condition or a label: a constraint row that is not read.
    General, ///< A General register, its role by its field (registerRoleOf()).
    Float,   ///< A Float register, its role by its field.
    Memory,  ///< A memory operand: a Use of its base.
};

/// One OperandRole's slot kind.
struct SlotKindRow
{
    OperandRole role; ///< The role; equal to the row's index.
    SlotKind kind;    ///< What its slot is.
};

/// Every OperandRole's slot kind, in enumerator order.
inline constexpr auto SlotKindTable = std::to_array<SlotKindRow>({
    { .role = OperandRole::GeneralOrZero, .kind = SlotKind::General },
    { .role = OperandRole::GeneralOrStack, .kind = SlotKind::General },
    { .role = OperandRole::Float, .kind = SlotKind::Float },
    { .role = OperandRole::Immediate, .kind = SlotKind::Unread },
    { .role = OperandRole::Condition, .kind = SlotKind::Unread },
    { .role = OperandRole::Label, .kind = SlotKind::Unread },
    { .role = OperandRole::Memory, .kind = SlotKind::Memory },
});

static_assert(
    [] {
        if (SlotKindTable.size() != std::to_underlying(OperandRole::Memory) + std::size_t { 1 })
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, SlotKindTable.size()))
            if (std::to_underlying(SlotKindTable[index].role) != index)
                return false;
        return true;
    }(),
    "SlotKindTable must hold one row per OperandRole, at the index of its enumerator");

/// The constraints of @p row's machine instruction, by its slots' kinds: each register slot its role and
/// class; a memory slot a memory-capable Use, whose base the instruction reads (a pre- or post-index form's
/// write-back is the prologue's and epilogue's, which the encoder emits, never the selector); an immediate,
/// condition or label a row that is not read. A register list's slot is fixed to RegisterListBase, and each
/// register after its first follows the explicit operands, fixed to the next register, in the slot's role.
[[nodiscard]] constexpr OpcodeConstraints constraintsOf(EncodingRow const& row) noexcept
{
    auto constraints = OpcodeConstraints {};
    for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
    {
        auto& constraint = constraints.rows[constraints.count++];
        auto const kind = SlotKindTable[std::to_underlying(row.slots[index].role)].kind;
        if (kind == SlotKind::Memory)
            constraint = machine::OperandConstraint { .role = machine::OperandRole::Use,
                                                      .registerClass = machine::RegisterClass::General,
                                                      .memory = machine::AllowsMemory::Yes };
        else if (kind != SlotKind::Unread)
            constraint =
                machine::OperandConstraint { .role = registerRoleOf(row, index),
                                             .registerClass = kind == SlotKind::Float
                                                                  ? machine::RegisterClass::Float
                                                                  : machine::RegisterClass::General };
        if (viewRow(row.slots[index].view).registers > 1)
            constraint.fixed = RegisterListBase.number;
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
        for (auto const offset: std::views::iota(
                 uint8_t { 1 }, std::max(viewRow(row.slots[index].view).registers, uint8_t { 1 })))
            constraints.rows[constraints.count++] =
                machine::OperandConstraint { .role = registerRoleOf(row, index),
                                             .registerClass = RegisterListBase.registerClass,
                                             .fixed =
                                                 static_cast<uint8_t>(RegisterListBase.number + offset) };
    return constraints;
}

static_assert(
    [] {
        for (auto const& row: EncodingTable)
        {
            auto const hasMemory = std::ranges::any_of(
                row.slots, [](OperandSlot const& slot) { return slot.role == OperandRole::Memory; });
            if (hasMemory && !isLoad(row) && !row.llvmTemplate.starts_with("st")
                && !row.llvmTemplate.starts_with("cas"))
                return false;
            if (!hasMemory && isLoad(row))
                return false;
        }
        return true;
    }(),
    "every EncodingTable row with a memory operand must load (ld…, swp…), store (st…) or compare and swap "
    "(cas…), and only the loads load");

/// Where a call's operands lie, by position: its leading operands, then one per argument register of its
/// convention (General, then Float when the call passes floats), the result area's pointer (x8) when its
/// convention has one, then its clobber set (one ClobberOperand naming the convention, forEachClobbered()),
/// then one per result register of its convention (General, then Float when the call returns floats), an
/// Immediate where the call has no result in it.
/// TailCallDirect's second operand where its function's frame was released before it (a tail call the
/// selector did not fold its leaveFrame into): the callee is entered at its entry, not its tail entry.
inline constexpr auto NoPendingRelease = int64_t { -1 };

struct CallLayout
{
    std::size_t lead = 0;          ///< How many leading operands (the target, the row, the address).
    std::size_t arguments = 0;     ///< How many argument positions follow them.
    std::size_t resultPointer = 0; ///< 1 where the result area's pointer has a position, else 0.
    std::size_t results = 0;       ///< How many result positions follow the clobber set.

    /// The position of argument register @p index (General first, then Float).
    [[nodiscard]] constexpr std::size_t argument(std::size_t index) const noexcept { return lead + index; }

    /// The position of the result area's pointer (Require: resultPointer is 1).
    [[nodiscard]] constexpr std::size_t pointer() const noexcept { return lead + arguments; }

    /// The position of the clobber set.
    [[nodiscard]] constexpr std::size_t clobber() const noexcept { return lead + arguments + resultPointer; }

    /// The position of result register @p index (General first, then Float).
    [[nodiscard]] constexpr std::size_t result(std::size_t index) const noexcept
    {
        return clobber() + 1 + index;
    }

    /// How many operands the call has before any trailing Immediates.
    [[nodiscard]] constexpr std::size_t size() const noexcept { return clobber() + 1 + results; }
};

namespace detail
{
    /// A row at a position that is not read: an Immediate's or a label's.
    inline constexpr auto NotRead = machine::OperandConstraint {};

    /// An operand of @p role in @p registerClass.
    constexpr machine::OperandConstraint ofClass(machine::OperandRole role,
                                                 machine::RegisterClass registerClass) noexcept
    {
        return machine::OperandConstraint { .role = role, .registerClass = registerClass };
    }

    /// A General operand of @p role.
    constexpr machine::OperandConstraint general(machine::OperandRole role) noexcept
    {
        return ofClass(role, machine::RegisterClass::General);
    }

    /// A memory operand, its registers read: an access a pseudo-instruction's expansion makes.
    inline constexpr auto MemoryRow =
        machine::OperandConstraint { .role = machine::OperandRole::Use,
                                     .registerClass = machine::RegisterClass::General,
                                     .memory = machine::AllowsMemory::Yes };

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

    /// The rows of a call laid out by @p layout: @p lead, a fixed Use per argument register of @p row
    /// (General, then Float when the layout has room for them), x8 when the layout has its position, the
    /// clobber row, then a fixed Def per result register of @p row (General, then Float when the layout has
    /// room for them).
    template <std::size_t Count, std::size_t Lead>
    constexpr std::array<machine::OperandConstraint, Count> callRows(
        CallLayout layout,
        std::array<machine::OperandConstraint, Lead> const& lead,
        machine::ConventionRow const& arguments) noexcept
    {
        auto rows = std::array<machine::OperandConstraint, Count> {};
        auto next = std::size_t { 0 };
        for (auto const& constraint: lead)
            rows[next++] = constraint;
        for (auto const reg: arguments.integerArguments)
            if (next < layout.pointer())
                rows[next++] = fixedTo(machine::OperandRole::Use, reg);
        for (auto const reg: arguments.floatArguments)
            if (next < layout.pointer())
                rows[next++] = fixedTo(machine::OperandRole::Use, reg);
        if (layout.resultPointer != 0)
            rows[next++] = fixedTo(machine::OperandRole::Use, *arguments.resultAreaPointer);
        rows[next++] = ClobberRow;
        for (auto const files: { arguments.integerResults, arguments.floatResults })
            for (auto const reg: files)
                if (next < layout.size())
                    rows[next++] = fixedTo(machine::OperandRole::Def, reg);
        return rows;
    }
} // namespace detail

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

/// Where a direct tail call whose release it leaves pending hands the callee's tail entry the live step
/// countdown (Pseudo::TailCallDirect's fourth operand), which the entry takes from there instead of loading
/// it back from the execution state, which holds it too: x14, which no internal argument passes, the epilogue
/// keeps and the move of the stack arguments leaves be.
inline constexpr auto TailCountdown = physical(GeneralRegister::X14);

/// The register a dispatched call finds its row in.
inline constexpr auto DispatchRowRegister = physical(GeneralRegister::X9);

/// The register a dispatched call's host-call path reads the function address into, from the row
/// (FunctionDispatch::address), and passes it to CallHost in.
inline constexpr auto DispatchAddressRegister = physical(GeneralRegister::X10);

/// The pseudo-instructions' operand rows: arm64's internal and host conventions are one AAPCS64 register
/// file, so a Wasm call and a stub clobber the same registers; a poll clobbers none (Safepoint).
namespace pseudoRows
{
    inline constexpr auto& Internal = ConventionRows[0];  ///< WasmInternal.
    inline constexpr auto& Host = ConventionRows[1];      ///< Aapcs64.
    inline constexpr auto& Safepoint = ConventionRows[2]; ///< A poll's.

    /// A Wasm call's layout after @p lead leading operands: every argument register, x8, the clobbers, every
    /// result register.
    constexpr CallLayout wasmCall(std::size_t lead) noexcept
    {
        return CallLayout { .lead = lead,
                            .arguments = Internal.integerArguments.size() + Internal.floatArguments.size(),
                            .resultPointer = 1,
                            .results = Internal.integerResults.size() + Internal.floatResults.size() };
    }

    inline constexpr auto DirectLayout = wasmCall(1);     ///< CallDirect's: the code index first.
    inline constexpr auto DispatchedLayout = wasmCall(1); ///< CallDispatched's: the row.

    /// A tail call's layout after @p lead leading operands: a Wasm call's without results, which are the
    /// caller's (its result area's pointer, x8, the caller's own, passed on).
    constexpr CallLayout wasmTailCall(std::size_t lead) noexcept
    {
        auto layout = wasmCall(lead);
        layout.results = 0;
        return layout;
    }

    /// TailCallDirect's: the code index, then the caller's frame cost whose release it leaves to the callee's
    /// tail entry (NoPendingRelease where the frame was released before it), then the callee's frame cost,
    /// then the step countdown it hands that tail entry (TailCountdown; an Immediate where it leaves no
    /// release).
    inline constexpr auto TailDirectLayout = wasmTailCall(4);
    /// TailCallDispatched's: the row, then the caller's frame cost whose release it leaves to the callee's
    /// Dispatched tail entry (NoPendingRelease where the frame was released before it), then the step
    /// countdown it hands that entry (TailCountdown; an Immediate where it leaves no release).
    inline constexpr auto TailDispatchedLayout = wasmTailCall(3);
    /// CallStub's: the stub, the host's General argument registers, its clobbers, its General results
    /// (StubResult in x0:x1).
    inline constexpr auto StubLayout = CallLayout { .lead = 1,
                                                    .arguments = Host.integerArguments.size(),
                                                    .resultPointer = 0,
                                                    .results = Host.integerResults.size() };
    /// Poll's: its countdown, the interrupt flag's address and its site, the Safepoint's clobbers.
    inline constexpr auto PollLayout = CallLayout { .lead = 3 };
    /// PollCountdown's: its countdown and its site, the Safepoint's clobbers.
    inline constexpr auto PollCountdownLayout = CallLayout { .lead = 2 };
    /// PollStored's: its site, the Safepoint's clobbers.
    inline constexpr auto PollStoredLayout = CallLayout { .lead = 1 };

    using machine::OperandRole;
    inline constexpr auto MoveConstant = std::to_array({ detail::general(OperandRole::Def) });
    inline constexpr auto AllocateStack = std::to_array({ detail::NotRead });
    inline constexpr auto Entry = std::to_array({ detail::NotRead, detail::NotRead, detail::NotRead });
    inline constexpr auto LoadIncomingGeneral =
        std::to_array({ detail::general(OperandRole::Def), detail::NotRead });
    inline constexpr auto LoadIncomingFloat =
        std::to_array({ detail::ofClass(OperandRole::Def, machine::RegisterClass::Float), detail::NotRead });
    inline constexpr auto LoadVectorConstant =
        std::to_array({ detail::ofClass(OperandRole::Def, machine::RegisterClass::Float),
                        detail::NotRead,
                        detail::NotRead });
    inline constexpr auto Poll = detail::callRows<PollLayout.size()>(
        PollLayout,
        std::array {
            detail::general(OperandRole::UseDef), detail::general(OperandRole::Use), detail::NotRead },
        Safepoint);
    inline constexpr auto PollCountdown = detail::callRows<PollCountdownLayout.size()>(
        PollCountdownLayout, std::array { detail::general(OperandRole::UseDef), detail::NotRead }, Safepoint);
    inline constexpr auto PollStored = detail::callRows<PollStoredLayout.size()>(
        PollStoredLayout, std::array { detail::NotRead }, Safepoint);
    // A trap site's last row: the step countdown its trap path stores, when the selection named one
    // (Writer::trapsStore()); a site without it has the row's operands but that one.
    inline constexpr auto TrapIf =
        std::to_array({ detail::NotRead, detail::NotRead, detail::general(OperandRole::Use) });
    inline constexpr auto TrapIfSubject = std::to_array({ detail::NotRead,
                                                          detail::NotRead,
                                                          detail::general(OperandRole::Use),
                                                          detail::general(OperandRole::Use) });
    inline constexpr auto TrapIfPending = std::to_array({ detail::general(OperandRole::Use) });
    inline constexpr auto TrapIfZero = std::to_array({ detail::general(OperandRole::Use),
                                                       detail::NotRead,
                                                       detail::NotRead,
                                                       detail::general(OperandRole::Use) });
    inline constexpr auto TrapIfZeroSubject = std::to_array({ detail::general(OperandRole::Use),
                                                              detail::NotRead,
                                                              detail::general(OperandRole::Use),
                                                              detail::general(OperandRole::Use) });
    inline constexpr auto Trap = std::to_array({ detail::NotRead, detail::general(OperandRole::Use) });
    /// The index, then the count, the guard and the labels, none of which is read.
    inline constexpr auto Switch = std::to_array({ detail::general(OperandRole::Use), detail::NotRead });
    inline constexpr auto Return = std::to_array({
        detail::fixedTo(OperandRole::Use, Internal.integerResults[0]),
        detail::fixedTo(OperandRole::Use, Internal.integerResults[1]),
        detail::fixedTo(OperandRole::Use, Internal.floatResults[0]),
        detail::fixedTo(OperandRole::Use, Internal.floatResults[1]),
    });
    inline constexpr auto CallDirect =
        detail::callRows<DirectLayout.size()>(DirectLayout, std::array { detail::NotRead }, Internal);
    inline constexpr auto CallDispatched = detail::callRows<DispatchedLayout.size()>(
        DispatchedLayout, std::array { detail::fixedTo(OperandRole::Use, DispatchRowRegister) }, Internal);
    inline constexpr auto CallStub =
        detail::callRows<StubLayout.size()>(StubLayout, std::array { detail::NotRead }, Host);
    inline constexpr auto RestoreInstanceContext = std::to_array({ detail::general(OperandRole::Use) });
    // A tail call's rows end in one that is not read: its trailing Immediates (the stack arguments' bytes,
    // a dispatched one's types) follow the clobber set, whose row takes nothing else.
    inline constexpr auto TailCallDirect = detail::callRows<TailDirectLayout.size() + 1>(
        TailDirectLayout,
        std::array { detail::NotRead,
                     detail::NotRead,
                     detail::NotRead,
                     detail::fixedTo(OperandRole::Use, TailCountdown) },
        Internal);
    inline constexpr auto TailCallDispatched = detail::callRows<TailDispatchedLayout.size() + 1>(
        TailDispatchedLayout,
        std::array { detail::fixedTo(OperandRole::Use, DispatchRowRegister),
                     detail::NotRead,
                     detail::fixedTo(OperandRole::Use, TailCountdown) },
        Internal);
    inline constexpr auto ThrowExit =
        std::to_array({ detail::fixedTo(OperandRole::Use, Host.integerResults[0]) });
    // The loop writes its result before it reads its operands again, on a retry: Early, so that it shares
    // no register with them.
    inline constexpr auto ExclusiveReadModifyWrite = std::to_array({ detail::general(OperandRole::Early),
                                                                     detail::general(OperandRole::Use),
                                                                     detail::general(OperandRole::Use),
                                                                     detail::NotRead,
                                                                     detail::NotRead,
                                                                     detail::MemoryRow });
    inline constexpr auto ExclusiveCompareExchange = std::to_array({ detail::general(OperandRole::Early),
                                                                     detail::general(OperandRole::Use),
                                                                     detail::general(OperandRole::Use),
                                                                     detail::general(OperandRole::Use),
                                                                     detail::NotRead,
                                                                     detail::MemoryRow });
} // namespace pseudoRows

/// One pseudo-instruction: its name and what it asks of its operands.
struct PseudoRow
{
    Pseudo pseudo;                                           ///< The pseudo-instruction; equal to its index.
    std::string_view name;                                   ///< Its name.
    std::span<machine::OperandConstraint const> constraints; ///< Its operands' constraints, by position; a
                                                             ///< variadic tail (a switch's labels, a
                                                             ///< dispatched call's types) takes the last.
};

/// Every pseudo-instruction, in Pseudo order.
inline constexpr auto PseudoTable = std::to_array<PseudoRow>({
    { .pseudo = Pseudo::MoveConstant, .name = "MoveConstant", .constraints = pseudoRows::MoveConstant },
    { .pseudo = Pseudo::AllocateStack, .name = "AllocateStack", .constraints = pseudoRows::AllocateStack },
    { .pseudo = Pseudo::Entry, .name = "Entry", .constraints = pseudoRows::Entry },
    { .pseudo = Pseudo::LoadIncomingGeneral,
      .name = "LoadIncomingGeneral",
      .constraints = pseudoRows::LoadIncomingGeneral },
    { .pseudo = Pseudo::LoadIncomingFloat,
      .name = "LoadIncomingFloat",
      .constraints = pseudoRows::LoadIncomingFloat },
    { .pseudo = Pseudo::LoadIncomingVector,
      .name = "LoadIncomingVector",
      .constraints = pseudoRows::LoadIncomingFloat },
    { .pseudo = Pseudo::LoadVectorConstant,
      .name = "LoadVectorConstant",
      .constraints = pseudoRows::LoadVectorConstant },
    { .pseudo = Pseudo::Poll, .name = "Poll", .constraints = pseudoRows::Poll },
    { .pseudo = Pseudo::PollCountdown, .name = "PollCountdown", .constraints = pseudoRows::PollCountdown },
    { .pseudo = Pseudo::PollStored, .name = "PollStored", .constraints = pseudoRows::PollStored },
    { .pseudo = Pseudo::TrapIf, .name = "TrapIf", .constraints = pseudoRows::TrapIf },
    { .pseudo = Pseudo::TrapIfSubject, .name = "TrapIfSubject", .constraints = pseudoRows::TrapIfSubject },
    { .pseudo = Pseudo::TrapIfPending, .name = "TrapIfPending", .constraints = pseudoRows::TrapIfPending },
    { .pseudo = Pseudo::TrapIfZero, .name = "TrapIfZero", .constraints = pseudoRows::TrapIfZero },
    { .pseudo = Pseudo::TrapIfZeroSubject,
      .name = "TrapIfZeroSubject",
      .constraints = pseudoRows::TrapIfZeroSubject },
    { .pseudo = Pseudo::Trap, .name = "Trap", .constraints = pseudoRows::Trap },
    { .pseudo = Pseudo::Switch, .name = "Switch", .constraints = pseudoRows::Switch },
    { .pseudo = Pseudo::Return, .name = "Return", .constraints = pseudoRows::Return },
    { .pseudo = Pseudo::CallDirect, .name = "CallDirect", .constraints = pseudoRows::CallDirect },
    { .pseudo = Pseudo::CallDispatched, .name = "CallDispatched", .constraints = pseudoRows::CallDispatched },
    { .pseudo = Pseudo::CallStub, .name = "CallStub", .constraints = pseudoRows::CallStub },
    { .pseudo = Pseudo::RestoreInstanceContext,
      .name = "RestoreInstanceContext",
      .constraints = pseudoRows::RestoreInstanceContext },
    { .pseudo = Pseudo::ExclusiveReadModifyWrite,
      .name = "ExclusiveReadModifyWrite",
      .constraints = pseudoRows::ExclusiveReadModifyWrite },
    { .pseudo = Pseudo::ExclusiveCompareExchange,
      .name = "ExclusiveCompareExchange",
      .constraints = pseudoRows::ExclusiveCompareExchange },
    { .pseudo = Pseudo::TailCallDirect, .name = "TailCallDirect", .constraints = pseudoRows::TailCallDirect },
    { .pseudo = Pseudo::TailCallDispatched,
      .name = "TailCallDispatched",
      .constraints = pseudoRows::TailCallDispatched },
    { .pseudo = Pseudo::ThrowExit, .name = "ThrowExit", .constraints = pseudoRows::ThrowExit },
});

static_assert(
    [] {
        if (PseudoTable.size() != PseudoCount)
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, PseudoTable.size()))
            if (std::to_underlying(PseudoTable[index].pseudo) != index)
                return false;
        return true;
    }(),
    "PseudoTable must hold one row per Pseudo, at the index of its enumerator");

/// Every encoding row's constraints, in Mnemonic order.
inline constexpr auto OpcodeConstraintTable = [] {
    auto table = std::array<OpcodeConstraints, MnemonicCount> {};
    for (auto const& row: EncodingTable)
        table[opcodeOf(row.mnemonic)] = constraintsOf(row);
    return table;
}();

/// What machine opcode @p opcode asks of its operands, by position (Require: below MachineOpcodeCount).
[[nodiscard]] constexpr std::span<machine::OperandConstraint const> constraintsOf(uint16_t opcode) noexcept
{
    if (auto const pseudo = pseudoOf(opcode))
        return PseudoTable[std::to_underlying(*pseudo)].constraints;
    auto const& constraints = OpcodeConstraintTable[opcode];
    return std::span { constraints.rows }.first(constraints.count);
}

/// The name of machine opcode @p opcode: its encoding row's, or its pseudo-instruction's.
[[nodiscard]] constexpr std::string_view opcodeName(uint16_t opcode) noexcept
{
    if (auto const mnemonic = mnemonicOf(opcode))
        return encodingRow(*mnemonic).name;
    return PseudoTable[std::to_underlying(*pseudoOf(opcode))].name;
}

} // namespace isoline::compiler::arm64
