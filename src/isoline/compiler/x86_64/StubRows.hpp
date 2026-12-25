// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's stub calls as data (#528's E6): StubRows.def's rows, each a machine::StubCallRow, which a
// selection row names with stubCall(StubRowId) and the selector emits by its words
// (machine::stubWordRegisters()), checked well formed at build time.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/StubCalls.hpp>

namespace isoline::compiler::x86_64
{

/// A stub call of StubRows.def: one enumerator per row, in its order.
enum class StubRowId : uint8_t
{
#define ISOLINE_X86_64_STUB_ROW(Name, ...) Name,
#include <isoline/compiler/x86_64/StubRows.def>
#undef ISOLINE_X86_64_STUB_ROW
};

namespace detail
{
    /// Every row of StubRows.def, in StubRowId order, then an end marker, which StubRowTable leaves out: a
    /// file of no row yet still makes an array.
    inline constexpr auto StubRowRows = [] {
        using namespace machine::stubWords;
        // The words the x86-64 namespace's operand builders of the same names would hide.
        using machine::stubWords::constant;
        using machine::stubWords::immediate;
        using enum RuntimeStub;
        using enum machine::StubResult;
        return std::to_array<machine::StubCallRow>({
#define ISOLINE_X86_64_STUB_ROW(Name, Stub, Parameter, Result, ...) \
    machine::stubCallRowOf(#Name, Stub, Parameter, Result, { __VA_ARGS__ }),
#include <isoline/compiler/x86_64/StubRows.def>
#undef ISOLINE_X86_64_STUB_ROW
            machine::StubCallRow {},
        });
    }();
} // namespace detail

/// Every row of StubRows.def, at the index of its StubRowId.
inline constexpr auto StubRowTable = std::span(detail::StubRowRows).first(detail::StubRowRows.size() - 1);

/// The row @p row.
/// @param row The row's enumerator.
/// @return Its row of StubRowTable.
[[nodiscard]] constexpr machine::StubCallRow const& stubRow(StubRowId row) noexcept
{
    return StubRowTable[std::to_underlying(row)];
}

/// The most operands a stub row's word may name: an instruction's.
inline constexpr auto StubRowOperands = std::size_t { 4 };

/// The most immediates a stub row's word may name: one per intermediate::ImmediateField.
inline constexpr auto StubRowImmediates =
    std::size_t { std::to_underlying(intermediate::LastImmediateField) + 1U };

static_assert(std::ranges::all_of(StubRowTable,
                                  [](machine::StubCallRow const& row) {
                                      return machine::isWellFormed(row, StubRowOperands, StubRowImmediates);
                                  }),
              "every row of StubRows.def must be well formed");

} // namespace isoline::compiler::x86_64
