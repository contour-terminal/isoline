// SPDX-License-Identifier: Apache-2.0
#include <isoline/debug/detail/BreakpointTable.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/detail/Stepper.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::debug::detail
{

namespace
{
    /// The bits of one word of a module's.
    constexpr auto WordBits = uint32_t { std::numeric_limits<uint64_t>::digits };

    /// The bit of @p ordinal in its word.
    [[nodiscard]] uint64_t bitOf(uint32_t ordinal) noexcept
    {
        return uint64_t { 1 } << (ordinal % WordBits);
    }

    /// Which instruction that throws @p instruction is; nothing for any other.
    [[nodiscard]] std::optional<ThrowInstruction> throwOf(binary::Instruction const& instruction) noexcept
    {
        if (instruction.opcode == binary::Opcode::Throw)
            return ThrowInstruction::Throw;
        if (instruction.opcode == binary::Opcode::ThrowRef)
            return ThrowInstruction::ThrowRef;
        return std::nullopt;
    }
} // namespace

std::expected<BreakpointTable::ModuleRow*, BreakpointError> BreakpointTable::rowOf(api::Module const& module)
{
    auto const* const code = module.code().get();
    if (auto const known = _modules.find(code); known != _modules.end())
        return &known->second;
    return CodeMap::of(module).transform([&](CodeMap map) {
        auto bits = std::vector<uint64_t>(code->debugStops().size());
        auto const entered = _modules.emplace(
            code, ModuleRow { .module = module, .map = std::move(map), .bits = std::move(bits) });
        auto& row = entered.first->second;
        row.state = { .attention = _attention, .breakpoints = row.bits.data() };
        if (_throws == StopOnThrow::Yes)
            setThrowBits(row);
        return &row;
    });
}

std::expected<void, BreakpointError> BreakpointTable::addModule(api::Module const& module)
{
    return rowOf(module).transform([](ModuleRow const*) {});
}

std::expected<BreakpointId, BreakpointError> BreakpointTable::set(api::Module const& module,
                                                                  CodeLocation const& where)
{
    auto const entered = rowOf(module);
    if (!entered)
        return std::unexpected { entered.error() };
    auto& row = **entered;
    auto const ordinal = row.map.ordinalOf(where);
    if (!ordinal)
    {
        forgetUnused(row);
        return std::unexpected { ordinal.error() };
    }
    // Out of memory, nothing is set, and no empty entry is left at the ordinal, which would keep the module
    // for ever: what allocates changes nothing where it fails, and only the merge, which moves a node and
    // allocates nothing, comes after it.
    auto const breakpoint = BreakpointId { .value = _lastBreakpoint + 1 };
    auto place = decltype(_places) { { breakpoint.value, Place { .row = &row, .ordinal = *ordinal } } };
    if (auto const there = row.breakpoints.find(*ordinal); there != row.breakpoints.end())
        there->second.push_back(breakpoint);
    else
        row.breakpoints.emplace(*ordinal, std::vector { breakpoint });
    _places.merge(place);
    _lastBreakpoint = breakpoint.value;
    row.bits[*ordinal / WordBits] |= bitOf(*ordinal);
    return breakpoint;
}

std::expected<void, BreakpointError> BreakpointTable::clear(BreakpointId breakpoint) noexcept
{
    auto const found = _places.find(breakpoint.value);
    if (found == _places.end())
        return std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchBreakpoint } };
    auto const [row, ordinal] = found->second;
    _places.erase(found);
    auto const there = row->breakpoints.find(ordinal);
    std::erase(there->second, breakpoint);
    if (there->second.empty())
    {
        row->breakpoints.erase(there);
        if (!isThrowStop(*row, ordinal))
            row->bits[ordinal / WordBits] &= ~bitOf(ordinal);
        forgetUnused(*row);
    }
    return {};
}

runtime::InstanceDebugState const* BreakpointTable::addInstance(runtime::ModuleInstance const& instance,
                                                                uint32_t address)
{
    auto const found = _modules.find(instance.code.get());
    Require(found != _modules.end());
    auto& row = found->second;
    _instances.emplace(address, &row);
    ++row.instances;
    return &row.state;
}

void BreakpointTable::setThrowBits(ModuleRow& row)
{
    for (auto const& [function, first]: std::views::zip(row.map._module->code, row.map._firstOrdinals))
        for (auto const& [index, instruction]: core::views::enumerate(function.body))
            if (throwOf(instruction))
            {
                auto const ordinal = first + static_cast<uint32_t>(index);
                row.bits[ordinal / WordBits] |= bitOf(ordinal);
            }
}

bool BreakpointTable::isThrowStop(ModuleRow const& row, uint32_t ordinal) const noexcept
{
    if (_throws == StopOnThrow::No)
        return false;
    // The last function that begins at or before it: every body holds an end at least.
    auto const& firstOrdinals = row.map._firstOrdinals;
    auto const next = std::ranges::upper_bound(firstOrdinals, ordinal);
    auto const codeIndex = static_cast<std::size_t>(std::distance(firstOrdinals.begin(), next)) - 1;
    auto const& body = row.map._module->code[codeIndex].body;
    return throwOf(body[ordinal - firstOrdinals[codeIndex]]).has_value();
}

void BreakpointTable::forgetInstances() noexcept
{
    _instances.clear();
    std::erase_if(_modules, [](auto const& entry) { return entry.second.breakpoints.empty(); });
    for (auto& [code, row]: _modules)
        row.instances = 0;
}

void BreakpointTable::forgetUnused(ModuleRow const& row) noexcept
{
    if (row.breakpoints.empty() && row.instances == 0)
        _modules.erase(row.module.code().get());
}

api::Module const* BreakpointTable::moduleOf(uint32_t instance) const noexcept
{
    auto const found = _instances.find(instance);
    return found == _instances.end() ? nullptr : &found->second->module;
}

BreakpointTable::ModuleRow const& BreakpointTable::rowOfInstance(uint32_t address) const
{
    auto const found = _instances.find(address);
    Require(found != _instances.end());
    return *found->second;
}

binary::Instruction const& BreakpointTable::instructionAt(ModuleRow const& row,
                                                          runtime::DebugPosition const& position)
{
    return row.map._module->code[position.codeIndex].body[position.instruction];
}

uint32_t BreakpointTable::ordinalAt(ModuleRow const& row, runtime::DebugPosition const& position)
{
    return row.map._firstOrdinals[position.codeIndex] + position.instruction;
}

CodeLocation BreakpointTable::locationOf(runtime::DebugPosition const& position) const
{
    return rowOfInstance(position.instance).map.locationAt(position.codeIndex, position.instruction);
}

OffsetRange BreakpointTable::bodyAt(runtime::DebugPosition const& position) const
{
    return rowOfInstance(position.instance).map.bodyAt(position.codeIndex);
}

FrameEnd BreakpointTable::frameEndAt(runtime::DebugPosition const& position) const
{
    using enum binary::Opcode;
    auto const opcode = instructionAt(rowOfInstance(position.instance), position).opcode;
    return opcode == ReturnCall || opcode == ReturnCallIndirect || opcode == ReturnCallRef
               ? FrameEnd::TailCall
               : FrameEnd::No;
}

std::optional<ThrowInstruction> BreakpointTable::throwAt(runtime::DebugPosition const& position) const
{
    if (_throws == StopOnThrow::No)
        return std::nullopt;
    return throwOf(instructionAt(rowOfInstance(position.instance), position));
}

bool BreakpointTable::waitsAt(runtime::DebugPosition const& position) const
{
    using enum binary::Opcode;
    auto const opcode = instructionAt(rowOfInstance(position.instance), position).opcode;
    return opcode == MemoryAtomicWait32 || opcode == MemoryAtomicWait64;
}

bool BreakpointTable::isSetAt(runtime::DebugPosition const& position) const
{
    auto const& row = rowOfInstance(position.instance);
    auto const ordinal = ordinalAt(row, position);
    return (row.bits[ordinal / WordBits] & bitOf(ordinal)) != 0;
}

std::optional<BreakpointId> BreakpointTable::nextAt(runtime::DebugPosition const& position,
                                                    BreakpointId after,
                                                    BreakpointId newest) const
{
    auto const& row = rowOfInstance(position.instance);
    auto const there = row.breakpoints.find(ordinalAt(row, position));
    if (there == row.breakpoints.end())
        return std::nullopt;
    auto const next = std::ranges::upper_bound(there->second, after.value, {}, &BreakpointId::value);
    if (next == there->second.end() || next->value > newest.value)
        return std::nullopt;
    return *next;
}

} // namespace isoline::debug::detail
