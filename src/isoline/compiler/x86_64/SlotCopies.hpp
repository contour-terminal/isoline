// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the encoder knows of the frame slots the General registers hold, within a block, so that it leaves
// out a reload of a slot into a register that still holds it (encodeFunction()).

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <variant>

#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

namespace isoline::compiler::x86_64
{

/// The pseudo-instructions whose expansion is a conditional branch out of line and nothing else: past
/// them, every register and slot holds what it held before.
inline constexpr auto BranchOnlyPseudos =
    std::to_array<Pseudo>({ Pseudo::TrapIf, Pseudo::TrapIfSubject, Pseudo::TrapIfPending });

/// What the encoder knows each General register holds, within a block: the frame slot it was last
/// reloaded from or spilled to, while neither was written since. A reload of a slot into a register that
/// still holds it emits nothing (the allocator reloads a spilled value once per use window, however few
/// instructions lie between two windows). Whatever the encoder cannot see through (a pseudo-instruction
/// but a trap branch, a write of rsp, a clobber set) forgets everything, and a frame slot is reached only
/// by rsp: an instruction with a memory operand of rsp forgets its slot, and once the block takes a stack
/// address (lea of rsp), any memory operand forgets everything.
class SlotCopies
{
  public:
    /// Forgets everything: a block starts, or something the encoder cannot see through ran.
    void forget() noexcept
    {
        _slots.fill(std::nullopt);
        _isStackAddressTaken = StackAddress::Untaken;
    }

    /// Whether @p move reloads a slot into a General register that already holds it.
    [[nodiscard]] bool isRedundant(machine::Move const& move) const noexcept
    {
        return move.from.kind == machine::LocationKind::Slot
               && move.to.kind == machine::LocationKind::Register
               && move.to.registerClass == machine::RegisterClass::General
               && _slots[move.to.index] == std::optional { move.from.index };
    }

    /// Notes @p move, emitted.
    void observe(machine::Move const& move) noexcept
    {
        auto const isGeneral = [](machine::Location const& location) {
            return location.kind == machine::LocationKind::Register
                   && location.registerClass == machine::RegisterClass::General;
        };
        if (move.to.kind == machine::LocationKind::Slot)
            forgetSlot(move.to.index);
        if (isGeneral(move.to))
        {
            auto held = std::optional<uint32_t> {};
            if (move.from.kind == machine::LocationKind::Slot)
                held = move.from.index;
            else if (isGeneral(move.from))
                held = _slots[move.from.index];
            _slots[move.to.index] = held;
        }
        else if (isGeneral(move.from) && move.to.kind == machine::LocationKind::Slot)
            _slots[move.from.index] = move.to.index;
    }

    /// Notes the instruction of @p mnemonic and @p operands, emitted.
    void observe(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) noexcept
    {
        if (see(mnemonic, operands) == Sight::Opaque)
            forget();
    }

  private:
    /// Whether the encoder sees what an instruction does to the registers and the frame.
    enum class Sight : uint8_t
    {
        Through, ///< It does: what it wrote is forgotten.
        Opaque,  ///< It does not: everything is to be forgotten.
    };

    /// Forgets what the instruction of @p mnemonic and @p operands writes, where it can tell.
    [[nodiscard]] Sight see(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) noexcept
    {
        for (auto const& operand: operands)
        {
            if (std::holds_alternative<machine::ClobberOperand>(operand))
                return Sight::Opaque;
            if (std::holds_alternative<machine::RegisterOperand>(operand))
            {
                auto const& reg = std::get<machine::RegisterOperand>(operand);
                if (reg.role != machine::OperandRole::Use && forgetWritten(reg.name) == Sight::Opaque)
                    return Sight::Opaque;
            }
            if (std::holds_alternative<machine::MemoryOperand>(operand))
            {
                auto const& memory = std::get<machine::MemoryOperand>(operand);
                auto const isFrame = memory.base == rsp() && memory.index.kind == machine::RegisterKind::None;
                if (isFrame && mnemonic == Mnemonic::Lea64RM)
                    _isStackAddressTaken = StackAddress::Taken;
                else if (isFrame)
                    forgetSlot(static_cast<uint32_t>(memory.displacement));
                else if (_isStackAddressTaken == StackAddress::Taken)
                    return Sight::Opaque;
            }
        }
        for (auto const& slot: encodingRow(mnemonic).slots)
            if (slot.placement == Placement::Implicit && slot.fixed && slot.role != machine::OperandRole::Use
                && forgetWritten(machine::RegisterName::of(physical(*slot.fixed))) == Sight::Opaque)
                return Sight::Opaque;
        return Sight::Through;
    }

    /// Whether a stack address was taken in the block: a register may then point into the frame.
    enum class StackAddress : uint8_t
    {
        Untaken, ///< None: only rsp reaches the frame.
        Taken,   ///< One was: any memory operand may.
    };

    /// rsp, as an operand names it.
    [[nodiscard]] static constexpr machine::RegisterName rsp() noexcept
    {
        return machine::RegisterName::of(physical(Gpr::Rsp));
    }

    /// Forgets what @p name holds, a register an instruction writes.
    /// @return Through; Opaque for rsp, whose write moves every slot.
    [[nodiscard]] Sight forgetWritten(machine::RegisterName const& name) noexcept
    {
        if (name.kind != machine::RegisterKind::Physical
            || name.registerClass != machine::RegisterClass::General)
            return Sight::Through;
        if (name == rsp())
            return Sight::Opaque;
        _slots[name.number] = std::nullopt;
        return Sight::Through;
    }

    /// Forgets every register's copy of @p slot, which was written.
    void forgetSlot(uint32_t slot) noexcept
    {
        for (auto& held: _slots)
            if (held == std::optional { slot })
                held = std::nullopt;
    }

    /// How many General registers x86-64 has: Gpr's enumerators, rax through r15.
    static constexpr auto GeneralRegisters = std::size_t { std::to_underlying(Gpr::R15) } + 1;

    std::array<std::optional<uint32_t>, GeneralRegisters>
        _slots {}; ///< Per General register, the slot it holds.
    StackAddress _isStackAddressTaken = StackAddress::Untaken;
};

} // namespace isoline::compiler::x86_64
