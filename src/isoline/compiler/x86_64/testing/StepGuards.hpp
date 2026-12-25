// SPDX-License-Identifier: Apache-2.0
#pragma once

// The memory guards StepRows.def writes as steps, run on a Writer from a MemoryCheck, as the lowering tests
// call them: the facts the selector computes of a checkMemory or checkMemoryIndex instruction (factsOf()),
// made here from the check's fields instead. Test support, linked into no shipped binary.

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/StepInterpreter.hpp>

namespace isoline::compiler::x86_64::testing
{

/// The facts of a memory check of @p check, read from it and from @p writer as the selector reads them of an
/// instruction: the spectre guard and the clamp it names, its index's high half, its offset and span.
[[nodiscard]] inline machine::Facts factsOf(Writer const& writer, MemoryCheck const& check)
{
    using machine::Fact;
    constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };
    auto facts = machine::Facts {};
    if (check.spectre == SpectreGuard::Enabled)
        facts = facts.with(Fact::SpectreGuard);
    if (writer.highHalfOf(check.index) == HighHalf::Zero)
        facts = facts.with(Fact::HighHalfZero);
    if (check.offset == 0)
        facts = facts.with(Fact::OffsetIsZero);
    if (check.offset <= Int32Maximum)
        facts = facts.with(Fact::OffsetFitsDisplacement);
    if (!intermediate::staticEndOverflows(check.offset, check.size)
        && check.offset + check.size <= Int32Maximum)
        facts = facts.with(Fact::EndFitsDisplacement);
    if (check.clamp == intermediate::MemoryClamp::Index)
        facts = facts.with(Fact::IndexClamp);
    return facts;
}

/// StepRows.def's @p row of @p check: its operands index, base and bound, its immediates [memory 0, offset,
/// size].
/// @return The guarded address its Bind step made.
[[nodiscard]] inline GuardedAddress guardOf(Writer const& writer,
                                            StepRowId row,
                                            MemoryCheck const& check,
                                            machine::Facts more = {})
{
    auto const operands = std::array { check.index, check.base, check.bound };
    auto const immediates = std::array<uint64_t, 3> { 0, check.offset, check.size };
    auto const bindings = emitSteps(writer,
                                    stepsOf(row),
                                    StepInputs { .facts = factsOf(writer, check).unitedWith(more),
                                                 .operands = operands,
                                                 .immediates = immediates,
                                                 .sharedLimit = check.limit });
    return *bindings.address;
}

/// checkMemory of a 32-bit memory (StepRows.def's CheckMemory) of @p check.
[[nodiscard]] inline GuardedAddress checkMemory32(Writer const& writer, MemoryCheck const& check)
{
    return guardOf(writer, StepRowId::CheckMemory, check);
}

/// checkMemory of a 64-bit memory (StepRows.def's CheckMemory under Index64) of @p check.
[[nodiscard]] inline GuardedAddress checkMemory64(Writer const& writer, MemoryCheck const& check)
{
    return guardOf(writer, StepRowId::CheckMemory, check, machine::Facts { machine::Fact::Index64 });
}

/// checkMemoryIndex of a 32-bit memory (StepRows.def's CheckMemoryIndex) of @p check.
[[nodiscard]] inline GuardedAddress checkMemoryIndex32(Writer const& writer, MemoryCheck const& check)
{
    return guardOf(writer, StepRowId::CheckMemoryIndex, check);
}

/// StepRows.def's @p row, which reads no immediate, of the operands @p operands, run on @p writer under no
/// fact.
/// @return The register its steps bound to the result.
[[nodiscard]] inline machine::VirtualRegister resultOf(Writer const& writer,
                                                       StepRowId row,
                                                       std::span<machine::VirtualRegister const> operands)
{
    auto const bindings = emitSteps(writer, stepsOf(row), StepInputs { .operands = operands });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// unguardedAddress of a 32-bit memory (StepRows.def's UnguardedAddress) of @p check: its bound and spectre
/// are not read.
[[nodiscard]] inline GuardedAddress unguardedAddress32(Writer const& writer, MemoryCheck const& check)
{
    return guardOf(writer, StepRowId::UnguardedAddress, check);
}

/// inBoundsAddress (StepRows.def's InBoundsAddress) of @p base and @p offset: @p base itself for an offset
/// of 0, else the register its steps bound to the result.
[[nodiscard]] inline machine::VirtualRegister inBoundsAddress(Writer const& writer,
                                                              machine::VirtualRegister base,
                                                              uint64_t offset)
{
    using machine::Fact;
    constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };
    auto facts = machine::Facts {};
    if (offset == 0)
        facts = facts.with(Fact::OffsetIsZero);
    if (offset <= Int32Maximum)
        facts = facts.with(Fact::OffsetFitsDisplacement);
    auto const operands = std::array { base };
    auto const immediates = std::array<uint64_t, 3> { 0, offset, 0 };
    auto const bindings =
        emitSteps(writer,
                  stepsOf(StepRowId::InBoundsAddress),
                  StepInputs { .facts = facts, .operands = operands, .immediates = immediates });
    if (bindings.address)
        return pointerOf(writer, *bindings.address);
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// guardAddress (StepRows.def's GuardAddress) of the register @p address, not a folded one: @p address +
/// @p offset, kept 0 where @p address is 0 under SpectreGuard::Enabled.
/// @return The register its steps bound to the result.
[[nodiscard]] inline machine::VirtualRegister guardAddress(Writer const& writer,
                                                           machine::VirtualRegister address,
                                                           uint64_t offset,
                                                           SpectreGuard spectre)
{
    using machine::Fact;
    constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };
    auto facts = machine::Facts {};
    if (spectre == SpectreGuard::Enabled)
        facts = facts.with(Fact::SpectreGuard);
    if (offset <= Int32Maximum)
        facts = facts.with(Fact::OffsetFitsDisplacement);
    auto const operands = std::array { address };
    auto const immediates = std::array { offset };
    auto const bindings =
        emitSteps(writer,
                  stepsOf(StepRowId::GuardAddress),
                  StepInputs { .facts = facts, .operands = operands, .immediates = immediates });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// clampAddress of a 32-bit memory (StepRows.def's ClampAddress): [@p base + the index of @p dominating, a
/// guarded address that folds one, + @p offset], with no instruction of its own.
/// @return The guarded address its Bind step made.
[[nodiscard]] inline GuardedAddress clampAddress32(Writer const& writer,
                                                   GuardedAddress const& dominating,
                                                   machine::VirtualRegister base,
                                                   uint64_t offset)
{
    auto const operands = std::array { machine::VirtualRegister {}, base, machine::VirtualRegister {} };
    auto const addresses =
        std::array<std::optional<GuardedAddress>, 3> { std::nullopt, std::nullopt, dominating };
    auto const immediates = std::array<uint64_t, 3> { 0, offset, 0 };
    auto const bindings =
        emitSteps(writer,
                  stepsOf(StepRowId::ClampAddress),
                  StepInputs { .operands = operands, .immediates = immediates, .addresses = addresses });
    return *bindings.address;
}

} // namespace isoline::compiler::x86_64::testing
