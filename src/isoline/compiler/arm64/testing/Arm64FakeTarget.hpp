// SPDX-License-Identifier: Apache-2.0
#pragma once

// The fake target over arm64's register file and conventions: the allocator's tests on the file whose
// WasmInternal and AAPCS64 rows preserve v8–v15 only in part (PreservedWidth::Low64), which no x86-64 row
// does
// (#210's review, S4). Test support, linked into no shipped binary.

#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/testing/FakeTarget.hpp>

namespace isoline::compiler::arm64::testing
{

/// arm64's allocatable registers, WasmInternal as the internal convention, AAPCS64 as the host's.
inline constexpr auto Arm64RegisterFile = machine::testing::FakeRegisterFile {
    .general = AllocatableGeneral,
    .floats = AllocatableFloat,
    .internal = ConventionRows.data(),
    .savingInternal = ConventionRows.data(),
    .host = &ConventionRows[1],
    .stack = StackRuleRow,
    .abi = machine::OperatingSystemAbi::SystemV,
    .architecture = machine::Architecture::Arm64,
};

static_assert(machine::testing::FakeConstraints<Arm64RegisterFile>::isComplete(),
              "the fake opcodes' rows must be complete on arm64's register file");

/// The fake target of arm64's register file.
using Arm64FakeTarget = machine::testing::BasicFakeTarget<Arm64RegisterFile>;

} // namespace isoline::compiler::arm64::testing
