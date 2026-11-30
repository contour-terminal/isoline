// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/SlotCopies.hpp>

using isoline::compiler::machine::ClobberOperand;
using isoline::compiler::machine::Location;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::MemoryOperand;
using isoline::compiler::machine::Move;
using isoline::compiler::machine::OperandRole;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::x86_64::Gpr;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::physical;
using isoline::compiler::x86_64::SlotCopies;

namespace
{

/// General register @p reg in @p role.
[[nodiscard]] MachineOperand registerOf(Gpr reg, OperandRole role)
{
    return RegisterOperand { .name = RegisterName::of(physical(reg)), .role = role };
}

/// The frame slot at @p offset, as an instruction's memory operand names it.
[[nodiscard]] MachineOperand slotOperand(int64_t offset)
{
    return MemoryOperand { .base = RegisterName::of(physical(Gpr::Rsp)), .displacement = offset };
}

/// A reload of slot @p offset into @p reg.
[[nodiscard]] Move reloadOf(uint32_t offset, Gpr reg)
{
    return Move { .from = Location::slot(RegisterClass::General, offset), .to = Location::of(physical(reg)) };
}

/// What happens between a reload of slot 16 into rax and the same reload again.
struct Row
{
    std::string_view name;                   ///< What it is.
    std::vector<Move> moves {};              ///< Moves in between.
    Mnemonic mnemonic = Mnemonic::Ud2;       ///< An instruction in between; Ud2 for none.
    std::vector<MachineOperand> operands {}; ///< Its operands.
    bool isRedundant = false;                ///< Whether the second reload is left out.
};

} // namespace

TEST_CASE("SlotCopies.reloadsASlotOnlyWhereItsRegisterLostIt")
{
    // A reload of slot 16 into rax, something, then the same reload: left out where nothing between wrote rax
    // or the slot, or could have.
    auto const rows = std::vector<Row> {
        { .name = "nothing", .isRedundant = true },
        { .name = "an instruction reading rax",
          .mnemonic = Mnemonic::Xor32RR,
          .operands = { registerOf(Gpr::R11, OperandRole::UseDef), registerOf(Gpr::Rax, OperandRole::Use) },
          .isRedundant = true },
        { .name = "an instruction writing rax",
          .mnemonic = Mnemonic::Xor32RR,
          .operands = { registerOf(Gpr::Rax, OperandRole::UseDef), registerOf(Gpr::R11, OperandRole::Use) } },
        { .name = "a reload of another slot into rax", .moves = { reloadOf(24, Gpr::Rax) } },
        { .name = "a reload of the slot into another register",
          .moves = { reloadOf(16, Gpr::Rcx) },
          .isRedundant = true },
        { .name = "a spill of another register to the slot",
          .moves = { Move { .from = Location::of(physical(Gpr::Rcx)),
                            .to = Location::slot(RegisterClass::General, 16) } } },
        { .name = "a copy of rcx into rax",
          .moves = { Move { .from = Location::of(physical(Gpr::Rcx)),
                            .to = Location::of(physical(Gpr::Rax)) } } },
        { .name = "a reload into rcx, then a copy of it into rax",
          .moves = { reloadOf(16, Gpr::Rcx),
                     Move { .from = Location::of(physical(Gpr::Rcx)),
                            .to = Location::of(physical(Gpr::Rax)) } },
          .isRedundant = true },
        { .name = "an instruction writing through the slot's address",
          .mnemonic = Mnemonic::Mov64MR,
          .operands = { slotOperand(16), registerOf(Gpr::Rcx, OperandRole::Use) } },
        { .name = "an instruction with another slot's address",
          .mnemonic = Mnemonic::Mov64MR,
          .operands = { slotOperand(24), registerOf(Gpr::Rcx, OperandRole::Use) },
          .isRedundant = true },
        { .name = "an instruction writing rsp explicitly",
          .mnemonic = Mnemonic::Mov64RR,
          .operands = { registerOf(Gpr::Rsp, OperandRole::Def), registerOf(Gpr::Rcx, OperandRole::Use) } },
        { .name = "a call's clobber set",
          .mnemonic = Mnemonic::Call64R,
          .operands = { registerOf(Gpr::R11, OperandRole::Use), ClobberOperand {} } },
        { .name = "an instruction writing rsp implicitly",
          .mnemonic = Mnemonic::Push64M,
          .operands = { slotOperand(24) } },
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto copies = SlotCopies {};
        auto const reload = reloadOf(16, Gpr::Rax);
        CHECK_FALSE(copies.isRedundant(reload));
        copies.observe(reload);
        for (auto const& move: row.moves)
            copies.observe(move);
        if (row.mnemonic != Mnemonic::Ud2)
            copies.observe(row.mnemonic, row.operands);
        CHECK(copies.isRedundant(reload) == row.isRedundant);
    }
}

TEST_CASE("SlotCopies.aSpillMakesItsRegisterACopyOfTheSlot")
{
    // rax spilled to slot 24 holds what the slot holds: reloading the slot into rax is left out, into rcx
    // not.
    auto copies = SlotCopies {};
    copies.observe(
        Move { .from = Location::of(physical(Gpr::Rax)), .to = Location::slot(RegisterClass::General, 24) });
    CHECK(copies.isRedundant(reloadOf(24, Gpr::Rax)));
    CHECK_FALSE(copies.isRedundant(reloadOf(24, Gpr::Rcx)));
}

TEST_CASE("SlotCopies.aTakenStackAddressMakesEveryMemoryOperandOpaque")
{
    // Once the block takes a stack address, a register may point into the frame: an access through any other
    // base may write the slot. Before it, only rsp reaches the frame.
    auto const reload = reloadOf(16, Gpr::Rax);
    auto const guestStore =
        std::vector<MachineOperand> { MemoryOperand { .base = RegisterName::of(physical(Gpr::Rdi)) },
                                      registerOf(Gpr::Rcx, OperandRole::Use) };
    for (auto const isTaken: { false, true })
    {
        INFO((isTaken ? "taken" : "not taken"));
        auto copies = SlotCopies {};
        copies.observe(reload);
        if (isTaken)
            copies.observe(
                Mnemonic::Lea64RM,
                std::vector<MachineOperand> { registerOf(Gpr::Rdi, OperandRole::Def), slotOperand(32) });
        copies.observe(Mnemonic::Mov64MR, guestStore);
        CHECK(copies.isRedundant(reload) == !isTaken);
        copies.forget();
        CHECK_FALSE(copies.isRedundant(reload));
    }
}
