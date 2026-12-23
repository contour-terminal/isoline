// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/DwarfTarget.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>

#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols::detail
{

static_assert(WasmValueSize == dwarf::WasmValueSize, "a Wasm value has one size");

WasmSpace spaceOf(dwarf::WasmSpace space) noexcept
{
    switch (space)
    {
        case dwarf::WasmSpace::Local: return WasmSpace::Local;
        case dwarf::WasmSpace::Global: return WasmSpace::Global;
        case dwarf::WasmSpace::Operand: return WasmSpace::Operand;
    }
    std::unreachable();
}

std::expected<void, dwarf::ReadError> DwarfTarget::readMemory(uint64_t address, std::span<std::byte> into)
{
    return _guest->readMemory(address, into).transform_error([](ReadError error) {
        return error == ReadError::NoMemory ? dwarf::ReadError::NoMemory : dwarf::ReadError::OutsideMemory;
    });
}

std::optional<dwarf::WasmBits> DwarfTarget::readWasm(dwarf::WasmSpace space, uint32_t index)
{
    return _guest->readWasm(spaceOf(space), index).transform([](WasmBits const& value) {
        return dwarf::WasmBits { .bytes = value.bytes, .size = value.size };
    });
}

} // namespace isoline::symbols::detail
