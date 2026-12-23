// SPDX-License-Identifier: Apache-2.0
// compiler::TypedEntry's layout (typedEntryLayoutOf()) and the decision movesInRegisters() makes of it, on
// convention rows chosen to show each answer. The entries as a host calls them are TypedEntry_test.cpp's.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <memory_resource>

#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

using isoline::compiler::movesInRegisters;
using isoline::compiler::typedEntryLayoutOf;
using isoline::compiler::intermediate::Type;
using isoline::compiler::machine::Convention;
using isoline::compiler::x86_64::conventionRow;

namespace
{
/// The internal row's integer argument registers, but starting at the host's third argument register.
constexpr auto ClashingArguments = std::to_array({
    isoline::compiler::x86_64::physical(isoline::compiler::x86_64::Gpr::Rcx),
    isoline::compiler::x86_64::physical(isoline::compiler::x86_64::Gpr::R8),
    isoline::compiler::x86_64::physical(isoline::compiler::x86_64::Gpr::R9),
});
} // namespace

TEST_CASE("TypedEntry.movesInRegistersRefusesAMoveOntoALaterArgumentsRegister")
{
    // Three i64 arguments, the record first in the host's registers. Where the function's registers are the
    // host's moved down by one (System V on both sides), each move reads its register before a later move
    // writes it, so the arguments move straight. Where the function takes its first argument in a register
    // the host passes a later one in (rcx, System V's third argument), that move would overwrite an argument
    // not yet read, and the entry goes through its area instead. The real targets pair no such rows (the
    // internal rows take the host's argument registers in order), so the second is a row made for the case:
    // the decision is the layout's, whatever rows made it.
    auto const parameters = std::to_array({ Type::I64, Type::I64, Type::I64 });
    auto& memory = *std::pmr::new_delete_resource();
    auto const inOrder = typedEntryLayoutOf(
        parameters, {}, conventionRow(Convention::WasmInternal), conventionRow(Convention::SystemV), memory);
    REQUIRE(inOrder.has_value());
    CHECK(movesInRegisters(*inOrder));
    auto clashingRow = conventionRow(Convention::WasmInternal);
    clashingRow.integerArguments = ClashingArguments;
    auto const clashing =
        typedEntryLayoutOf(parameters, {}, clashingRow, conventionRow(Convention::SystemV), memory);
    REQUIRE(clashing.has_value());
    CHECK_FALSE(movesInRegisters(*clashing));
}
