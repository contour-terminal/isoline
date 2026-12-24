// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace isoline::dap
{

/// An instruction of the program. WebAssembly has no one address space: each module has its code offsets.
struct CodeAddress
{
    uint32_t module = 0; ///< The module's place among IDebuggee::modules(), counted from 1.
    uint32_t offset = 0; ///< debug::CodeLocation::offset.

    /// Compares two addresses.
    [[nodiscard]] bool operator==(CodeAddress const&) const noexcept = default;
};

/// The most modules whose code has addresses: every address is below 2^52, so that a client which keeps
/// numbers as doubles loses none, and one bit is left to tell data addresses.
inline constexpr auto MostAddressedModules = uint32_t { (uint32_t { 1 } << 19U) - 1 };

/// The protocol's `instructionPointerReference` or `address` for @p address: a number, as some clients read
/// it as one.
/// @param address The address.
/// @return It in hexadecimal digits behind `0x`; nothing for a module beyond MostAddressedModules, or none.
[[nodiscard]] std::optional<std::string> referenceTo(CodeAddress const& address);

/// The address of a reference: the other way round.
/// @param reference What a client sent, in hexadecimal digits behind `0x`, or in decimal ones.
/// @return It, whatever module and offset it names; nothing where the text is no address of code.
[[nodiscard]] std::optional<CodeAddress> codeAddressOf(std::string_view reference);

} // namespace isoline::dap
