// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's lowering sequences: the instruction sequences selection rows and pseudo-instructions stand for.
//
// Two kinds, by when they run:
//  - Selection-time sequences append machine instructions over virtual registers to a block (a Writer): the
//    exact float lowerings (min, max, the truncations and unsigned conversions, canonicalization), the bit
//    counts' baselines, division, and every guard (checkMemory32/64, guardAddress, checkTable, loadTableRow,
//    checkFunctionReference). A trap is a TrapIf pseudo-instruction: a branch to a trap site the encoder
//    places out of line, so no sequence adds a block. Where a sequence's flags must reach a later instruction
//    (a compare and its cmov), only moves may come between, and every move the register allocator inserts
//    (mov, movsd, push and pop) leaves the flags as they are.
//  - Encode-time sequences expand a pseudo-instruction once its registers and the frame are known (an
//    Assembler): the prologue (enterFrame) and epilogue (leaveFrame), the poll fast path and its slow path,
//    trap sites, calls with their host-call path, and the jump table.
//
// Every instruction either kind emits is a row of the encoding table (Encodings.def), which the llvm-mc
// oracle checks.

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/GcSelection.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ConstantDivision.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/HostAdapterTable.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::x86_64
{

/// The stack a prologue keeps free below its frame: machine::StubReserveBytes, the target-independent row.
inline constexpr auto StubReserveBytes = machine::StubReserveBytes;

/// The page a frame larger than one is probed by: one touch per page, top down, as Windows' guard pages
/// require of every OS row.
inline constexpr auto ProbePageBytes = uint64_t { 4096 };

/// The span an inline memory.copy's count is masked to under the Spectre guard (copyMemory()): the smallest
/// power of two past every count it copies inline (1 to BulkPollBytes), so the mask never changes one.
inline constexpr auto CopyCountSpan = std::bit_ceil(runtime::BulkPollBytes + 1);

/// The span an inline memory.copy's offsets reach without comparing them to the memories' bytes: the
/// largest power of two S, at most 2^31 (-S a sign-extended imm32), with S + CopyCountSpan <= @p minimumBytes
/// + 1. A copy whose two ends lie below S masks its offsets to S - 1 and its count to CopyCountSpan - 1,
/// which changes none of them, so a mispredicted test of its ends still copies within [0, S - 1 +
/// CopyCountSpan - 1), inside the declared minimum, which no memory shrinks below. 0 for a minimum below
/// CopyCountSpan, which has no such span.
/// @param minimumBytes The smaller declared minimum of the copy's memories, in bytes.
[[nodiscard]] constexpr uint64_t copyOffsetSpanOf(uint64_t minimumBytes) noexcept
{
    if (minimumBytes < CopyCountSpan)
        return 0;
    return std::bit_floor(std::min(minimumBytes + 1 - CopyCountSpan, uint64_t { 1 } << 31U));
}

/// The IR type of a WebAssembly value type the compiler compiles (Require: not a v128, which checkModule()
/// refuses): what selection gives a signature's values, and what an entry adapter passes a cell as.
[[nodiscard]] intermediate::Type typeOf(binary::ValueType const& type) noexcept;

/// The width of a float a sequence works on.
enum class FloatWidth : uint8_t
{
    Single, ///< F32: the ss forms.
    Double, ///< F64: the sd forms.
};

/// The width of an integer a sequence works on.
enum class IntegerWidth : uint8_t
{
    Bits32, ///< I32.
    Bits64, ///< I64.
};

/// Whether an integer conversion reads its bits as signed.
enum class Signedness : uint8_t
{
    Unsigned, ///< Unsigned.
    Signed,   ///< Two's complement.
};

/// What a float-to-integer truncation does with a value it cannot represent.
enum class Saturation : uint8_t
{
    Traps,     ///< NaN traps InvalidConversionToInteger; out of range traps IntegerOverflow.
    Saturates, ///< NaN is 0; out of range is the nearest bound (the non-trapping conversions).
};

/// One float-to-integer truncation: the IR operation and its shape. The rows of TruncationTable.
struct TruncationRow
{
    intermediate::Operation operation; ///< The IR operation.
    FloatWidth source;                 ///< The float it reads.
    IntegerWidth result;               ///< The integer it produces.
    Signedness signedness;             ///< Whether the integer is signed.
    Saturation saturation;             ///< Whether it traps or saturates.
};

/// Every truncation of the IR, the trapping ones then the saturating ones, in Operations.def's order.
inline constexpr auto TruncationTable = std::to_array<TruncationRow>({
    { intermediate::Operation::I32TruncF32S,
      FloatWidth::Single,
      IntegerWidth::Bits32,
      Signedness::Signed,
      Saturation::Traps },
    { intermediate::Operation::I32TruncF32U,
      FloatWidth::Single,
      IntegerWidth::Bits32,
      Signedness::Unsigned,
      Saturation::Traps },
    { intermediate::Operation::I32TruncF64S,
      FloatWidth::Double,
      IntegerWidth::Bits32,
      Signedness::Signed,
      Saturation::Traps },
    { intermediate::Operation::I32TruncF64U,
      FloatWidth::Double,
      IntegerWidth::Bits32,
      Signedness::Unsigned,
      Saturation::Traps },
    { intermediate::Operation::I64TruncF32S,
      FloatWidth::Single,
      IntegerWidth::Bits64,
      Signedness::Signed,
      Saturation::Traps },
    { intermediate::Operation::I64TruncF32U,
      FloatWidth::Single,
      IntegerWidth::Bits64,
      Signedness::Unsigned,
      Saturation::Traps },
    { intermediate::Operation::I64TruncF64S,
      FloatWidth::Double,
      IntegerWidth::Bits64,
      Signedness::Signed,
      Saturation::Traps },
    { intermediate::Operation::I64TruncF64U,
      FloatWidth::Double,
      IntegerWidth::Bits64,
      Signedness::Unsigned,
      Saturation::Traps },
    { intermediate::Operation::I32TruncSatF32S,
      FloatWidth::Single,
      IntegerWidth::Bits32,
      Signedness::Signed,
      Saturation::Saturates },
    { intermediate::Operation::I32TruncSatF32U,
      FloatWidth::Single,
      IntegerWidth::Bits32,
      Signedness::Unsigned,
      Saturation::Saturates },
    { intermediate::Operation::I32TruncSatF64S,
      FloatWidth::Double,
      IntegerWidth::Bits32,
      Signedness::Signed,
      Saturation::Saturates },
    { intermediate::Operation::I32TruncSatF64U,
      FloatWidth::Double,
      IntegerWidth::Bits32,
      Signedness::Unsigned,
      Saturation::Saturates },
    { intermediate::Operation::I64TruncSatF32S,
      FloatWidth::Single,
      IntegerWidth::Bits64,
      Signedness::Signed,
      Saturation::Saturates },
    { intermediate::Operation::I64TruncSatF32U,
      FloatWidth::Single,
      IntegerWidth::Bits64,
      Signedness::Unsigned,
      Saturation::Saturates },
    { intermediate::Operation::I64TruncSatF64S,
      FloatWidth::Double,
      IntegerWidth::Bits64,
      Signedness::Signed,
      Saturation::Saturates },
    { intermediate::Operation::I64TruncSatF64U,
      FloatWidth::Double,
      IntegerWidth::Bits64,
      Signedness::Unsigned,
      Saturation::Saturates },
});

/// The row of @p operation in TruncationTable; none for an operation that is no truncation.
[[nodiscard]] constexpr std::optional<TruncationRow> truncationOf(intermediate::Operation operation) noexcept
{
    for (auto const& row: TruncationTable)
        if (row.operation == operation)
            return row;
    return std::nullopt;
}

/// How a value of one IR type moves between its register and memory, at its own width: a row of
/// ValueFormTable. A Ref is one word in a register but two in a RawValue cell (refWordFromCell(),
/// refWordToCell()).
struct ValueFormRow
{
    intermediate::Type type; ///< The type; equal to the row's index.
    Mnemonic load;           ///< Its register from memory.
    Mnemonic store;          ///< Its register to memory.
};

/// Every IR type's forms, in Type order.
inline constexpr auto ValueFormTable = std::to_array<ValueFormRow>({
    { .type = intermediate::Type::I32, .load = Mnemonic::Mov32RM, .store = Mnemonic::Mov32MR },
    { .type = intermediate::Type::I64, .load = Mnemonic::Mov64RM, .store = Mnemonic::Mov64MR },
    { .type = intermediate::Type::F32, .load = Mnemonic::MovssRM, .store = Mnemonic::MovssMR },
    { .type = intermediate::Type::F64, .load = Mnemonic::MovsdRM, .store = Mnemonic::MovsdMR },
    { .type = intermediate::Type::Ref, .load = Mnemonic::Mov64RM, .store = Mnemonic::Mov64MR },
    { .type = intermediate::Type::Pointer, .load = Mnemonic::Mov64RM, .store = Mnemonic::Mov64MR },
    { .type = intermediate::Type::V128, .load = Mnemonic::MovdquRM, .store = Mnemonic::MovdquMR },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ValueFormTable)
            if (static_cast<std::size_t>(row.type) != index++)
                return false;
        return index == static_cast<std::size_t>(intermediate::LastType) + 1;
    }(),
    "ValueFormTable must hold one row per Type, at the index of its enumerator");

/// The forms of @p type.
[[nodiscard]] constexpr ValueFormRow const& valueFormOf(intermediate::Type type) noexcept
{
    return ValueFormTable[static_cast<std::size_t>(type)];
}

/// The registers a Ref conversion names: the Ref's word and two temporaries (which may be one register at
/// encode time, where nothing but the conversion is live in them).
enum class RefRegister : uint8_t
{
    Word,   ///< The Ref's word: kind | heap.kind << 8 | address << 32.
    First,  ///< A temporary.
    Second, ///< A temporary.
};

/// The Ref word of a RawValue cell, {kind | heap.kind << 8, address}, whose words are at @p low and @p high:
/// one routine for selection (over virtual registers) and encoding (over physical ones). @p emit takes a form
/// and its operands; @p reg names a RefRegister in a role.
template <typename Emit, typename Reg>
void refWordFromCell(Emit const& emit,
                     Reg const& reg,
                     machine::MachineOperand low,
                     machine::MachineOperand high)
{
    using machine::OperandRole;
    emit(Mnemonic::Movzx32M16, { reg(RefRegister::Word, OperandRole::Def), low });
    emit(Mnemonic::Mov32RM, { reg(RefRegister::First, OperandRole::Def), high });
    emit(Mnemonic::Shl64RI8,
         { reg(RefRegister::First, OperandRole::UseDef),
           machine::Immediate { .value = intermediate::RefWordAddressShift } });
    emit(Mnemonic::Or64RR,
         { reg(RefRegister::Word, OperandRole::UseDef), reg(RefRegister::First, OperandRole::Use) });
}

/// A Ref word written into a RawValue cell whose words are at @p low and @p high: refWordFromCell()'s
/// inverse.
template <typename Emit, typename Reg>
void refWordToCell(Emit const& emit,
                   Reg const& reg,
                   machine::MachineOperand low,
                   machine::MachineOperand high)
{
    using machine::OperandRole;
    emit(Mnemonic::Movzx32R16,
         { reg(RefRegister::First, OperandRole::Def), reg(RefRegister::Word, OperandRole::Use) });
    emit(Mnemonic::Mov64MR, { low, reg(RefRegister::First, OperandRole::Use) });
    emit(Mnemonic::Mov64RR,
         { reg(RefRegister::Second, OperandRole::Def), reg(RefRegister::Word, OperandRole::Use) });
    emit(Mnemonic::Shr64RI8,
         { reg(RefRegister::Second, OperandRole::UseDef),
           machine::Immediate { .value = intermediate::RefWordAddressShift } });
    emit(Mnemonic::Mov64MR, { high, reg(RefRegister::Second, OperandRole::Use) });
}

/// A register operand naming physical register @p reg, read.
[[nodiscard]] constexpr machine::MachineOperand physicalOperand(Gpr reg) noexcept
{
    return machine::RegisterOperand { .name = machine::RegisterName::of(physical(reg)),
                                      .role = machine::OperandRole::Use };
}

/// @copydoc physicalOperand(Gpr)
[[nodiscard]] constexpr machine::MachineOperand physicalOperand(Xmm reg) noexcept
{
    return machine::RegisterOperand { .name = machine::RegisterName::of(physical(reg)),
                                      .role = machine::OperandRole::Use };
}

/// A memory operand [@p base + @p displacement] on a physical register.
[[nodiscard]] constexpr machine::MachineOperand at(Gpr base, int64_t displacement = 0) noexcept
{
    return machine::MemoryOperand { .base = machine::RegisterName::of(physical(base)),
                                    .displacement = displacement };
}

/// An Immediate operand of @p value.
[[nodiscard]] constexpr machine::MachineOperand immediate(int64_t value) noexcept
{
    return machine::Immediate { .value = value };
}

/// A condition operand: @p condition as an Immediate.
[[nodiscard]] constexpr machine::MachineOperand conditionOperand(ConditionCode condition) noexcept
{
    return machine::Immediate { .value = static_cast<int64_t>(condition) };
}

/// The condition true exactly when @p condition is false.
[[nodiscard]] constexpr ConditionCode inverse(ConditionCode condition) noexcept
{
    return static_cast<ConditionCode>(static_cast<uint8_t>(condition) ^ 1U);
}

/// What a General register's high half is known to hold.
enum class HighHalf : uint8_t
{
    Unknown, ///< Anything: an I32 in it is its low half alone.
    Zero,    ///< Zero: its last write in the block was a 32-bit form, which zero-extends.
};

/// The General virtual registers a block last wrote with a 32-bit form (a G32 definition), so that their high
/// halves are zero: the most recent Capacity of them; and the zero-extending copies the block made of others,
/// so that a register read zero-extended again is read through its copy, not copied again (matrix's mov r9d,
/// r12d before every access of one index). A write to a register forgets what it knew of it, and the copies
/// of it or into it. A register it forgot is only zero-extended again where a zero high half is needed, never
/// wrongly trusted.
class RecentZeroExtensions
{
  public:
    /// How many registers, and how many copies, it remembers.
    static constexpr std::size_t Capacity = 16;

    /// @p reg written, its high half @p high from now on.
    void wrote(machine::VirtualRegister reg, HighHalf high) noexcept;

    /// What @p reg's high half holds as far as the block's writes so far show.
    [[nodiscard]] HighHalf highHalfOf(machine::VirtualRegister reg) const noexcept;

    /// @p copy, just written, holds @p source zero-extended.
    void copied(machine::VirtualRegister source, machine::VirtualRegister copy) noexcept;

    /// The block's zero-extending copy of @p source, while neither was written since.
    [[nodiscard]] std::optional<machine::VirtualRegister> copyOf(
        machine::VirtualRegister source) const noexcept;

    /// Forgets every register: a new block, whose predecessors need not have written them.
    void clear() noexcept;

  private:
    /// A zero-extending copy: the register copied, and the copy.
    struct Copy
    {
        machine::VirtualRegister source; ///< The register copied.
        machine::VirtualRegister copy;   ///< Its copy, the high half zero.
    };

    std::array<std::optional<machine::VirtualRegister>, Capacity> _zero {}; ///< A ring of the Zero ones.
    std::size_t _next = 0;                                                  ///< The ring's next slot.
    std::array<std::optional<Copy>, Capacity> _copies {};                   ///< A ring of the copies.
    std::size_t _nextCopy = 0;                                              ///< That ring's next slot.
};

/// A zero-extending register copy, and the whole-register copy it is where its source's high half is known
/// Zero already: the same value, but a copy the allocator may give one register for both, which the encoder
/// then leaves out (memmove's stub arguments, each zero-extended again before the call).
struct WideningCopy
{
    Mnemonic narrow; ///< The zero-extending copy.
    Mnemonic whole;  ///< The whole-register copy it becomes.
};

/// Every zero-extending copy Writer::emit() writes whole where it can.
inline constexpr auto WideningCopies = std::to_array<WideningCopy>({
    { .narrow = Mnemonic::Mov32RR, .whole = Mnemonic::Mov64RR },
});

/// The whole-register copy that the zero-extending copy @p mnemonic becomes where its source's high half is
/// Zero already (Writer::emit()): the same value, in a copy the allocator may coalesce away.
/// @param mnemonic An instruction's form.
/// @return Mov64RR for Mov32RR; none for any other form.
[[nodiscard]] std::optional<Mnemonic> wholeCopyOf(Mnemonic mnemonic) noexcept;

/// Appends machine instructions to a block of a function during selection, over virtual registers.
class Writer
{
  public:
    /// A writer appending to @p block of @p function.
    Writer(machine::MachineFunction& function, machine::BlockId block) noexcept:
        _function { &function }, _block { block }, _zeroThroughout { &function.memory() }
    {
    }

    /// The function written to.
    [[nodiscard]] machine::MachineFunction& function() const noexcept { return *_function; }

    /// The block appended to.
    [[nodiscard]] machine::BlockId block() const noexcept { return _block; }

    /// Appends to @p block from now on.
    void moveTo(machine::BlockId block) noexcept
    {
        _block = block;
        _boundsLess = {};
        _highHalves.clear();
    }

    /// A new General virtual register.
    [[nodiscard]] machine::VirtualRegister general() const;

    /// A new Float virtual register.
    [[nodiscard]] machine::VirtualRegister vector() const;

    /// A new Float virtual register of a V128's width: its 16 bytes kept whole wherever it moves (P5b D4).
    [[nodiscard]] machine::VirtualRegister wide() const;

    /// A new virtual register for a value of @p type: its class and its width (a V128's 16 bytes).
    [[nodiscard]] machine::VirtualRegister create(intermediate::Type type) const;

    /// @p reg, read.
    [[nodiscard]] machine::MachineOperand use(machine::VirtualRegister reg) const;

    /// @p reg, written.
    [[nodiscard]] machine::MachineOperand def(machine::VirtualRegister reg) const;

    /// @p reg, read and written (a two-address form).
    [[nodiscard]] machine::MachineOperand useDef(machine::VirtualRegister reg) const;

    /// @p reg, written before the instruction's uses are read.
    [[nodiscard]] machine::MachineOperand early(machine::VirtualRegister reg) const;

    /// A memory operand [@p base + @p displacement] on a virtual register.
    [[nodiscard]] machine::MachineOperand at(machine::VirtualRegister base, int64_t displacement = 0) const;

    /// A memory operand [@p index × @p scale] on a virtual register, without a base (a lea's product).
    [[nodiscard]] machine::MachineOperand scaled(machine::VirtualRegister index, uint8_t scale) const;

    /// A memory operand [@p base + @p index × @p scale + @p displacement] on virtual registers.
    [[nodiscard]] machine::MachineOperand indexed(machine::VirtualRegister base,
                                                  machine::VirtualRegister index,
                                                  uint8_t scale,
                                                  int64_t displacement = 0) const;

    /// Appends an instruction of @p mnemonic: its explicit operands, then its implicit ones
    /// (Instructions.hpp).
    void emit(Mnemonic mnemonic, std::initializer_list<machine::MachineOperand> operands) const;

    /// @copydoc emit(Mnemonic, std::initializer_list<machine::MachineOperand>) const
    void emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) const;

    /// Appends an instruction of @p mnemonic that asks @p options of EVEX (a write mask, {z}, a broadcast of
    /// its memory operand), which the encoder honours (encode()); EvexOptions {} asks nothing.
    /// @param mnemonic The form; a row whose EVEX form admits @p options (admitsEvexOptions()).
    /// @param operands Its explicit operands, then its implicit ones.
    /// @param options What the instance asks of EVEX.
    void emit(Mnemonic mnemonic,
              std::span<machine::MachineOperand const> operands,
              EvexOptions const& options) const;

    /// Appends a pseudo-instruction with @p operands.
    void emit(Pseudo pseudo, std::span<machine::MachineOperand const> operands) const;

    /// @copydoc emit(Pseudo, std::span<machine::MachineOperand const>) const
    void emit(Pseudo pseudo, std::initializer_list<machine::MachineOperand> operands) const;

    /// Appends a pseudo-instruction with @p operands.
    /// @return Its index: what a call site is recorded by.
    [[nodiscard]] uint32_t append(Pseudo pseudo, std::span<machine::MachineOperand const> operands) const;

    /// A constant 0 of the function, the value a Spectre clamp's cmov reads in place of an out-of-bounds
    /// pointer, rip-relative: no register to make it in, and one constant for every clamp of the function.
    /// Only the zero is shared; each clamp keeps its own compare and cmov.
    [[nodiscard]] machine::ConstantOperand clampZero() const;

    /// A General register holding @p bound - @p size: what an index-clamped checkMemory compares index +
    /// offset against (intermediate::MemoryClamp::Index). Made at the block's first such check of @p bound
    /// and @p size, and shared by the checks after it in the block, as long as its ring holds it.
    [[nodiscard]] machine::VirtualRegister boundLess(machine::VirtualRegister bound, uint64_t size) const;

    /// Names the step countdown the trap sites written from now on store as they trap (trapCountdown); none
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

    /// Appends a trap site, Trap, TrapIf or TrapIfSubject, with @p operands, then the countdown its trap path
    /// stores (trapsStore()), if one is named.
    void emitTrap(Pseudo pseudo, std::initializer_list<machine::MachineOperand> operands) const;

    /// Names what the calls written from now on clobber (emitCall()): every register where the call being
    /// selected is a safepoint with exception edges (P5b Decision D15), whose landing pads find every value
    /// in a slot; the convention's unpreserved ones otherwise, as P5's calls do.
    void callsClobber(machine::ClobberScope scope) noexcept { _callClobbers = scope; }

    /// What the calls written now clobber (callsClobber()).
    [[nodiscard]] machine::ClobberScope callClobbers() const noexcept { return _callClobbers; }

    /// What @p reg's high half holds after the instructions written to the block so far: Zero when the last
    /// of them that wrote it was a 32-bit form (RecentZeroExtensions), or when it is a value's register its
    /// defining row wrote with 32-bit forms alone, in whatever block (zeroThroughout()).
    [[nodiscard]] HighHalf highHalfOf(machine::VirtualRegister reg) const noexcept
    {
        auto const index = std::to_underlying(reg);
        if (index < _zeroThroughout.size() && _zeroThroughout[index] == HighHalf::Zero)
            return HighHalf::Zero;
        return _highHalves.highHalfOf(reg);
    }

    /// Records that @p reg, the register of an I32 value its defining row wrote with 32-bit forms alone,
    /// holds its high half zero in every block: no other row writes a value's register (#42).
    void zeroThroughout(machine::VirtualRegister reg) const
    {
        auto const index = std::to_underlying(reg);
        if (index >= _zeroThroughout.size())
            _zeroThroughout.resize(index + 1, HighHalf::Unknown);
        _zeroThroughout[index] = HighHalf::Zero;
    }

    /// The block's zero-extending copy of @p reg, while neither was written since (RecentZeroExtensions).
    [[nodiscard]] std::optional<machine::VirtualRegister> zeroExtensionOf(
        machine::VirtualRegister reg) const noexcept
    {
        return _highHalves.copyOf(reg);
    }

    /// Records that @p copy, just written, holds @p reg zero-extended.
    void zeroExtendedInto(machine::VirtualRegister reg, machine::VirtualRegister copy) const noexcept
    {
        _highHalves.copied(reg, copy);
    }

  private:
    /// Records what the instruction just appended with @p operands wrote into each virtual register it
    /// defines: Zero through a G32 slot of @p slots, Unknown otherwise (a pseudo-instruction has none).
    void noteWrites(std::span<machine::MachineOperand const> operands,
                    std::span<OperandSlot const> slots) const;

    machine::MachineFunction* _function;
    machine::BlockId _block;
    std::optional<machine::VirtualRegister> _trapCountdown {};                ///< What trapsStore() named.
    machine::ClobberScope _callClobbers = machine::ClobberScope::Unpreserved; ///< What callsClobber() named.
    /// clampZero()'s constant, once added: a cache, hence mutable.
    mutable std::optional<machine::ConstantOperand> _clampZero {};

    /// One boundLess() register of the current block.
    struct BoundLess
    {
        machine::VirtualRegister bound {}; ///< The bound it was made from.
        uint64_t size = 0;                 ///< The size taken off.
        machine::VirtualRegister reg {};   ///< bound - size.
    };

    /// How many boundLess() registers a block keeps: one per access width a block's memory accesses mix.
    static constexpr std::size_t BoundsLessCapacity = 4;

    /// The current block's boundLess() registers, a ring: a cache, hence mutable.
    mutable std::array<std::optional<BoundLess>, BoundsLessCapacity> _boundsLess {};
    mutable std::size_t _nextBoundLess = 0; ///< That ring's next slot.
    /// What the block's writes so far left in each register's high half: a record, hence mutable.
    mutable RecentZeroExtensions _highHalves {};
    /// Per virtual register, Zero where zeroThroughout() recorded it (the block's own knowledge aside).
    mutable std::pmr::vector<HighHalf> _zeroThroughout;
};

/// What the call and poll sequences need of the target beyond the function: its conventions, and the Float
/// registers they clobber or keep of (the target's allocatable ones).
struct CallConventions
{
    machine::ConventionRow const& internal; ///< Between compiled functions.
    machine::ConventionRow const& host;     ///< The runtime stubs'.
    /// The Float registers the allocator assigns (allocatableFloat() of the target's features): what a
    /// poll's slow path keeps of those its host call clobbers, xmm16 to xmm31 among them where they are
    /// allocated (P5b D26).
    std::span<machine::PhysicalRegister const> floats;
};

// --- Selection-time sequences -----------------------------------------------------------------------------

/// @p value in a new General register: mov r32, imm32 or a 64-bit form, the shortest that holds it.
/// @param width The register's width; a 32-bit value is zero-extended.
[[nodiscard]] machine::VirtualRegister materializeInteger(Writer const& writer,
                                                          IntegerWidth width,
                                                          uint64_t value);

/// A float of @p bits in a new Float register, through a General one.
[[nodiscard]] machine::VirtualRegister materializeFloat(Writer const& writer,
                                                        FloatWidth width,
                                                        uint64_t bits);

/// WebAssembly's min: NaN if either is NaN (an arithmetic NaN), -0 below +0. minss both ways, or'd for the
/// zeros, the NaN case selected from a + b on the parity flag of ucomiss a, b.
[[nodiscard]] machine::VirtualRegister floatMin(Writer const& writer,
                                                FloatWidth width,
                                                machine::VirtualRegister a,
                                                machine::VirtualRegister b);

/// WebAssembly's max: as floatMin(), maxss both ways and'd for the zeros.
[[nodiscard]] machine::VirtualRegister floatMax(Writer const& writer,
                                                FloatWidth width,
                                                machine::VirtualRegister a,
                                                machine::VirtualRegister b);

/// abs, neg or copysign of a float: its bits through a General register, exact for every NaN.
enum class SignOperation : uint8_t
{
    Abs,      ///< Clears the sign.
    Neg,      ///< Flips the sign.
    Copysign, ///< The first operand's magnitude, the second's sign.
};

/// @p operation on @p a (and @p b for Copysign).
[[nodiscard]] machine::VirtualRegister floatSign(Writer const& writer,
                                                 FloatWidth width,
                                                 SignOperation operation,
                                                 machine::VirtualRegister a,
                                                 std::optional<machine::VirtualRegister> b);

/// The rounding modes of roundss/roundsd, each with precision exceptions suppressed (bit 3) and MXCSR never
/// consulted (bit 2 clear): nearest-even, floor, ceil, trunc.
enum class RoundingMode : uint8_t
{
    Nearest = 0b1000,
    Floor = 0b1001,
    Ceil = 0b1010,
    Truncate = 0b1011,
};

/// ceil, floor, trunc or nearest with SSE4.1: one roundss/roundsd.
[[nodiscard]] machine::VirtualRegister nearestSse41(Writer const& writer,
                                                    FloatWidth width,
                                                    RoundingMode mode,
                                                    machine::VirtualRegister a);

/// A rounding without SSE4.1: callStub(FloatRound) with the operation and the value's bits; the rounded bits
/// back in a Float register.
[[nodiscard]] machine::VirtualRegister nearestBaseline(Writer const& writer,
                                                       CallConventions const& conventions,
                                                       FloatWidth width,
                                                       FloatRoundOperation operation,
                                                       machine::VirtualRegister a);

/// A trapping truncation (@p row's Saturation Traps): NaN traps InvalidConversionToInteger first, then a
/// value at or past either bound IntegerOverflow, then the conversion.
[[nodiscard]] machine::VirtualRegister truncateChecked(Writer const& writer,
                                                       TruncationRow const& row,
                                                       machine::VirtualRegister a);

/// A saturating truncation (@p row's Saturation Saturates): the conversion, then cmovs to the bounds and to
/// 0.
[[nodiscard]] machine::VirtualRegister truncateSaturating(Writer const& writer,
                                                          TruncationRow const& row,
                                                          machine::VirtualRegister a);

/// i32.trunc_f32_s and its kin to an I32: truncateChecked() of an I32 row.
[[nodiscard]] machine::VirtualRegister truncToI32Checked(Writer const& writer,
                                                         FloatWidth source,
                                                         Signedness signedness,
                                                         machine::VirtualRegister a);

/// i64.trunc_sat_f64_u: truncateSaturating() of its row.
[[nodiscard]] machine::VirtualRegister truncSatF64ToU64(Writer const& writer, machine::VirtualRegister a);

/// f32/f64.convert_i32_u: the zero-extended value (the value itself when the block last wrote it with a
/// 32-bit form) converted as a signed 64-bit one.
[[nodiscard]] machine::VirtualRegister convertU32(Writer const& writer,
                                                  FloatWidth width,
                                                  machine::VirtualRegister a);

/// f32.convert_i64_u: the value converted directly when its sign bit is clear, else its half (its lowest bit
/// or'd back in, so the rounding stays exact) converted and doubled; the two selected on the sign.
[[nodiscard]] machine::VirtualRegister convertU64ToF32(Writer const& writer, machine::VirtualRegister a);

/// f64.convert_i64_u: as convertU64ToF32().
[[nodiscard]] machine::VirtualRegister convertU64ToF64(Writer const& writer, machine::VirtualRegister a);

/// popcnt without POPCNT: the bit-parallel sum.
[[nodiscard]] machine::VirtualRegister popcntBaseline(Writer const& writer,
                                                      IntegerWidth width,
                                                      machine::VirtualRegister a);

/// clz without LZCNT: bsr, 2·width − 1 on a zero source (cmove), xor width − 1.
[[nodiscard]] machine::VirtualRegister clzBaseline(Writer const& writer,
                                                   IntegerWidth width,
                                                   machine::VirtualRegister a);

/// ctz without BMI1: bsf, width on a zero source (cmove).
[[nodiscard]] machine::VirtualRegister ctzBaseline(Writer const& writer,
                                                   IntegerWidth width,
                                                   machine::VirtualRegister a);

/// div_s: a zero divisor traps IntegerDivideByZero, MIN / −1 IntegerOverflow, then cdq/cqo and idiv.
[[nodiscard]] machine::VirtualRegister divSigned(Writer const& writer,
                                                 IntegerWidth width,
                                                 machine::VirtualRegister a,
                                                 machine::VirtualRegister b);

/// rem_s: a zero divisor traps; a divisor of −1 is replaced by 1 (cmove), so MIN % −1 is 0 and idiv never
/// faults; then cdq/cqo and idiv.
[[nodiscard]] machine::VirtualRegister remSigned(Writer const& writer,
                                                 IntegerWidth width,
                                                 machine::VirtualRegister a,
                                                 machine::VirtualRegister b);

/// Which of a division's results a sequence returns.
enum class DivisionResult : uint8_t
{
    Quotient,  ///< rax.
    Remainder, ///< rdx.
};

/// div_u or rem_u: a zero divisor traps, then rdx cleared and div.
[[nodiscard]] machine::VirtualRegister divideUnsigned(Writer const& writer,
                                                      IntegerWidth width,
                                                      DivisionResult result,
                                                      machine::VirtualRegister a,
                                                      machine::VirtualRegister b);

/// A 128-bit value in two General registers: its low half and its high half.
struct RegisterPair
{
    machine::VirtualRegister low {};  ///< The low 64 bits.
    machine::VirtualRegister high {}; ///< The high 64 bits.
};

/// i64.add128 or i64.sub128 (P5b Decision D9): one flags chain. Both of @p lhs's halves are copied first,
/// then @p low (add, sub) of the low halves sets the carry and @p high (adc, sbb) of the high halves reads
/// it, the two adjacent: nothing between them writes the flags, and the register allocator places only
/// moves there (spills, reloads and copies, none of which writes them).
/// @param writer Where the instructions go.
/// @param low The low halves' form: Add64RR or Sub64RR.
/// @param high The high halves' form: Adc64RR or Sbb64RR of a register, Adc64RI8 or Sbb64RI8 of an imm8.
/// @param lhs The left value, the halves the chain writes into copies of.
/// @param rhsLow The right value's low half, read.
/// @param rhsHigh The right value's high half: a register read (Writer::use()) or an immediate(), as
///        @p high takes it.
/// @return The result's halves.
[[nodiscard]] RegisterPair carryChain(Writer const& writer,
                                      Mnemonic low,
                                      Mnemonic high,
                                      RegisterPair const& lhs,
                                      machine::VirtualRegister rhsLow,
                                      machine::MachineOperand const& rhsHigh);

/// i64.mul_wide_s or i64.mul_wide_u (D9): @p a copied into rax, then the one-operand @p form (imul, mul) of
/// @p b, which leaves the full product's low half in rax and its high half in rdx.
/// @param writer Where the instructions go.
/// @param form Imul64R or Mul64R.
/// @param a The multiplicand, copied into rax.
/// @param b The multiplier, the form's operand.
/// @return The product's halves.
[[nodiscard]] RegisterPair wideProduct(Writer const& writer,
                                       Mnemonic form,
                                       machine::VirtualRegister a,
                                       machine::VirtualRegister b);

/// i64.mul_wide_u with BMI2 (D9): mulx, which reads @p a in rdx and writes the full product's halves into
/// two registers of its own. Neither operand is copied first, rax is not touched and no flag is written, so
/// only the multiplicand's move into rdx is left of wideProduct()'s fixed registers.
/// @param writer Where the instructions go.
/// @param form Mulx64RRR.
/// @param a The multiplicand, read in rdx.
/// @param b The multiplier, the form's operand.
/// @return The product's halves.
[[nodiscard]] RegisterPair wideProductInRegisters(Writer const& writer,
                                                  Mnemonic form,
                                                  machine::VirtualRegister a,
                                                  machine::VirtualRegister b);

/// div_u or rem_u of a 32-bit @p a by a constant, as @p plan computes it (machine/ConstantDivision.hpp): in
/// 64-bit registers from a's zero-extension (a itself when the block last wrote it with a 32-bit form,
/// Writer::highHalfOf()), with no divide, no fixed register and no trap (the divisor is
/// nonzero). A power of two is a shr or an and; otherwise imul (by an immediate, or by the multiplier in a
/// register past INT32_MAX), shr, and for a 33-bit multiplier a shr by 32 and an add of a in between; a
/// remainder subtracts the quotient times the divisor (imul by an immediate) from a.
[[nodiscard]] machine::VirtualRegister divideUnsignedByConstant(Writer const& writer,
                                                                machine::UnsignedDivision32 const& plan,
                                                                DivisionResult result,
                                                                machine::VirtualRegister a);

/// The canonical NaN of its width for a NaN (cmovp on ucomiss a, a), every other value as it is.
[[nodiscard]] machine::VirtualRegister canonicalizeNan(Writer const& writer,
                                                       FloatWidth width,
                                                       machine::VirtualRegister a);

/// One checkMemory's operands and immediates.
struct MemoryCheck
{
    machine::VirtualRegister index {};            ///< The index, the memory's address type.
    machine::VirtualRegister base {};             ///< The memory's base.
    machine::VirtualRegister bound {};            ///< The memory's size in bytes.
    uint64_t offset = 0;                          ///< The access's static offset.
    uint64_t size = 0;                            ///< The access's width in bytes.
    SpectreGuard spectre = SpectreGuard::Enabled; ///< Whether the clamp is emitted.
    /// What the clamp replaces (intermediate::memoryClampOf()); Index only where the access lies within the
    /// memory's declared minimum, which the caller vouches for.
    intermediate::MemoryClamp clamp = intermediate::MemoryClamp::Pointer;
    /// MemoryClamp::Index's bound - size, where the bound's definition made it once for every check of it;
    /// none for the block's own (Writer::boundLess()).
    std::optional<machine::VirtualRegister> limit {};
};

/// A guarded address as an access reads it: [base + index + displacement], with no index where the guard
/// left the whole pointer in one register.
struct GuardedAddress
{
    machine::VirtualRegister base {};                 ///< The pointer, or the memory's base.
    std::optional<machine::VirtualRegister> index {}; ///< MemoryClamp::Index's index + offset, clamped.
    int64_t displacement = 0;                         ///< What guardAddress moved it on by.
};

/// The memory operand an access of @p address reads.
[[nodiscard]] machine::MachineOperand addressOperand(Writer const& writer, GuardedAddress const& address);

/// @p address in one register: its base itself where it has no index and no displacement, else a lea.
[[nodiscard]] machine::VirtualRegister pointerOf(Writer const& writer, GuardedAddress const& address);

/// guardAddress of an index-clamped address (intermediate::MemoryClamp::Index): @p address moved on by
/// @p delta as a displacement, with no select. The bytes its dominating check covered contain the moved
/// access (guardCovers()), clamped or not, and so does the minimum that check's clamp was chosen by.
/// @param delta At most the dominating access's width (guardCovers()).
[[nodiscard]] GuardedAddress movedOn(GuardedAddress address, uint64_t delta) noexcept;

/// checkMemory of a 32-bit memory, the index zero-extended (unless its high half is known Zero).
/// MemoryClamp::Pointer: end = index + offset + size (no overflow in 64 bits), `cmp end, bound; ja trap`,
/// then under SpectreGuard::Enabled `cmova` replacing the effective pointer base + index + offset by 0; an
/// offset past INT32_MAX takes mov imm64 + add instead of lea. MemoryClamp::Index: reach = index + offset,
/// `cmp reach, bound - size; ja trap` (Writer::boundLess()), then under SpectreGuard::Enabled `cmova`
/// replacing reach by 0, and the address [base + reach].
/// @return The guarded address.
[[nodiscard]] GuardedAddress checkMemory32(Writer const& writer, MemoryCheck const& check);

/// checkMemory of a 64-bit memory: the end (MemoryClamp::Pointer: index + offset + size; MemoryClamp::Index:
/// index + offset, against bound - size) with the carry folded in (cmovb to all ones), so one `cmp; ja
/// trap` and one `cmova` cover both the overflow and the bound.
/// @return The guarded address.
[[nodiscard]] GuardedAddress checkMemory64(Writer const& writer, MemoryCheck const& check);

/// checkMemoryIndex of a 32-bit memory (BoundsStrategy::IndexOnly): the index zero-extended, `cmp index,
/// bound; jae trap`, and the access reads [base + index + offset]. Under SpectreGuard::Enabled the index is a
/// copy of its own, which `cmovae` replaces by 0 (a constant's) after the compare: a misspeculated access
/// reads base + offset, which the guard holds (StrategyRule::BeyondTheGuard), so it never leaves the
/// reservation and its guard, as explicit mode's MemoryClamp::Index never leaves the minimum. The offset and
/// size are not compared: they lie within the guard. Precondition (checked): the offset fits a signed 32-bit
/// displacement (runtime::MaximumGuardBytes).
/// @return The guarded address.
[[nodiscard]] GuardedAddress checkMemoryIndex32(Writer const& writer, MemoryCheck const& check);

/// clampAddress of a 32-bit memory: [@p base + the dominating guard's index + @p offset], the index that
/// guard's select left (checkMemoryIndex32() or clampAddress32()), so no instruction of its own.
/// Precondition (checked): @p dominating folds an index, and @p offset fits a signed 32-bit displacement.
/// @return The guarded address.
[[nodiscard]] GuardedAddress clampAddress32(GuardedAddress const& dominating,
                                            machine::VirtualRegister base,
                                            uint64_t offset);

/// unguardedAddress of a 32-bit memory (BoundsStrategy::Elided): [base + index + offset], the index
/// zero-extended and folded into the access with the offset as its displacement, compared with nothing
/// (MemoryCheck::bound and spectre are not read).
/// Precondition (checked): the offset fits a signed 32-bit displacement.
/// @return The address.
[[nodiscard]] GuardedAddress unguardedAddress32(Writer const& writer, MemoryCheck const& check);

/// guardAddress: @p address + @p offset, kept 0 when @p address is 0 (test, cmove) under
/// SpectreGuard::Enabled.
[[nodiscard]] machine::VirtualRegister guardAddress(Writer const& writer,
                                                    machine::VirtualRegister address,
                                                    uint64_t offset,
                                                    SpectreGuard spectre);

/// inBoundsAddress: @p base + @p offset: @p base itself for an offset of 0 (an access takes [base], with no
/// copy), lea when the offset fits a signed 32-bit displacement, else mov imm64 and add.
[[nodiscard]] machine::VirtualRegister inBoundsAddress(Writer const& writer,
                                                       machine::VirtualRegister base,
                                                       uint64_t offset);

/// One checkTable's operands: the index and the table's view.
struct TableCheck
{
    machine::VirtualRegister index {};                      ///< The index.
    intermediate::Type indexType = intermediate::Type::I32; ///< I32 for a 32-bit table, I64 for a 64-bit one.
    machine::VirtualRegister view {};                       ///< The table's runtime::TableView.
    runtime::TrapCode code =
        runtime::TrapCode::Unreachable; ///< The trap: UndefinedElement names the index as its subject.
    SpectreGuard spectre = SpectreGuard::Enabled; ///< Whether the pointer is clamped.
};

/// checkTable: `cmp index, [view.size]; jae trap`, the element's address view.data + index × sizeof(Ref),
/// and under SpectreGuard::Enabled `cmovae` replacing it by 0. The size is read by the cmp itself: nothing
/// else reads it.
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

/// loadTableRow: the dispatch row a table slot holds, in one load, then `test row, row` and a trap naming the
/// index where it is null. Nothing selects the row: the store formed it within its rows where it made the
/// slot (runtime::Store::slotOf(), storeRef's clamp), and the slot's pointer is checkTable's, 0 under
/// SpectreGuard::Enabled ahead of a mispredicted check. A misspeculated null row reaches only the first page.
[[nodiscard]] machine::VirtualRegister loadTableRow(Writer const& writer, TableRowLoad const& load);

/// One checkFunctionReference's operands.
struct FunctionReferenceCheck
{
    machine::VirtualRegister reference {};                   ///< The Ref's word, null or not.
    machine::VirtualRegister rows {};                        ///< The store's dispatch rows.
    runtime::TrapCode code = runtime::TrapCode::Unreachable; ///< The trap of a null reference.
    SpectreGuard spectre = SpectreGuard::Enabled;            ///< Whether the row is clamped.
    /// What translation proved of the reference: NonNull omits the test, whose trap could never fire.
    intermediate::Nullness nullness = intermediate::Nullness::MaybeNull;
};

/// checkFunctionReference: a null reference's kind byte traps (`test; je trap`) unless the
/// reference is proved not null (Nullness::NonNull), then the row of the
/// reference's address (word >> 32), rows + address × 24 (P5b Decision D8). The address is never compared to
/// trap, as the store issued it; under SpectreGuard::Enabled it is compared against the rows' capacity
/// (ExecutionState::dispatchCapacity), and at or past it `cmovae` replaces the row's address by 0.
[[nodiscard]] machine::VirtualRegister checkFunctionReference(Writer const& writer,
                                                              FunctionReferenceCheck const& check);

/// The dispatch row of function address @p address (a valid one, zero-extended) in @p rows: rows + address ×
/// sizeof(FunctionDispatch), as `lea t, [a*4]; lea row, [rows + t*8]`.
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

/// loadTableElement: a table slot's word, in one load: the Ref's word as it is.
[[nodiscard]] machine::VirtualRegister loadRef(Writer const& writer,
                                               machine::VirtualRegister pointer,
                                               RefSlotOffsets const& offsets);

/// One storeTableElement's operands.
struct RefStore
{
    machine::VirtualRegister pointer {}; ///< The slot, checkTable's guarded address.
    machine::VirtualRegister word {};    ///< The Ref's word.
    machine::VirtualRegister rows {};    ///< The store's dispatch rows (ExecutionState::dispatchRows).
    RefSlotOffsets offsets {};           ///< Where the slot's fields lie.
    SpectreGuard spectre = SpectreGuard::Enabled; ///< Whether the row is clamped.
};

/// The row a table slot holding @p word has, as the store makes it (runtime::Store::slotOf()):
/// checkFunctionReference's row of the word's address, clamped as it clamps it, replaced by 0 (`movzx k, w;
/// cmp k, Func; cmovne`) unless the word's kind is a function's. The address comes from a register a guest
/// chose, so the row, which a later call_indirect jumps through, is formed only within the rows.
/// @param writer Where the instructions go.
/// @param word The Ref's word.
/// @param rows The store's dispatch rows.
/// @param spectre Whether the address is clamped against the rows' capacity.
/// @return The row, or 0.
[[nodiscard]] machine::VirtualRegister slotRowOf(Writer const& writer,
                                                 machine::VirtualRegister word,
                                                 machine::VirtualRegister rows,
                                                 SpectreGuard spectre);

/// storeTableElement: the word written in one store, then the slot's row (slotRowOf()).
void storeRef(Writer const& writer, RefStore const& store);

/// Which way an execution-state counter moves.
enum class CounterAdjustment : uint8_t
{
    Add,      ///< It is given back: add.
    Subtract, ///< It is charged: sub, whose borrow says it ran out.
};

/// One in-place adjustment of an execution-state counter: the read-modify-write form and its immediate, or
/// none for the register form, whose register (holding the amount) the caller supplies.
struct CounterStep
{
    Mnemonic mnemonic {};                ///< add or sub with a memory destination.
    std::optional<int64_t> immediate {}; ///< The amount as the form's immediate; none for the register form.
};

/// The form that adjusts a counter of @p width by @p amount in memory (CounterFormTable): a sign-extended
/// 8-bit immediate, a 32-bit one up to INT32_MAX, or the register form past it.
/// @param width The counter's width.
/// @param adjustment Whether the amount is added or subtracted.
/// @param amount The amount.
/// @return The form and its immediate.
[[nodiscard]] CounterStep counterStepOf(IntegerWidth width,
                                        CounterAdjustment adjustment,
                                        uint64_t amount) noexcept;

/// The IR's enterFrame: the call depth (`sub [depth], 1; jb trap`) then the stack values (`sub [values],
/// cost; jb trap`), each in place and trapping CallStackExhausted (a trap's exit restores both, so the
/// wrapped count is never read), after the FunctionEntry poll as the reference orders them. The native stack
/// was checked by the prologue (enterFrame()), which must precede the poll: the poll's slow path is a call,
/// which leaves from the frame's bottom.
void chargeFrame(Writer const& writer, uint64_t frameCost);

/// The IR's leaveFrame: the depth and the stack values given back, each in place.
void releaseFrame(Writer const& writer, uint64_t frameCost);

/// The bytes of stack arguments a callee of @p row with @p arguments and @p results takes off the stack as
/// it returns (P5b Decision D7): its stack-argument area under a callee-pop row (StackArgumentCleanup), none
/// under a caller-pop one. A caller re-subtracts them after the call.
[[nodiscard]] uint32_t poppedBytesOf(machine::ConventionRow const& row,
                                     std::span<intermediate::Type const> arguments,
                                     std::span<intermediate::Type const> results,
                                     std::pmr::memory_resource& memory);

/// A value passed to or returned from a call.
struct CallValue
{
    machine::VirtualRegister reg {};                   ///< Its register.
    intermediate::Type type = intermediate::Type::I64; ///< Its type.
};

/// Whether a call's operands end in its signature's types, as Immediates.
enum class TrailingTypes : uint8_t
{
    No,  ///< They do not.
    Yes, ///< The parameter count, each parameter's type, then each result's (CallDispatched's host path).
};

/// What a call sequence emits around its pseudo-instruction.
struct CallShape
{
    Pseudo pseudo;                                 ///< CallDirect, CallDispatched or CallStub.
    CallLayout layout;                             ///< Its operands' layout.
    machine::ConventionRow const& convention;      ///< Its convention.
    std::span<machine::MachineOperand const> lead; ///< Its leading operands.
    std::span<CallValue const> arguments;          ///< Its arguments.
    std::span<intermediate::Type const> results;   ///< Its results' types.
    TrailingTypes types = TrailingTypes::No;       ///< Whether its types follow as Immediates.
    /// The outgoing bytes the call needs at least, beyond its own arguments and results: a dispatched call's
    /// host-call path calls CallHost under the host convention from the same frame bottom.
    uint32_t minimumOutgoing = 0;
};

/// A call under @p shape: stack arguments stored to the outgoing area, the result area's pointer passed
/// when the convention returns through one, the pseudo-instruction with an argument at each register's
/// position and a result at each result register's, the call site recorded with the outgoing bytes it needs,
/// and the results in memory loaded after it.
/// @return The results' registers, in order.
std::pmr::vector<machine::VirtualRegister> emitCall(Writer const& writer, CallShape const& shape);

/// A direct call's callee: a function of the module.
struct DirectCallee
{
    uint32_t codeIndex = 0; ///< Its code index.
    /// Whether it returns with the caller's InstanceContext (translation::contextOnReturnOf()): Kept spares
    /// the call its reload in an AfterEveryCall module.
    machine::ContextOnReturn onReturn = machine::ContextOnReturn::MayDiffer;
};

/// callDirect: a call of the module's function @p callee.
std::pmr::vector<machine::VirtualRegister> callDirect(Writer const& writer,
                                                      CallConventions const& conventions,
                                                      DirectCallee const& callee,
                                                      std::span<CallValue const> arguments,
                                                      std::span<intermediate::Type const> results);

/// callIndirect: a call through the dispatch row @p row (loadTableRow's or checkFunctionReference's), whose
/// host-call path reads the function address from the row; then r14 restored.
std::pmr::vector<machine::VirtualRegister> callIndirect(Writer const& writer,
                                                        CallConventions const& conventions,
                                                        machine::VirtualRegister row,
                                                        std::span<CallValue const> arguments,
                                                        std::span<intermediate::Type const> results);

/// callImport: a call of imported function @p function, through its address in the instance's function
/// table and its dispatch row; then r14 restored.
std::pmr::vector<machine::VirtualRegister> callImport(Writer const& writer,
                                                      CallConventions const& conventions,
                                                      uint32_t function,
                                                      std::span<CallValue const> arguments,
                                                      std::span<intermediate::Type const> results);

/// How the prologue accounts for the frame (Pseudo::Entry's second Immediate): not at all, charged and given
/// back at every exit, or only checked, which stores nothing (intermediate::FrameAccounting::CheckedOnly).
enum class EntryFrame : uint8_t
{
    None,   ///< The entry accounts for no frame.
    Charge, ///< The depth and the stack values charged.
    Check,  ///< Both tested as the charge would test them, neither stored.
};

/// What a tail call passes on of its own function (P5b Decision D7).
struct TailFrame
{
    uint32_t incomingBytes = 0; ///< The function's own stack-argument bytes, which its caller gave it.
    /// The caller's result area's pointer, which the function was passed and passes on unchanged: the
    /// callee's results are the function's; none where the results fit the registers.
    std::optional<machine::VirtualRegister> resultPointer {};
};

/// A tail call of the module's function of code index @p codeIndex, reached by @p jump (TailCallDirect):
/// its stack arguments stored to the outgoing area, its register arguments and the forwarded result pointer
/// at their positions; it ends the block.
void tailCallDirect(Writer const& writer,
                    CallConventions const& conventions,
                    uint32_t codeIndex,
                    TailJump jump,
                    TailFrame const& frame,
                    std::span<CallValue const> arguments,
                    std::span<intermediate::Type const> results);

/// A tail call through the dispatch row @p row (loadTableRow's or checkFunctionReference's)
/// (TailCallDispatched), whose host-call path reads the function address from the row.
void tailCallIndirect(Writer const& writer,
                      CallConventions const& conventions,
                      machine::VirtualRegister row,
                      TailFrame const& frame,
                      std::span<CallValue const> arguments,
                      std::span<intermediate::Type const> results);

/// A tail call of imported function @p function, through its dispatch row (TailCallDispatched): compiled
/// code is jumped to with the row's context, a host function called and its results returned.
void tailCallImport(Writer const& writer,
                    CallConventions const& conventions,
                    uint32_t function,
                    TailFrame const& frame,
                    std::span<CallValue const> arguments,
                    std::span<intermediate::Type const> results);

/// callStub: runtime stub @p stub with the execution state, the instance context and @p operands (each a
/// 64-bit word), under the host convention; a status other than StubSucceeded leaves through the trap exit.
/// @return The stub's value.
machine::VirtualRegister callStub(Writer const& writer,
                                  CallConventions const& conventions,
                                  RuntimeStub stub,
                                  std::span<machine::VirtualRegister const> operands);

/// A throw's stub call (P5b Decision D15), a terminator: runtime stub @p stub (Throw or ThrowReference) with
/// the execution state, the instance context and @p operands (each a 64-bit word), under the host convention,
/// then Pseudo::ThrowExit on its status: the resume sequence for Resume, the trap exit for anything else. The
/// stub's call is the throw's safepoint; its exception edges are its block's, which the caller sets.
void throwStub(Writer const& writer,
               CallConventions const& conventions,
               RuntimeStub stub,
               std::span<machine::VirtualRegister const> operands);

/// The outgoing bytes a stub call under @p host with @p operands operands needs: its stack arguments and,
/// for a convention that returns StubResult through memory, the result area.
[[nodiscard]] uint32_t stubOutgoingBytes(machine::ConventionRow const& host,
                                         std::size_t operands,
                                         std::pmr::memory_resource& memory);

// --- Encode-time sequences --------------------------------------------------------------------------------

/// One row an Assembler emitted, for the shape tests: its form, and its condition when it has one.
struct TraceEntry
{
    Mnemonic mnemonic = Mnemonic::Ud2;         ///< The form.
    std::optional<ConditionCode> condition {}; ///< A jcc's, cmovcc's or setcc's condition.
    uint64_t offset = 0;                       ///< Where its first byte is in the buffer.
};

/// Emits encoding rows into a code buffer, recording the first refusal (a compiler bug) and, when given a
/// trace, each row emitted, for the shape tests.
class Assembler
{
  public:
    /// An assembler into @p buffer, branching to @p blockLabels.
    /// @param buffer The module's code buffer.
    /// @param blockLabels Per block, its label.
    /// @param trace Where each emitted row is recorded; null for none.
    /// @param constants Per constant of the function (MachineFunction::addConstant()), its label; none
    /// outside
    ///        a function.
    /// @param encoding How it encodes an XMM instruction: Vex emits every legacy SSE form with a VEX form of
    ///        the same operands as that form (sameShapeVexFormOf(): the moves, spills and reloads among
    ///        them), so that code for AVX holds no legacy SSE (P5b D10).
    /// @param vectorConstants Per V128 constant of the function (MachineFunction::addVectorConstant()), its
    ///        entry's label in the module's VectorConstantPool; none outside a function.
    Assembler(machine::CodeBuffer& buffer,
              std::span<machine::CodeLabel const> blockLabels,
              std::pmr::vector<TraceEntry>* trace,
              std::span<machine::CodeLabel const> constants = {},
              VectorEncoding encoding = VectorEncoding::Legacy,
              std::span<machine::CodeLabel const> vectorConstants = {}) noexcept:
        _buffer { &buffer },
        _blockLabels { blockLabels },
        _constants { constants },
        _vectorConstants { vectorConstants },
        _trace { trace },
        _encoding { encoding }
    {
    }

    /// Emits @p mnemonic with its explicit @p operands; a ConstantOperand names its constant's label.
    void emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands);

    /// Emits @p legacy (its VEX form of the same operands under VEX and EVEX encodings) with its explicit
    /// @p operands; a ConstantOperand names @p constants' labels in place of the function's (a jump table's
    /// own label).
    /// A memory operand that may fault (FaultMode::MayFault) records a fault site at the instruction's first
    /// byte, the step countdown in the execution state (translation stores it before every such access).
    void emit(Mnemonic legacy,
              std::span<machine::MachineOperand const> operands,
              std::span<machine::CodeLabel const> constants);

    /// Emits @p legacy (its VEX form of the same operands under VEX and EVEX encodings) with its explicit
    /// @p operands and what the instance asks of EVEX, @p options (a write mask, {z}, a broadcast): an
    /// allocated instruction's MachineInstruction::options.
    void emit(Mnemonic legacy, std::span<machine::MachineOperand const> operands, EvexOptions const& options);

    /// @copydoc emit(Mnemonic, std::span<machine::MachineOperand const>)
    void emit(Mnemonic mnemonic, std::initializer_list<machine::MachineOperand> operands);

    /// A jump of @p mnemonic (Jmp or Jcc with @p condition) to @p label, which need be no block's.
    void jumpTo(machine::CodeLabel label, std::optional<ConditionCode> condition = std::nullopt);

    /// A call (rel32) of @p label.
    void callTo(machine::CodeLabel label);

    /// A new label.
    [[nodiscard]] machine::CodeLabel label() { return _buffer->createLabel(); }

    /// Binds @p label here.
    void bind(machine::CodeLabel label) { _buffer->bind(label); }

    /// The buffer.
    [[nodiscard]] machine::CodeBuffer& buffer() const noexcept { return *_buffer; }

    /// The label of @p block (Require: one of the function's).
    [[nodiscard]] machine::CodeLabel blockLabel(machine::BlockId block) const noexcept;

    /// The first refusal; none while every row encoded.
    [[nodiscard]] std::optional<EncodeError> failure() const noexcept { return _failure; }

    /// How it encodes an XMM instruction (D10).
    [[nodiscard]] VectorEncoding encoding() const noexcept { return _encoding; }

  private:
    /// Emits @p legacy (as the public emit() does) with its explicit @p operands, @p constants' labels for
    /// its ConstantOperands and @p options asked of EVEX.
    void emit(Mnemonic legacy,
              std::span<machine::MachineOperand const> operands,
              std::span<machine::CodeLabel const> constants,
              EvexOptions const& options);

    void record(Mnemonic mnemonic,
                std::expected<void, EncodeError> const& encoded,
                uint64_t offset,
                std::optional<ConditionCode> condition = std::nullopt);

    machine::CodeBuffer* _buffer;
    std::span<machine::CodeLabel const> _blockLabels;
    std::span<machine::CodeLabel const> _constants;       ///< Per constant of the function, its label.
    std::span<machine::CodeLabel const> _vectorConstants; ///< Per V128 constant of the function, its label.
    std::pmr::vector<TraceEntry>* _trace;
    VectorEncoding _encoding; ///< How it encodes an XMM instruction (D10).
    std::optional<EncodeError> _failure {};
};

/// A path the encoder places after a function's body: its label and what it does.
struct OutOfLinePath
{
    /// What kind of path.
    enum class Kind : uint8_t
    {
        TrapSubject,  ///< A trap site that also stores a subject register.
        PollSlow,     ///< A poll's slow path.
        CopyMemory,   ///< memory.copy's out-of-line path: the stub on the stored operands.
        FillMemory,   ///< memory.fill's out-of-line path: the stub on the stored operands.
        HostCall,     ///< A dispatched call's host-call path.
        TailHostCall, ///< A dispatched tail call's host-call path, which returns the host's results.
        TailShuffle,  ///< A tail call's move of the frame link and its arguments, in a link-only range.
        JumpTable,    ///< A switch's jump table.
        EntryPoll,    ///< The FunctionEntry poll's slow path, before the frame.
    };

    Kind kind = Kind::TrapSubject; ///< Which.
    machine::CodeLabel label {};   ///< Where it starts.
    machine::CodeLabel resume {};  ///< Where it returns to (PollSlow, HostCall).
    /// HostCall, where the function records exception sites: the dispatched call's in-line return address,
    /// its site, which the host path's CallHost records as its exit (P5b Decision D15).
    std::optional<machine::CodeLabel> site {};
    /// PollSlow and EntryPoll: where an exhausted countdown enters, its borrow undone, before label.
    machine::CodeLabel exhausted {};
    /// CopyMemory and FillMemory: where a range past its offset span (copyOffsetSpanOf()) enters to be
    /// checked against the memories' bytes (copyMemorySlowPath(), fillMemorySlowPath()), and where it then
    /// returns to; none where it checks them inline.
    std::optional<std::pair<machine::CodeLabel, machine::CodeLabel>> pastSpan {};
    uint32_t instruction = 0;                        ///< The instruction it belongs to.
    runtime::TrapCode code {};                       ///< TrapSubject: its trap.
    runtime::PollSite pollSite {};                   ///< PollSlow: the poll's site.
    std::optional<machine::PhysicalRegister> reg {}; ///< TrapSubject: the subject; PollSlow: the countdown.
    std::optional<machine::PhysicalRegister> countdown {}; ///< TrapSubject: the countdown it stores first.
};

/// How much of a function's frame is built where code runs, which decides the frame description, and so the
/// code range, its out-of-line paths belong to.
enum class FramePhase : uint8_t
{
    /// Before the callee-saved registers are pushed: only rbp is pushed and established. The prologue's
    /// checks, and the FunctionEntry poll's slow path and every exit from them, which finish() places in a
    /// range of their own that says so (an exit there described by the function's frame would pop registers
    /// never pushed).
    PreFrame,
    Body, ///< Once the frame is built: the body and its out-of-line paths, in the function's range.
};

/// How many FramePhase enumerators there are.
inline constexpr auto FramePhaseCount = std::size_t { std::to_underlying(FramePhase::Body) } + 1;

/// What the condition flags hold where the encoder expands a pseudo-instruction.
enum class ConditionFlags : uint8_t
{
    Unknown,         ///< Nothing the expansion may use: a Branch tests its condition (test r32, r32).
    ZeroOfCondition, ///< ZF is set iff the low 32 bits of the Branch's condition are zero: the instruction
                     ///< just before, in the same block and without a move between, wrote that register
                     ///< and set ZF by it (ZeroFlagWriters).
};

/// The instructions whose ZF tells whether the 32-bit result they write to their first operand, a register,
/// is zero (Intel SDM Vol. 2: add, sub, and, or and xor set ZF by their result). A Branch on that register
/// right after one needs no test of its own: a loop's counter (`sub esi, 1; jne`) is the case.
inline constexpr auto ZeroFlagWriters = std::to_array<Mnemonic>({
    Mnemonic::Add32RR, Mnemonic::Add32RM,  Mnemonic::Add32RI,  Mnemonic::Add32RI8, Mnemonic::Sub32RR,
    Mnemonic::Sub32RM, Mnemonic::Sub32RI,  Mnemonic::Sub32RI8, Mnemonic::And32RR,  Mnemonic::And32RM,
    Mnemonic::And32RI, Mnemonic::And32RI8, Mnemonic::Or32RR,   Mnemonic::Or32RM,   Mnemonic::Or32RI,
    Mnemonic::Or32RI8, Mnemonic::Xor32RR,  Mnemonic::Xor32RM,  Mnemonic::Xor32RI,  Mnemonic::Xor32RI8,
});

/// What the encode-time sequences of one function share.
class FunctionEmitter
{
  public:
    /// An emitter for @p function with @p frame.
    FunctionEmitter(Assembler& assembler,
                    machine::MachineFunction const& function,
                    machine::FrameLayout const& frame,
                    CallConventions const& conventions,
                    machine::ModuleLabels const& labels,
                    std::pmr::memory_resource& memory);

    /// The assembler.
    [[nodiscard]] Assembler& assembler() const noexcept { return *_assembler; }

    /// The frame.
    [[nodiscard]] machine::FrameLayout const& frame() const noexcept { return *_frame; }

    /// The label of a trap site of @p code without a subject, shared within the function's @p phase.
    /// @param countdown The register of the step countdown the site stores first; none when the execution
    ///        state holds it.
    [[nodiscard]] machine::CodeLabel trapSiteOf(runtime::TrapCode code,
                                                FramePhase phase,
                                                std::optional<machine::PhysicalRegister> countdown);

    /// The label every failed stub of @p phase branches to: straight to the trap exit.
    [[nodiscard]] machine::CodeLabel pendingExit(FramePhase phase) const noexcept
    {
        return _pendingExits[std::to_underlying(phase)];
    }

    /// Defers @p path until after the body.
    void defer(OutOfLinePath const& path) { _deferred.push_back(path); }

    /// Whether the function records exception sites, so that its stub calls that may unwind record the exit
    /// frame and take Resume (P5b Decisions D15, D17): where it has safepoints at all.
    [[nodiscard]] bool recordsExits() const noexcept { return !_function->safepoints().empty(); }

    /// The label a stub's status that may be Resume (P5b Decision D15) takes when it is not StubSucceeded, in
    /// rax: on to the resume sequence for Resume, else to the pending exit (finish() emits it, once named).
    [[nodiscard]] machine::CodeLabel unwoundExit();

    /// Enters landing pad @p block, whose label was just bound: endbr64, then r14 from the context slot
    /// (P5b Decision D15). Nothing for a block that is no landing pad.
    void enterBlock(machine::BlockId block);

    /// Whether @p block is a landing pad: the target of an exception edge, which the resume sequence enters
    /// by an indirect jump.
    [[nodiscard]] bool isLandingPad(machine::BlockId block) const noexcept
    {
        return _landingPads[std::to_underlying(block)] == BlockEntry::LandingPad;
    }

    /// The prologue (enterFrame()).
    void prologue();

    /// Expands the pseudo-instruction at @p instruction, whose next block in the layout is @p next.
    /// @param flags What the condition flags hold as it starts: a Branch whose condition's zero flag they
    ///              already hold branches on them without a test.
    void expand(uint32_t instruction, std::optional<machine::BlockId> next, ConditionFlags flags);

    /// Emits every deferred path and trap site, after the body: the body's in the function's range, then the
    /// pre-frame range (FramePhase::PreFrame) with the entry poll's slow path and the pre-frame exits, left
    /// open so that what follows before the next frame lies in it. Counts each path and jump table entry on
    /// @p poll.
    /// @return Nothing; or Cancelled.
    [[nodiscard]] std::expected<void, CompileError> finish(CancellationPoll& poll);

    /// The function.
    [[nodiscard]] machine::MachineFunction const& function() const noexcept { return *_function; }

    /// The conventions.
    [[nodiscard]] CallConventions const& conventions() const noexcept { return _conventions; }

    /// The module's labels.
    [[nodiscard]] machine::ModuleLabels const& labels() const noexcept { return *_labels; }

    /// What the temporaries allocate from.
    [[nodiscard]] std::pmr::memory_resource& memory() const noexcept { return *_memory; }

  private:
    /// One shared trap site: its phase, its trap, the countdown it stores and its label.
    struct TrapSite
    {
        FramePhase phase = FramePhase::Body;
        runtime::TrapCode code {};
        std::optional<machine::PhysicalRegister> countdown {}; ///< The countdown it stores first.
        machine::CodeLabel label {};
    };

    /// Whether a phase's pending exit is emitted.
    enum class PendingExit : uint8_t
    {
        Omitted, ///< No: nothing of the phase branches to it (a function without an entry poll's slow path).
        Emitted, ///< Yes.
    };

    /// How control enters a block.
    enum class BlockEntry : uint8_t
    {
        Direct,     ///< By branches and fall-through alone.
        LandingPad, ///< An exception's landing pad (P5b Decision D15): by the resume sequence's jmp.
    };

    /// Emits the trap sites of @p phase and, unless @p pending omits it, its pending exit.
    void emitExits(FramePhase phase, PendingExit pending);

    /// The resume sequence, at unwoundExit() (P5b Decision D15).
    void resumeSequence();

    Assembler* _assembler;
    machine::MachineFunction const* _function;
    machine::FrameLayout const* _frame;
    CallConventions _conventions;
    machine::ModuleLabels const* _labels;
    std::pmr::memory_resource* _memory;
    std::pmr::vector<TrapSite> _trapSites;
    std::pmr::vector<OutOfLinePath> _deferred;
    std::array<machine::CodeLabel, FramePhaseCount> _pendingExits; ///< Per FramePhase.
    std::optional<machine::CodeLabel> _unwoundExit {};             ///< unwoundExit(), once named.
    std::pmr::vector<BlockEntry> _landingPads;                     ///< Per block, how it is entered.
};

/// A stack allocation: the bytes taken, and the bytes the code under it touches below the new rsp before it
/// touches anything in between (a slow path's area, a call's return address).
struct StackAllocation
{
    uint64_t bytes = 0; ///< The bytes allocated below rsp.
    uint64_t below = 0; ///< The bytes touched below the allocation first, at most.
};

/// Allocates @p allocation's bytes of stack below rsp in one instruction that moves rsp: one sub (through
/// @p counter past INT32_MAX), after, past ProbePageBytes, a loop that walks @p cursor down from rsp a page
/// at a time and touches each page, top down, as Windows' guard pages require of every OS row. rsp moves
/// once, so an unwinder stopped anywhere in the loop finds it where the instructions before left it (one
/// record describes the whole allocation). When the rest past the loop's pages and the area below it together
/// pass a page, it touches the new rsp too, so that what is touched below the allocation first never lies
/// past the guard page.
/// @param counter The loop's count, and the size past INT32_MAX: a register free here, which it clobbers.
/// @param cursor The page the loop touches: another register free here, which it clobbers.
void allocateStack(Assembler& assembler, StackAllocation allocation, Gpr counter, Gpr cursor);

/// Releases the @p allocated bytes a frame's prologue allocated below its pushes, rsp at the bottom of the
/// frame's body: `add rsp, allocated`, nothing where it allocated none; the first instruction of the
/// canonical epilogue, the pops after it. rsp goes back from itself, not from the frame pointer: an rsp
/// written from rbp just before the pops and the ret that read through it cost a call-bound guest up to 15 %
/// on Zen 5 (#248). Only an allocation no imm32 holds goes back from the frame pointer, by `lea rsp, [rbp −
/// framePointerAbove]`.
/// @param framePointerAbove The bytes from the pushes' bottom up to the frame pointer.
void releaseStack(Assembler& assembler, uint64_t allocated, int64_t framePointerAbove);

/// The prologue, one shape for every host ABI (P7 Task 4: one Windows' unwind codes can describe): push rbp
/// and mov rbp, rsp; the entry's steps the Entry pseudo-instruction asks for, in the reference's order (the
/// FunctionEntry poll, the call depth, the stack values); the native stack check
/// `rsp − frameBytes` against ExecutionState::nativeStackFloor (the limit with StubReserveBytes folded in),
/// trapping CallStackExhausted from the pre-frame range (FramePhase::PreFrame), before anything else is
/// pushed; then the callee-saved registers pushed below the frame pointer (the slots the top of the frame
/// body); then the rest of the frame (allocateStack()). Every instruction that builds the frame is recorded
/// (CodeBuffer::recordUnwind()).
void enterFrame(FunctionEmitter& emitter);

/// The stack a function's entry takes before its frame is allocated, at most: what its caller pushed (the
/// return address), the saved frame pointer, and the entry poll's slow path (entrySlowPath()) with the
/// arguments it keeps across the host call. With StubStackBudgetBytes for the stub itself it must fit
/// StubReserveBytes, which every caller's native check keeps free below its own frame.
[[nodiscard]] uint64_t entryPathBytes(CallConventions const& conventions, std::pmr::memory_resource& memory);

/// The registers a poll's slow path keeps around its host call: every allocatable register the host
/// convention clobbers that the Safepoint convention preserves (all but PollScratch), General then Float
/// (the Float ones of @p conventions' floats).
/// @param conventions The function's conventions.
/// @param memory What the list allocates from.
/// @return The registers.
[[nodiscard]] std::pmr::vector<machine::PhysicalRegister> pollKeptRegisters(
    CallConventions const& conventions, std::pmr::memory_resource& memory);

/// The stack a poll's slow path takes below its function's frame: the outgoing area of its stub call and the
/// slots of pollKeptRegisters(). With StubStackBudgetBytes for the stub it must fit StubReserveBytes.
/// @param conventions The function's conventions.
/// @param memory What the computation allocates from.
/// @return The bytes.
[[nodiscard]] uint64_t pollPathBytes(CallConventions const& conventions, std::pmr::memory_resource& memory);

/// The stack a runtime stub other than a host call may take below its caller on x86-64: its row of
/// machine::StubStackBudgetTable, which StackBounds.stubReserveCoversEveryStub measures every stub against by
/// stack painting.
inline constexpr auto StubStackBudgetBytes = machine::stubStackBudgetBytes(machine::Architecture::X64);

/// The FunctionEntry poll's slow path, before the frame, in the pre-frame range: every argument register of
/// the internal convention kept on the reserve, callStubNow(PollSlow), a failed status to the trap exit
/// through the pre-frame pending exit, the arguments restored, back to the prologue.
void entrySlowPath(FunctionEmitter& emitter, OutOfLinePath const& path);

/// The epilogue, the canonical one an unwinder recognizes and the only way out of a body: add rsp, k back to
/// the n pushes over the k bytes the prologue allocated below them (nothing where it allocated none; lea rsp,
/// [rbp − 8n] where k needs more than an imm32), the pops in reverse, pop rbp, ret.
/// @param popped The function's own stack-argument bytes, which `ret imm16` pops (P5b Decision D7).
void leaveFrame(FunctionEmitter& emitter, uint32_t popped);

/// A tail call (TailCallDirect or TailCallDispatched at @p instruction; P5b Decision D7): through a row, the
/// host check first (a host row's path out of line, which calls it and returns its results) and r14 from the
/// row; then the callee-saved registers restored from their slots (mov, never pop). A call that keeps its
/// stack-argument area moves its stack arguments above the frame link and leaves by the canonical epilogue's
/// jumping form, `lea rsp, [rbp]; pop rbp`, then `jmp rel32` or `rex.w jmp r11`. One that resizes the area
/// jumps to its shuffle out of line (tailShufflePath()). Nothing is written below rsp.
void tailCall(FunctionEmitter& emitter, uint32_t instruction);

/// A resizing tail call's shuffle, in its function's link-only range: the frame link (the saved rbp and the
/// return address) copied up or down by the areas' difference, a multiple of 16, and rbp switched to it; the
/// stack arguments moved above it; the canonical epilogue's jumping form. The outgoing area the selection
/// reserved (twice the callee's area) keeps the moved link clear of the arguments still to move.
void tailShufflePath(FunctionEmitter& emitter, OutOfLinePath const& path);

/// A Pseudo::Poll's registers: its countdown, decremented in place, and the interrupt flag's address; a
/// Pseudo::PollCountdown's countdown alone, which tests no flag.
struct PollRegisters
{
    machine::PhysicalRegister steps; ///< The countdown.
    /// The interrupt flag's address (intermediate::Operation::InterruptFlagAddress); none for a
    /// PollCountdown.
    std::optional<machine::PhysicalRegister> flag;
};

/// The poll fast path (P5 Decision "Poll fast path"): cmp byte [flag], 0, jne slow, then the countdown
/// decremented and tested; the slow path (pollSlowPath()) out of line. pollStored loads the flag's address
/// into rax first, and charges the countdown the execution state holds.
/// @param registers The countdown's and the flag address's registers; none for pollStored.
void poll(FunctionEmitter& emitter, uint32_t instruction, std::optional<PollRegisters> registers);

/// A poll's slow path: the countdown stored, callStub(PollSlow) with the poll site, a failed status to the
/// trap exit, the countdown reloaded, back to the fast path's end.
void pollSlowPath(FunctionEmitter& emitter, OutOfLinePath const& path);

/// memory.copy of operands below 2^32 (Pseudo::CopyMemory, Pseudo::SharedCopyMemory): its count of 1 to
/// BulkPollBytes bytes, no interrupt raised, both ranges within their memories, then its granule's step taken
/// from the stored countdown, and the copy through ExecutionState::copyBytes, or a shared one's by rep movsb
/// (through ExecutionState::sharedCopyBytes, the vector kernel, where the destination starts within the
/// source, which must copy from the end down); the same checks in
/// the same order as the MemoryCopy stub's one-granule path, which every copy that fails one of them takes
/// out of line (copyMemorySlowPath()). Under SpectreGuard::Enabled a mispredicted range check copies no
/// bytes: the count is clamped to 0. Where the memories' declared minimum has an offset span
/// (copyOffsetSpanOf()), both ends are first tested against it through their bitwise or: a copy within it
/// reads no bound and, under the guard, masks its offsets and count instead of clamping (no mask changes
/// them, and a mispredicted test copies within the minimum), so neither its branch nor the count the copy
/// reads waits on its ends or a load; a copy past the span is checked against the memories' bytes out of
/// line.
void copyMemory(FunctionEmitter& emitter, uint32_t instruction);

/// memory.copy's out-of-line paths: the ranges of a copy past its offset span checked against
/// their bytes and back to the fast path (where it has that tier); then the borrow of an exhausted countdown
/// undone, the stub's operands stored
/// in ExecutionState::stubOperands, ExecutionState::copyStored (sharedCopyStored for a shared copy) called, a
/// failed status to the trap exit, back to the fast path's end.
void copyMemorySlowPath(FunctionEmitter& emitter, OutOfLinePath const& path);

/// memory.fill of operands below 2^32 (Pseudo::FillMemory, Pseudo::SharedFillMemory), as copyMemory(): its
/// count of 1 to BulkPollBytes bytes, no interrupt raised, its range within its memory (or both its ends
/// below its offset span, masked under the guard), then its granule's step taken from the stored countdown,
/// and the fill through ExecutionState::fillBytes (sharedFillBytes for a shared memory: the fill kernel),
/// the byte zero-extended; the same checks in the same order as the MemoryFill stub's one-granule path,
/// which every fill that fails one of them takes out of line (fillMemorySlowPath()). Under
/// SpectreGuard::Enabled a mispredicted range check fills no bytes: the count is clamped to 0.
void fillMemory(FunctionEmitter& emitter, uint32_t instruction);

/// memory.fill's out-of-line paths, as copyMemorySlowPath(): the range of a fill past its offset span checked
/// against the memory's bytes and back to the fast path; then the borrow of an exhausted countdown undone,
/// the stub's operands stored in ExecutionState::stubOperands, ExecutionState::fillStored (sharedFillStored
/// for a shared memory) called, a failed status to the trap exit, back to the fast path's end.
void fillMemorySlowPath(FunctionEmitter& emitter, OutOfLinePath const& path);

// Atomics of a shared memory (the threads proposal, D3: the C++11 sequentially consistent mapping;
// LoweringAtomics.cpp). A load is a plain mov or movzx (selection's Load emitter), a store an xchg, an add a
// lock xadd, a sub a lock xadd of the negated operand, an exchange an xchg, a compare-exchange a lock cmpxchg
// with the expected value in rax, and an and, or or xor a lock cmpxchg loop (Pseudo::AtomicLoop). Where
// nothing reads its result, an add, sub, and, or or xor is that one instruction under lock in memory, of a
// register or of a constant that fits a sign-extended imm8. atomic.fence is mfence. An unshared memory's
// read-modify-write is a plain load, operation and store (translation's binary::UnsharedLowering::Plain),
// which selection folds into the same instruction without the lock (StoredReadModifyWrite).

/// Whether a read-modify-write in memory takes the lock prefix.
enum class Locking : uint8_t
{
    Plain,  ///< No lock: an unshared memory's, which no other agent observes.
    Locked, ///< lock: a shared memory's atomic.
};

/// What a read-modify-write in memory reads besides the memory.
enum class InMemoryOperand : uint8_t
{
    Register,  ///< A register of the access's width.
    Immediate, ///< A sign-extended imm8 (inMemoryImmediateOf()).
};

/// How an atomic read-modify-write lowers.
enum class AtomicLowering : uint8_t
{
    ExchangeAdd,         ///< lock xadd of a copy of the operand.
    NegatedExchangeAdd,  ///< neg of a copy of the operand, then lock xadd: a sub.
    Exchange,            ///< xchg of a copy of the operand.
    CompareExchangeLoop, ///< The operation in a lock cmpxchg loop (Pseudo::AtomicLoop).
};

/// One atomic read-modify-write's lowering.
struct AtomicReadModifyWriteRow
{
    binary::AtomicOperation operation; ///< The read-modify-write.
    AtomicLowering lowering;           ///< How it lowers.
    Mnemonic loop32 = Mnemonic::Ud2;   ///< A loop's operation on a 1-, 2- or 4-byte access; Ud2 for none.
    Mnemonic loop64 = Mnemonic::Ud2;   ///< A loop's operation on an 8-byte access; Ud2 for none.
    /// Its lock form in memory by access width (AtomicWidthTable's order), for when nothing reads its result;
    /// Ud2 for none.
    std::array<Mnemonic, 4> unused { Mnemonic::Ud2, Mnemonic::Ud2, Mnemonic::Ud2, Mnemonic::Ud2 };
    /// The same of a constant, its imm8 sign-extended to the width (inMemoryImmediateOf()); Ud2 for none.
    std::array<Mnemonic, 4> unusedImmediate { Mnemonic::Ud2, Mnemonic::Ud2, Mnemonic::Ud2, Mnemonic::Ud2 };
    /// The unused column's forms without the lock, for an unshared memory (Locking::Plain); Ud2 for none.
    std::array<Mnemonic, 4> plain { Mnemonic::Ud2, Mnemonic::Ud2, Mnemonic::Ud2, Mnemonic::Ud2 };
    /// The unusedImmediate column's forms without the lock; Ud2 for none.
    std::array<Mnemonic, 4> plainImmediate { Mnemonic::Ud2, Mnemonic::Ud2, Mnemonic::Ud2, Mnemonic::Ud2 };
};

/// Every read-modify-write, in binary::AtomicOperation order from Add.
inline constexpr auto AtomicReadModifyWriteTable = std::to_array<AtomicReadModifyWriteRow>({
    { .operation = binary::AtomicOperation::Add,
      .lowering = AtomicLowering::ExchangeAdd,
      .unused = { Mnemonic::LockAdd8MR, Mnemonic::LockAdd16MR, Mnemonic::LockAdd32MR, Mnemonic::LockAdd64MR },
      .unusedImmediate = { Mnemonic::LockAdd8MI,
                           Mnemonic::LockAdd16MI8,
                           Mnemonic::LockAdd32MI8,
                           Mnemonic::LockAdd64MI8 },
      .plain = { Mnemonic::Add8MR, Mnemonic::Add16MR, Mnemonic::Add32MR, Mnemonic::Add64MR },
      .plainImmediate = { Mnemonic::Add8MI, Mnemonic::Add16MI8, Mnemonic::Add32MI8, Mnemonic::Add64MI8 } },
    { .operation = binary::AtomicOperation::Sub,
      .lowering = AtomicLowering::NegatedExchangeAdd,
      .unused = { Mnemonic::LockSub8MR, Mnemonic::LockSub16MR, Mnemonic::LockSub32MR, Mnemonic::LockSub64MR },
      .unusedImmediate = { Mnemonic::LockSub8MI,
                           Mnemonic::LockSub16MI8,
                           Mnemonic::LockSub32MI8,
                           Mnemonic::LockSub64MI8 },
      .plain = { Mnemonic::Sub8MR, Mnemonic::Sub16MR, Mnemonic::Sub32MR, Mnemonic::Sub64MR },
      .plainImmediate = { Mnemonic::Sub8MI, Mnemonic::Sub16MI8, Mnemonic::Sub32MI8, Mnemonic::Sub64MI8 } },
    { .operation = binary::AtomicOperation::And,
      .lowering = AtomicLowering::CompareExchangeLoop,
      .loop32 = Mnemonic::And32RR,
      .loop64 = Mnemonic::And64RR,
      .unused = { Mnemonic::LockAnd8MR, Mnemonic::LockAnd16MR, Mnemonic::LockAnd32MR, Mnemonic::LockAnd64MR },
      .unusedImmediate = { Mnemonic::LockAnd8MI,
                           Mnemonic::LockAnd16MI8,
                           Mnemonic::LockAnd32MI8,
                           Mnemonic::LockAnd64MI8 },
      .plain = { Mnemonic::And8MR, Mnemonic::And16MR, Mnemonic::And32MR, Mnemonic::And64MR },
      .plainImmediate = { Mnemonic::And8MI, Mnemonic::And16MI8, Mnemonic::And32MI8, Mnemonic::And64MI8 } },
    { .operation = binary::AtomicOperation::Or,
      .lowering = AtomicLowering::CompareExchangeLoop,
      .loop32 = Mnemonic::Or32RR,
      .loop64 = Mnemonic::Or64RR,
      .unused = { Mnemonic::LockOr8MR, Mnemonic::LockOr16MR, Mnemonic::LockOr32MR, Mnemonic::LockOr64MR },
      .unusedImmediate = { Mnemonic::LockOr8MI,
                           Mnemonic::LockOr16MI8,
                           Mnemonic::LockOr32MI8,
                           Mnemonic::LockOr64MI8 },
      .plain = { Mnemonic::Or8MR, Mnemonic::Or16MR, Mnemonic::Or32MR, Mnemonic::Or64MR },
      .plainImmediate = { Mnemonic::Or8MI, Mnemonic::Or16MI8, Mnemonic::Or32MI8, Mnemonic::Or64MI8 } },
    { .operation = binary::AtomicOperation::Xor,
      .lowering = AtomicLowering::CompareExchangeLoop,
      .loop32 = Mnemonic::Xor32RR,
      .loop64 = Mnemonic::Xor64RR,
      .unused = { Mnemonic::LockXor8MR, Mnemonic::LockXor16MR, Mnemonic::LockXor32MR, Mnemonic::LockXor64MR },
      .unusedImmediate = { Mnemonic::LockXor8MI,
                           Mnemonic::LockXor16MI8,
                           Mnemonic::LockXor32MI8,
                           Mnemonic::LockXor64MI8 },
      .plain = { Mnemonic::Xor8MR, Mnemonic::Xor16MR, Mnemonic::Xor32MR, Mnemonic::Xor64MR },
      .plainImmediate = { Mnemonic::Xor8MI, Mnemonic::Xor16MI8, Mnemonic::Xor32MI8, Mnemonic::Xor64MI8 } },
    { .operation = binary::AtomicOperation::Exchange, .lowering = AtomicLowering::Exchange },
});

static_assert(
    [] {
        auto expected = std::to_underlying(binary::AtomicOperation::Add);
        for (auto const& row: AtomicReadModifyWriteTable)
            if (std::to_underlying(row.operation) != expected++)
                return false;
        return expected == std::to_underlying(binary::AtomicOperation::Exchange) + 1;
    }(),
    "AtomicReadModifyWriteTable must hold one row per read-modify-write, in AtomicOperation order from Add");

/// The row of read-modify-write @p operation (Require: one of Add to Exchange).
[[nodiscard]] AtomicReadModifyWriteRow const& atomicReadModifyWriteRowOf(
    binary::AtomicOperation operation) noexcept;

/// The forms of an atomic access of one width.
struct AtomicWidthRow
{
    uint8_t size;             ///< The bytes it accesses.
    Mnemonic load;            ///< The zero-extending load: a loop's first read.
    Mnemonic exchange;        ///< xchg.
    Mnemonic exchangeAdd;     ///< lock xadd.
    Mnemonic compareExchange; ///< lock cmpxchg.
    /// What wraps a value to the width, zero-extended: movzx of a narrow one, mov r32 or mov r64. What a
    /// compare-exchange's expected value goes through, and what a narrow xadd's or xchg's result does, whose
    /// write left the register's upper bytes as the operand had them.
    Mnemonic wrap;
};

/// Every atomic access width, narrowest first: index std::countr_zero(size).
inline constexpr auto AtomicWidthTable = std::to_array<AtomicWidthRow>({
    { 1,
      Mnemonic::Movzx32M8,
      Mnemonic::Xchg8MR,
      Mnemonic::Xadd8MR,
      Mnemonic::Cmpxchg8MR,
      Mnemonic::Movzx32R8 },
    { 2,
      Mnemonic::Movzx32M16,
      Mnemonic::Xchg16MR,
      Mnemonic::Xadd16MR,
      Mnemonic::Cmpxchg16MR,
      Mnemonic::Movzx32R16 },
    { 4,
      Mnemonic::Mov32RM,
      Mnemonic::Xchg32MR,
      Mnemonic::Xadd32MR,
      Mnemonic::Cmpxchg32MR,
      Mnemonic::Mov32RR },
    { 8,
      Mnemonic::Mov64RM,
      Mnemonic::Xchg64MR,
      Mnemonic::Xadd64MR,
      Mnemonic::Cmpxchg64MR,
      Mnemonic::Mov64RR },
});

static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, AtomicWidthTable.size()),
                                  [](std::size_t index) {
                                      return AtomicWidthTable[index].size == std::size_t { 1 } << index;
                                  }),
              "AtomicWidthTable must hold the widths 1, 2, 4 and 8, at index log2(size)");

/// The forms of an access of @p size bytes (Require: 1, 2, 4 or 8).
[[nodiscard]] AtomicWidthRow const& atomicWidthOf(uint64_t size) noexcept;

/// checkAlignment: a trap of UnalignedAtomic unless @p index + @p offset is a multiple of @p span, the
/// access's width; test of the index's low bits, or of a lea of them and the offset's, then TrapIf. A span
/// of 1 checks nothing.
/// @param index The access's index, I32 or I64: only its low bits are read.
void checkAlignment(Writer const& writer, machine::VirtualRegister index, uint64_t offset, uint64_t span);

/// An atomic store (D3): xchg of a copy of @p value into @p access, whose implicit lock orders it.
/// @param access The access's memory operand.
/// @param size The bytes it writes.
void atomicStore(Writer const& writer,
                 machine::MachineOperand const& access,
                 machine::VirtualRegister value,
                 uint64_t size);

/// An atomic read-modify-write @p operation of @p size bytes at @p access with @p value, by its
/// AtomicReadModifyWriteTable row: what the bytes held, zero-extended, in a new register.
[[nodiscard]] machine::VirtualRegister atomicReadModifyWrite(Writer const& writer,
                                                             machine::MachineOperand const& access,
                                                             machine::VirtualRegister value,
                                                             binary::AtomicOperation operation,
                                                             uint64_t size);

/// The form in memory of read-modify-write @p operation (AtomicReadModifyWriteRow's unused, unusedImmediate,
/// plain or plainImmediate column).
/// @param operation The read-modify-write: one of Add to Exchange.
/// @param locking Whether it takes the lock prefix.
/// @param operand What it reads besides the memory.
/// @param size The access's bytes: 1, 2, 4 or 8.
/// @return The form; Ud2 where there is none.
[[nodiscard]] Mnemonic inMemoryFormOf(binary::AtomicOperation operation,
                                      Locking locking,
                                      InMemoryOperand operand,
                                      uint64_t size) noexcept;

/// An add, sub, and, or or xor in memory whose result nothing reads, of a register (inMemoryFormOf(),
/// Require: it has one): an atomic's lock form, or an unshared memory's load, operation and store folded.
void readModifyWriteInMemory(Writer const& writer,
                             machine::MachineOperand const& access,
                             machine::VirtualRegister value,
                             binary::AtomicOperation operation,
                             uint64_t size,
                             Locking locking);

/// The imm8 that stands for the constant @p value in an access of @p size bytes: its low byte for a byte
/// access, whose imm8 is the whole operand; for a wider one the value wrapped to the width, where
/// sign-extending a byte gives it back.
/// @param value The operand's bits, as its IR constant holds them.
/// @param size The access's bytes: 1, 2, 4 or 8.
/// @return The imm8, sign-extended; none where the value needs more.
[[nodiscard]] std::optional<int64_t> inMemoryImmediateOf(uint64_t value, uint64_t size) noexcept;

/// readModifyWriteInMemory() of a constant, as an imm8.
/// @param operand The imm8, inMemoryImmediateOf()'s.
void readModifyWriteInMemoryImmediate(Writer const& writer,
                                      machine::MachineOperand const& access,
                                      int64_t operand,
                                      binary::AtomicOperation operation,
                                      uint64_t size,
                                      Locking locking);

/// An atomic compare-exchange of @p size bytes at @p access: lock cmpxchg of @p replacement with @p expected
/// wrapped to the width into rax (Review Focus 4), which then holds what the bytes held, zero-extended: the
/// result, moved out of rax into a new register.
[[nodiscard]] machine::VirtualRegister atomicCompareExchange(Writer const& writer,
                                                             machine::MachineOperand const& access,
                                                             machine::VirtualRegister expected,
                                                             machine::VirtualRegister replacement,
                                                             uint64_t size);

/// Pseudo::AtomicLoop: the operation of its AtomicReadModifyWriteRow on a copy of what rax holds and the
/// operand, then lock cmpxchg of the copy, again while another agent wrote the bytes since rax was read (the
/// cmpxchg reloaded rax then). One pseudo-instruction, so that nothing is spilled or reloaded within the
/// loop.
void atomicLoop(FunctionEmitter& emitter, uint32_t instruction);

/// A trap site: the step countdown stored when the site names it, PendingAbrupt's kind, code and subject
/// presence written in one store, the subject's bits when it has one, then a jump to the trap exit. A site
/// that names no countdown finds it stored: every trap site is preceded by the IR's storeContext or
/// trapCountdown (VerifierErrorCode::CountdownNotStored), and a prologue's trap comes before the function
/// changed it.
void trapSite(FunctionEmitter& emitter,
              runtime::TrapCode code,
              std::optional<machine::PhysicalRegister> subject,
              std::optional<machine::PhysicalRegister> countdown);

/// How a switch keeps its index within its jump table: Pseudo::Switch's guard immediate.
enum class SwitchGuard : uint8_t
{
    Branch,  ///< cmp and jae to the fallback (SpectreGuard::Disabled).
    Clamp,   ///< cmovae of the index to the fallback's entry, the last of count + 1 (SpectreGuard::Enabled).
    Bounded, ///< None: the index's own computation keeps it within the count + 1 entries, speculated or not.
};

/// The jump table of a switch: its SwitchGuard, then lea of the table, movsxd of the entry, add and jmp; the
/// table (one TableEntry32 per entry) deferred after the body.
void switchTable(FunctionEmitter& emitter, uint32_t instruction);

/// Records the return address of the Wasm call just emitted, instruction @p instruction's, where the function
/// has safepoints (machine::CodeBuffer::recordReturnAddress(), P5b Decision D16).
void recordReturnAddress(FunctionEmitter& emitter, uint32_t instruction);

/// The register a host-call path passes a typed leaf host adapter the row's runtime::TypedHostRecord in, and
/// gets its machine::HostAdapterStatus back in: no argument's of the internal convention.
inline constexpr auto HostAdapterRecord = Gpr::R11;

using machine::HostAdapterStatus;

/// Emits the typed leaf host adapter of @p parameters to @p results at @p entry
/// (docs/design/typed-host-functions.md): called from a host-call path, the row in r10 and its record in
/// HostAdapterRecord, it checks the host frame's stack values and polls at FunctionEntry, calls the record's
/// thunk with the arguments as its words under the host convention of @p conventions, polls at HostReturn,
/// and places a single result in its register (several, or a V128, the thunk left in the host scratch),
/// returning its HostAdapterStatus in HostAdapterRecord.
void emitHostAdapter(Assembler& assembler,
                     machine::CodeBuffer& buffer,
                     CallConventions const& conventions,
                     std::span<intermediate::Type const> parameters,
                     std::span<intermediate::Type const> results,
                     machine::CodeLabel entry,
                     std::pmr::memory_resource& memory);

/// A dispatched call: the row's code null takes the host-call path (hostCallPath()) out of line; else r14
/// from the row's context and a call of its code.
void callDispatched(FunctionEmitter& emitter, uint32_t instruction);

/// The host-call path of a dispatched call: its arguments marshalled into ExecutionState::hostScratch as
/// RawValues, callStub(CallHost) with the function address, a failed status to the trap exit, the results
/// read back into their registers or the result area, back to after the call.
void hostCallPath(FunctionEmitter& emitter, OutOfLinePath const& path);

/// A dispatched tail call's host-call path (a host row): hostCallPath()'s marshalling and CallHost, the
/// forwarded result pointer kept in the outgoing area across it, the results to the internal result
/// registers and through that pointer, then the function's epilogue: the frame was released before the
/// call, as the reference's tailCall releases it (P5b Decision D7).
void tailHostCallPath(FunctionEmitter& emitter, OutOfLinePath const& path);

// --- Garbage collection (P20b Task 23; LoweringAggregates.cpp)
// ----------------------------------------------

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

/// Loads the GC heap's view: four loads, the view's address first.
/// @param writer Where the instructions go.
/// @return Its registers.
[[nodiscard]] HeapRegisters loadHeap(Writer const& writer);

/// The heap offset of the object @p reference names: its Ref word's address, zero-extended (D2).
/// @param writer Where the instructions go.
/// @param reference The Ref's word.
/// @return The offset, in a 64-bit register.
[[nodiscard]] machine::VirtualRegister objectOffsetOf(Writer const& writer,
                                                      machine::VirtualRegister reference);

/// An object's offset checked against the heap's bound (D12), as checkObject() left it: what a later access
/// of the same object under the same heapBase reuses rather than checking again (P20b).
struct CheckedObject
{
    machine::VirtualRegister offset {};   ///< The object's offset, zero-extended (objectOffsetOf()).
    machine::VirtualRegister relative {}; ///< The offset less the active half's start, zero-extended.
    uint64_t reach = 0;                   ///< The bytes past the object's start checked so far.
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

/// The heap offset of the object @p reference names, checked against the heap's bound (D12): a trap
/// (HeapCorrupted, which valid code never meets) unless offset - start + @p reach <= bound, in unsigned
/// arithmetic, so that an offset below the active half fails too.
/// @param writer Where the instructions go.
/// @param heap The heap's registers.
/// @param reference The Ref's word.
/// @param reach The bytes past the object's start the access reaches: a field's offset and size.
/// @return The offset, in a 64-bit register.
[[nodiscard]] machine::VirtualRegister checkedObjectOffset(Writer const& writer,
                                                           HeapRegisters const& heap,
                                                           machine::VirtualRegister reference,
                                                           uint64_t reach);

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
    machine::VirtualRegister index {}; ///< The index, an I32 (its register's high half unknown).
    uint64_t elementBytes = 0;         ///< An element's size: 1, 2, 4, 8 or 16.
    runtime::TrapCode code {};         ///< The trap of an index at or past the length.
    SpectreGuard spectre {};           ///< Whether the index is clamped to 0 under misspeculation.
};

/// checkArrayIndex: the index checked against the length of the array, whose header was checked against the
/// heap's bound (checkedArrayLength()), (check.code), clamped to 0 past it under SpectreGuard::Enabled (cmov
/// of the function's 0), and the element's end against the heap's bound (D12).
/// @param writer Where the instructions go.
/// @param check The check.
/// @return heapBase + index × elementBytes: the address the element's loadField and storeField take.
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
    machine::VirtualRegister rows {}; ///< The store's dispatch rows, for CastReferent::Function.
    SpectreGuard spectre {};          ///< Whether a function's row is clamped.
};

/// testCast of an abstract heap: 1 where the reference's kind is one of @p kinds (bit k for RefKind k, bit 0
/// a null's), else 0. A heap's accepted kinds are a mask because they are a property of the kind alone
/// (runtime::CastTable, validate::HeapTable's ranks).
/// @param writer Where the instructions go.
/// @param reference The Ref's word.
/// @param kinds The kinds that pass.
/// @return 1 or 0, an I32.
[[nodiscard]] machine::VirtualRegister testKinds(Writer const& writer,
                                                 machine::VirtualRegister reference,
                                                 uint32_t kinds);

/// testCast of a defined type, without a branch: the referent's TypeId is read where its kind keeps it (a
/// header, or a dispatch row), from the view's zero word for any other kind, and passes where the target is
/// in its supertype display at the target's depth (D11), the display's index clamped so that a shallower
/// display is never read past its end; a null passes where @p cast.nullable says.
/// @param writer Where the instructions go.
/// @param cast The cast.
/// @return 1 or 0, an I32.
[[nodiscard]] machine::VirtualRegister testDefinedCast(Writer const& writer, DefinedCast const& cast);

/// reserveObject (P20b): the inline fast path of an allocation of @p reservation's bytes, without a branch.
/// Where the view's bump pointer plus the bytes stays within its limit, the step countdown the execution
/// state holds is at least the allocation's steps, and the interrupt flag is clear, it stores the bump
/// pointer advanced and the countdown less the steps (cmov of the old values elsewhere, so that both are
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

/// ref.eq: 1 where both words are equal but for their views' bytes (D2), else 0.
[[nodiscard]] machine::VirtualRegister referencesEqual(Writer const& writer,
                                                       machine::VirtualRegister lhs,
                                                       machine::VirtualRegister rhs);

/// ref.i31: the Ref word of an i31 whose payload is @p value's low 31 bits, viewed by any (D2).
[[nodiscard]] machine::VirtualRegister boxI31(Writer const& writer, machine::VirtualRegister value);

/// i31.get_s or i31.get_u (@p extension): the payload of the i31 @p reference, sign-extended from bit 30 or
/// not, an I32.
[[nodiscard]] machine::VirtualRegister unboxI31(Writer const& writer,
                                                machine::VirtualRegister reference,
                                                intermediate::Extension extension);

/// convertView: @p reference with its view's byte @p top, or @p bottom for a null (D2).
[[nodiscard]] machine::VirtualRegister convertView(Writer const& writer,
                                                   machine::VirtualRegister reference,
                                                   binary::AbstractHeapType top,
                                                   binary::AbstractHeapType bottom);

/// Encodes @p function, allocated, with @p frame into @p buffer: what X64Target::encode() runs. The blocks
/// in linearize()'s layout, a jump to the next block left out; before each instruction the moves the
/// allocator inserted (a slot-to-slot one as push and pop of the memory operands); each pseudo-instruction
/// expanded; the out-of-line paths after the body.
/// @param encoding How its XMM instructions are encoded: VEX for a target with AVX (vectorEncodingFor()),
///        the allocator's moves, spills and reloads among them (D10).
/// @param trace Where each emitted row is recorded, for the shape tests; null for none.
/// @return Nothing; or InternalVerificationFailed (pass "encoder") for an instruction no row encodes.
[[nodiscard]] std::expected<void, CompileError> encodeFunction(
    machine::MachineFunction const& function,
    machine::FrameLayout const& frame,
    CallConventions const& conventions,
    VectorEncoding encoding,
    machine::ModuleLabels const& labels,
    machine::CodeBuffer& buffer,
    intermediate::IInterruption const& interruption,
    std::pmr::vector<TraceEntry>* trace,
    std::pmr::memory_resource& memory);

} // namespace isoline::compiler::x86_64
