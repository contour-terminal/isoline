// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/testing/SentinelThunk.hpp>

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory_resource>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>

namespace isoline::execution::testing
{

namespace x64 = compiler::x86_64;
using compiler::machine::PhysicalRegister;
using compiler::machine::RegisterClass;

namespace
{
    /// Where the sealed thunk starts: off the mapping's first bytes, as every entry is (UBSan reads before
    /// an indirect call's target), and a call target Control Flow Guard can mark.
    constexpr auto EntryOffset = uint32_t { 16 };
} // namespace

std::vector<PhysicalRegister> preservedOf(compiler::machine::ConventionRow const& host)
{
    auto preserved = std::vector<PhysicalRegister> {};
    for (auto const number: std::views::iota(std::size_t { 0 }, x64::RegistersPerFile))
        if (auto const reg = x64::physical(static_cast<x64::Gpr>(number)); host.calleeSaved.contains(reg))
            preserved.push_back(reg);
    for (auto const number: std::views::iota(std::size_t { 0 }, x64::RegistersPerFile))
        if (auto const reg = x64::physical(static_cast<x64::Xmm>(number)); host.calleeSaved.contains(reg))
            preserved.push_back(reg);
    return preserved;
}

SentinelThunk::SentinelThunk(compiler::EntryTrampoline trampoline):
    SentinelThunk { trampoline, ThunkStepping::Off }
{
}

SentinelThunk::SentinelThunk(compiler::EntryTrampoline trampoline, ThunkStepping stepping):
    _host { x64::conventionRow(compiler::machine::hostConvention(hostDescription())) },
    _preserved { preservedOf(_host) }
{
    REQUIRE(_preserved.size() <= SentinelSlots);
    for (auto const [index, reg]: core::views::enumerate(_preserved))
    {
        auto const slot = 2 * static_cast<std::size_t>(index);
        _slots->sentinels[slot] = sentinelOf(reg);
        _slots->sentinels[slot + 1] = reg.registerClass == RegisterClass::Float ? ~sentinelOf(reg) : 0;
    }
    auto const addressOf = [](std::span<uint64_t const> words) {
        return x64::immediate(static_cast<int64_t>(reinterpret_cast<std::uintptr_t>(words.data())));
    };
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = compiler::machine::CodeBuffer { arena };
    auto assembler = x64::Assembler { buffer, {}, nullptr };
    auto const gpr = [](x64::Gpr reg) {
        return x64::physicalOperand(reg);
    };
    auto const operandOf = [](PhysicalRegister reg) {
        return compiler::machine::MachineOperand { compiler::machine::RegisterOperand {
            .name = compiler::machine::RegisterName::of(reg), .role = compiler::machine::OperandRole::Use } };
    };
    auto general = std::vector<PhysicalRegister> {};
    auto floats = std::vector<PhysicalRegister> {};
    for (auto const reg: _preserved)
        (reg.registerClass == RegisterClass::Float ? floats : general).push_back(reg);
    std::erase(general, x64::physical(x64::Gpr::Rbp));
    // The trampoline's arguments as the host passes them; the stack ones are copied to the outgoing area.
    auto const parameters = std::vector(5, compiler::intermediate::Type::Pointer);
    auto const results = std::array { compiler::intermediate::Type::I32 };
    auto const call = compiler::machine::assignCall(_host, parameters, results, arena);
    auto const outgoing = (static_cast<int64_t>(call.arguments.memoryBytes) + 15) / 16 * 16;
    auto const pushed = int64_t { 8 } * static_cast<int64_t>(general.size());
    auto const below = outgoing + (16 * static_cast<int64_t>(floats.size()));
    auto const frame = ((pushed + below + 15) / 16 * 16) - pushed;
    assembler.emit(x64::Mnemonic::Push64R, { gpr(x64::Gpr::Rbp) });
    assembler.emit(x64::Mnemonic::Mov64RR, { gpr(x64::Gpr::Rbp), gpr(x64::Gpr::Rsp) });
    for (auto const reg: general)
        assembler.emit(x64::Mnemonic::Push64R, { operandOf(reg) });
    assembler.emit(x64::Mnemonic::Sub64RI, { gpr(x64::Gpr::Rsp), x64::immediate(frame) });
    for (auto const [index, reg]: core::views::enumerate(floats))
        assembler.emit(
            x64::Mnemonic::MovapsMR,
            { x64::at(x64::Gpr::Rsp, outgoing + (16 * static_cast<int64_t>(index))), operandOf(reg) });
    for (auto const& location: call.arguments.locations)
        if (auto const* offset = std::get_if<compiler::machine::StackOffset>(&location))
        {
            assembler.emit(x64::Mnemonic::Mov64RM,
                           { gpr(x64::Gpr::Rax), x64::at(x64::Gpr::Rbp, int64_t { 16 } + offset->bytes) });
            assembler.emit(
                x64::Mnemonic::Mov64MR,
                { x64::at(x64::Gpr::Rsp, static_cast<int64_t>(offset->bytes)), gpr(x64::Gpr::Rax) });
        }
    // No preserved register is an argument register of either host convention, so the arguments stay.
    // rax is no argument register of either host convention; the slots are 16-aligned, so movaps moves an XMM
    // register's 128 bits whole.
    assembler.emit(x64::Mnemonic::Mov64RI, { gpr(x64::Gpr::Rax), addressOf(_slots->sentinels) });
    for (auto const [index, reg]: core::views::enumerate(_preserved))
    {
        auto const slot = x64::at(x64::Gpr::Rax, 16 * static_cast<int64_t>(index));
        if (reg.registerClass == RegisterClass::Float)
            assembler.emit(x64::Mnemonic::MovapsRM, { operandOf(reg), slot });
    }
    for (auto const reg: _preserved)
        if (reg.registerClass == RegisterClass::General)
            assembler.emit(x64::Mnemonic::Mov64RI,
                           { operandOf(reg), x64::immediate(std::bit_cast<int64_t>(sentinelOf(reg))) });
    // Its rsp at the call: the one an unwinder must recover for it out of the trampoline's frame.
    assembler.emit(x64::Mnemonic::Mov64RI, { gpr(x64::Gpr::Rax), addressOf(_slots->stackPointerAtCall) });
    assembler.emit(x64::Mnemonic::Mov64MR, { x64::at(x64::Gpr::Rax), gpr(x64::Gpr::Rsp) });
    assembler.emit(x64::Mnemonic::Mov64RI,
                   { gpr(x64::Gpr::Rax),
                     x64::immediate(static_cast<int64_t>(reinterpret_cast<std::uintptr_t>(trampoline))) });
    if (stepping == ThunkStepping::TheCall)
    {
        // pushfq; or qword [rsp], TF; popfq: the trap flag takes effect after the next instruction, the call,
        // so the first step stops at the trampoline's first instruction. No encoding row spells them: the
        // bytes are fixed.
        static constexpr auto SetTrapFlag =
            std::to_array<uint8_t>({ 0x9c, 0x48, 0x81, 0x0c, 0x24, 0x00, 0x01, 0x00, 0x00, 0x9d });
        buffer.emit(SetTrapFlag);
    }
    assembler.emit(x64::Mnemonic::Call64R, { gpr(x64::Gpr::Rax) });
    _returnOffset = buffer.offset();
    assembler.emit(x64::Mnemonic::Mov64RI, { gpr(x64::Gpr::R11), addressOf(_slots->observed) });
    for (auto const [index, reg]: core::views::enumerate(_preserved))
        assembler.emit(reg.registerClass == RegisterClass::General ? x64::Mnemonic::Mov64MR
                                                                   : x64::Mnemonic::MovapsMR,
                       { x64::at(x64::Gpr::R11, 16 * static_cast<int64_t>(index)), operandOf(reg) });
    for (auto const [index, reg]: core::views::enumerate(floats))
        assembler.emit(
            x64::Mnemonic::MovapsRM,
            { operandOf(reg), x64::at(x64::Gpr::Rsp, outgoing + (16 * static_cast<int64_t>(index))) });
    assembler.emit(x64::Mnemonic::Add64RI, { gpr(x64::Gpr::Rsp), x64::immediate(frame) });
    for (auto const reg: general | std::views::reverse)
        assembler.emit(x64::Mnemonic::Pop64R, { operandOf(reg) });
    assembler.emit(x64::Mnemonic::Pop64R, { gpr(x64::Gpr::Rbp) });
    assembler.emit(x64::Mnemonic::Ret, {});
    REQUIRE_FALSE(assembler.failure().has_value());
    auto padded = std::vector<std::byte>(EntryOffset, std::byte { 0xcc });
    std::ranges::copy(std::as_bytes(buffer.bytes()), std::back_inserter(padded));
    // Called indirectly by the executor: under Control Flow Guard, a target it must mark.
    static constexpr auto CallTargets = std::to_array<uint32_t>({ EntryOffset });
    auto sealed = systemCodeMemory().seal(SealRequest { .code = padded, .callTargets = CallTargets });
    REQUIRE(sealed.has_value());
    _sealed = std::move(*sealed);
}

compiler::EntryTrampoline SentinelThunk::entry() const noexcept
{
    return reinterpret_cast<compiler::EntryTrampoline>(
        reinterpret_cast<std::uintptr_t>(_sealed->code().data() + EntryOffset));
}

uint64_t SentinelThunk::returnAddress() const noexcept
{
    return reinterpret_cast<std::uintptr_t>(_sealed->code().data()) + EntryOffset + _returnOffset;
}

uint64_t SentinelThunk::sentinel(PhysicalRegister reg, std::size_t half) const noexcept
{
    auto const found = std::ranges::find(_preserved, reg);
    if (found == _preserved.end() || half > 1)
        return 0;
    return _slots->sentinels[(2 * static_cast<std::size_t>(found - _preserved.begin())) + half];
}

void SentinelThunk::checkRestored()
{
    for (auto const [index, reg]: core::views::enumerate(_preserved))
    {
        auto const slot = 2 * static_cast<std::size_t>(index);
        CAPTURE(static_cast<int>(reg.registerClass), static_cast<int>(reg.number));
        CHECK(_slots->observed[slot] == _slots->sentinels[slot]);
        if (reg.registerClass == RegisterClass::Float)
            CHECK(_slots->observed[slot + 1] == _slots->sentinels[slot + 1]);
    }
    _slots->observed = {};
}

compiler::machine::TargetDescription SentinelThunk::hostDescription() noexcept
{
    return compiler::machine::TargetDescription { .architecture = compiler::machine::Architecture::X64,
                                                  .abi = HostOperatingSystemAbi };
}

} // namespace isoline::execution::testing
