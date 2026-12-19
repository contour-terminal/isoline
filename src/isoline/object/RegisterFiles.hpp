// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <utility>

#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::object
{

/// One architecture's register files, as its backend numbers them: what a register number in decoded code
/// (a fault site's step countdown, an unwind record's saved register) must lie below.
struct RegisterFileRow
{
    compiler::machine::Architecture architecture; ///< The architecture; equal to the row's index.
    uint32_t generalRegisters = 0;                ///< The general registers, numbered from 0.
    uint32_t vectorRegisters = 0;                 ///< The vector (floating-point) registers, numbered from 0.
};

/// Every Architecture's register files, at its enumerator's index, from its backend's register table.
inline constexpr auto RegisterFiles = std::to_array<RegisterFileRow>({
    { .architecture = compiler::machine::Architecture::X64,
      .generalRegisters = compiler::x86_64::RegistersPerFile,
      .vectorRegisters = compiler::x86_64::RegistersPerFile },
    { .architecture = compiler::machine::Architecture::Arm64,
      .generalRegisters = compiler::arm64::RegistersPerFile,
      .vectorRegisters = compiler::arm64::RegistersPerFile },
});

static_assert(meta::firstMisplacedRow<compiler::machine::LastArchitecture>(RegisterFiles,
                                                                           &RegisterFileRow::architecture)
                  == meta::NoMisplacedRow,
              "RegisterFiles must hold one row per Architecture, at the index of its enumerator");

/// The register files of @p architecture.
/// @param architecture The architecture.
/// @return Its RegisterFiles row.
[[nodiscard]] constexpr RegisterFileRow const& registerFilesOf(
    compiler::machine::Architecture architecture) noexcept
{
    return RegisterFiles[std::to_underlying(architecture)];
}

} // namespace isoline::object
