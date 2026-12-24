// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>

#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols::detail
{

/// Where a guest has what DWARF finds in one of its spaces.
/// @param space The space, as DWARF's reader names it.
/// @return The guest's.
[[nodiscard]] WasmSpace spaceOf(dwarf::WasmSpace space) noexcept;

/// A guest as location expressions read it (dwarf::evaluate()). It has no registers and no call frame
/// information, as no guest of WebAssembly has.
class DwarfTarget final: public dwarf::ITarget
{
  public:
    /// @param guest The guest, which must outlive this.
    explicit DwarfTarget(IGuest& guest) noexcept: _guest { &guest } {}

    [[nodiscard]] std::expected<void, dwarf::ReadError> readMemory(uint64_t address,
                                                                   std::span<std::byte> into) override;
    [[nodiscard]] std::optional<dwarf::WasmBits> readWasm(dwarf::WasmSpace space, uint32_t index) override;

  private:
    IGuest* _guest;
};

} // namespace isoline::symbols::detail
