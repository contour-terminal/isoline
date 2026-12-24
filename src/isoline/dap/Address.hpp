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

/// A byte of a memory of the guest.
struct DataAddress
{
    static constexpr auto MostMemories = uint32_t { 256 };       ///< `memory` is below it.
    static constexpr auto MostAddresses = uint64_t { 1 } << 44U; ///< `address` is below it.

    uint32_t memory = 0;  ///< The memory's number in the session, from 0.
    uint64_t address = 0; ///< The byte.

    /// Compares two addresses.
    [[nodiscard]] bool operator==(DataAddress const&) const noexcept = default;
};

/// The protocol's `instructionPointerReference` or `address` for @p address: a number, as some clients read
/// it as one.
/// @param address The address.
/// @return It in hexadecimal digits behind `0x`; nothing for a module beyond MostAddressedModules, or none.
[[nodiscard]] std::optional<std::string> referenceTo(CodeAddress const& address);

/// The protocol's `memoryReference` for @p address: a number too, from 2^52 on and below 2^53, so that it is
/// none of an instruction.
/// @param address The address.
/// @return It in hexadecimal digits behind `0x`; nothing for a memory or a byte beyond the most.
[[nodiscard]] std::optional<std::string> referenceTo(DataAddress const& address);

/// The address of a memory's byte, of a reference.
/// @param reference What a client sent, as for codeAddressOf().
/// @return It; nothing where the text is no address of data.
[[nodiscard]] std::optional<DataAddress> dataAddressOf(std::string_view reference);

/// The address of a reference: the other way round.
/// @param reference What a client sent, in hexadecimal digits behind `0x`, or in decimal ones.
/// @param offset How many bytes behind it, or before it, is meant.
/// @return It, whatever module and offset it names; nothing where the text is no address of code, or the sum
/// none of
///         its module.
[[nodiscard]] std::optional<CodeAddress> codeAddressOf(std::string_view reference, int64_t offset = 0);

} // namespace isoline::dap
