// SPDX-License-Identifier: Apache-2.0
#pragma once

// The machine layer's register vocabulary, target-independent: the register classes, a physical register as
// a class and a number within it, sets of them, and what an instruction asks of each operand. A target
// names its registers by these numbers (x86-64's Registers.hpp, P6's arm64 one); nothing here knows any
// instruction set. Data only, so that MachineFunction and the targets' tables need nothing of ITarget.

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>

namespace isoline::compiler::machine
{

/// A register file: which registers a value of a type may live in.
enum class RegisterClass : uint8_t
{
    General, ///< Integer and pointer registers: I32, I64, Ref and Pointer values.
    Float,   ///< Floating-point registers: F32 and F64 values.
};

/// The last RegisterClass enumerator.
inline constexpr auto LastRegisterClass = RegisterClass::Float;

/// How many RegisterClass enumerators there are.
inline constexpr auto RegisterClassCount = static_cast<std::size_t>(LastRegisterClass) + 1;

/// How wide a value in a register of its class is: what its spill slot takes, and what its moves move (P5b
/// Decision D4). A V128 is a Float-class value of its own width, not a class of its own.
enum class ValueWidth : uint8_t
{
    Word,   ///< 64 bits at the most: an integer, a pointer, a Ref, a float's bits; an 8-byte slot.
    Vector, ///< 128 bits: a V128; a 16-byte slot, at a 16-byte offset.
};

/// The bytes a value of @p width takes in a spill slot or a move.
/// @param width The width.
/// @return 8 for a word, 16 for a vector.
[[nodiscard]] constexpr uint32_t bytesOf(ValueWidth width) noexcept
{
    return width == ValueWidth::Vector ? 16 : 8;
}

/// The most registers one class of a target may have: what a RegisterSet holds per class.
inline constexpr auto MaximumRegistersPerClass = uint8_t { 64 };

/// A register of the machine: a class, and its number within the class as the target's register file
/// numbers it (x86-64's rax is General 0, xmm0 is Float 0).
struct PhysicalRegister
{
    RegisterClass registerClass = RegisterClass::General; ///< Its register file.
    uint8_t number = 0; ///< Its number within the file; below MaximumRegistersPerClass.

    /// Whether both name the same register.
    [[nodiscard]] constexpr bool operator==(PhysicalRegister const&) const noexcept = default;
};

/// A set of physical registers: one bit per register of each class. What a convention saves for its
/// caller, and what a frame saves in its prologue.
class RegisterSet
{
  public:
    /// The empty set.
    constexpr RegisterSet() noexcept = default;

    /// The set of @p registers.
    /// @param registers The members; repeats are harmless.
    /// @return The set.
    [[nodiscard]] static constexpr RegisterSet of(std::initializer_list<PhysicalRegister> registers) noexcept
    {
        auto set = RegisterSet {};
        for (auto const reg: registers)
            set = set.with(reg);
        return set;
    }

    /// This set and @p reg.
    /// @param reg The register to add; its number below MaximumRegistersPerClass.
    /// @return The new set.
    [[nodiscard]] constexpr RegisterSet with(PhysicalRegister reg) const noexcept
    {
        auto copy = *this;
        copy._bits[classIndex(reg.registerClass)] |= bitOf(reg.number);
        return copy;
    }

    /// This set but @p reg.
    /// @param reg The register to remove; its number below MaximumRegistersPerClass.
    /// @return The new set.
    [[nodiscard]] constexpr RegisterSet without(PhysicalRegister reg) const noexcept
    {
        auto copy = *this;
        copy._bits[classIndex(reg.registerClass)] &= ~bitOf(reg.number);
        return copy;
    }

    /// Whether @p reg is in the set.
    /// @param reg The register.
    /// @return Whether it is.
    [[nodiscard]] constexpr bool contains(PhysicalRegister reg) const noexcept
    {
        return (_bits[classIndex(reg.registerClass)] & bitOf(reg.number)) != 0;
    }

    /// How many registers of @p registerClass the set holds.
    /// @param registerClass The class.
    /// @return The count.
    [[nodiscard]] constexpr uint32_t countIn(RegisterClass registerClass) const noexcept
    {
        return static_cast<uint32_t>(std::popcount(_bits[classIndex(registerClass)]));
    }

    /// The registers of @p registerClass the set holds, and none of another class.
    /// @param registerClass The class.
    /// @return The new set.
    [[nodiscard]] constexpr RegisterSet onlyIn(RegisterClass registerClass) const noexcept
    {
        auto kept = RegisterSet {};
        kept._bits[classIndex(registerClass)] = _bits[classIndex(registerClass)];
        return kept;
    }

    /// Whether both hold the same registers.
    [[nodiscard]] constexpr bool operator==(RegisterSet const&) const noexcept = default;

  private:
    [[nodiscard]] static constexpr std::size_t classIndex(RegisterClass registerClass) noexcept
    {
        return static_cast<std::size_t>(registerClass);
    }

    [[nodiscard]] static constexpr uint64_t bitOf(uint8_t number) noexcept
    {
        return number < MaximumRegistersPerClass ? uint64_t { 1 } << number : 0;
    }

    std::array<uint64_t, RegisterClassCount> _bits {};
};

/// What an instruction does with a register operand, and when.
///
/// Positions are those of machine::computeLiveIntervals(): an instruction at position p reads its uses at
/// p and writes its definitions from p on, so a definition may take the register of a use that dies there.
enum class OperandRole : uint8_t
{
    Use,    ///< Read at the instruction.
    Def,    ///< Written by the instruction.
    UseDef, ///< Read and written, in one register: the target's two-address forms (a tied operand).
    Early,  ///< Written before the instruction's uses are read (early clobber): it shares no register with
            ///< them.
    /// A constraint row only: the position takes a ClobberOperand (MachineFunction.hpp), every register of
    /// the set it names written by the instruction, before the instruction's own definitions.
    Clobber,
};

/// Whether an operand position may take a memory operand (a spill slot) in place of a register.
enum class AllowsMemory : uint8_t
{
    No,        ///< It must be a register.
    Yes,       ///< A register or a memory operand.
    Aligned16, ///< A register or a memory operand proven 16-byte aligned: x86-64's legacy SSE packed operand
               ///< and VEX's aligned moves, which raise #GP at any other address (Intel SDM vol. 1, 14.9).
};

/// Which registers of its class an operand position may take (P5b D26): a register file part an
/// instruction's encoding cannot name is not the position's.
enum class RegisterSubset : uint8_t
{
    All,   ///< Every register of the class.
    Low16, ///< The first sixteen only: an x86-64 XMM operand of a row without an EVEX form (no xmm16-31).
};

/// The last RegisterSubset enumerator.
inline constexpr auto LastRegisterSubset = RegisterSubset::Low16;

/// One RegisterSubset: how many registers, from number 0, it holds.
struct RegisterSubsetRow
{
    RegisterSubset subset; ///< The subset; equal to the row's index.
    uint8_t count;         ///< It holds the registers numbered below this.
};

/// Every RegisterSubset, in enumerator order.
inline constexpr auto RegisterSubsetTable = std::to_array<RegisterSubsetRow>({
    { .subset = RegisterSubset::All, .count = MaximumRegistersPerClass },
    { .subset = RegisterSubset::Low16, .count = 16 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: RegisterSubsetTable)
            if (static_cast<std::size_t>(row.subset) != index++)
                return false;
        return index == static_cast<std::size_t>(LastRegisterSubset) + 1;
    }(),
    "RegisterSubsetTable must hold one row per RegisterSubset, at the index of its enumerator");

/// Whether a register numbered @p number lies in @p subset.
/// @param subset The subset.
/// @param number The register's number within its class.
/// @return Whether the subset holds it.
[[nodiscard]] constexpr bool holds(RegisterSubset subset, uint32_t number) noexcept
{
    return number < RegisterSubsetTable[static_cast<std::size_t>(subset)].count;
}

/// The narrower of @p a and @p b: the one of fewer registers. Each subset is the registers below its count,
/// so the narrower is both's intersection, what a value read twice by one instruction must lie in.
/// @param a A subset.
/// @param b Another.
/// @return The narrower; @p a when both hold as many.
[[nodiscard]] constexpr RegisterSubset narrowerOf(RegisterSubset a, RegisterSubset b) noexcept
{
    return RegisterSubsetTable[static_cast<std::size_t>(b)].count
                   < RegisterSubsetTable[static_cast<std::size_t>(a)].count
               ? b
               : a;
}

/// What an instruction asks of one operand: its role, its register class, a fixed register if the
/// encoding demands one (x86-64's div in rdx:rax, a shift count in rcx), and whether a memory operand
/// will do. A target's constraints() returns one row per operand position.
struct OperandConstraint
{
    OperandRole role = OperandRole::Use;                  ///< What the instruction does with it.
    RegisterClass registerClass = RegisterClass::General; ///< The class of its register.
    std::optional<uint8_t> fixed {};        ///< The register's number within the class, when it is fixed.
    AllowsMemory memory = AllowsMemory::No; ///< Whether a memory operand will do.
    RegisterSubset subset = RegisterSubset::All; ///< The registers of the class it may take.

    /// Whether both ask the same.
    [[nodiscard]] constexpr bool operator==(OperandConstraint const&) const noexcept = default;
};

} // namespace isoline::compiler::machine
