// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include <isoline/dap/Address.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/json/Value.hpp>

namespace isoline::dap::detail
{

/// Whether a write changed anything of the guest.
enum class Changed : uint8_t
{
    No,
    Yes,
};

/// The answer to a write.
struct MemoryWrite
{
    json::Value body {};           ///< The response's.
    Changed changed = Changed::No; ///< Whether what was read of the guest before is old now.
};

/// The memories of a session's guest: each has a number, in the order in which they are first named to the
/// client, which the references to their bytes carry (DataAddress). And the two requests that take such a
/// reference.
///
/// Whatever is written changes values the client was shown: who holds any reads it anew.
class Memories
{
  public:
    /// @param mostBytes The most bytes one request may read.
    explicit Memories(std::size_t mostBytes) noexcept: _mostBytes { mostBytes } {}

    /// The protocol's `memoryReference` of a byte of a memory, which is numbered if it was not yet.
    /// @param instance The instance (debug::FrameInfo::instance).
    /// @param index The memory, by its index in the instance's module.
    /// @param address The byte.
    /// @return It; nothing where a reference cannot say it: beyond DataAddress::MostMemories or its
    /// addresses.
    [[nodiscard]] std::optional<std::string> referenceTo(uint32_t instance, uint32_t index, uint64_t address);

    /// Answers `readMemory`: what there is of the bytes asked for, and how many are not there.
    /// @param guest The paused guest.
    /// @param arguments The request's.
    [[nodiscard]] std::expected<json::Value, RequestError> read(debug::PausedGuest& guest,
                                                                json::Value const& arguments) const;

    /// Answers `writeMemory`. Where not all of the bytes are there, nothing is written unless the client
    /// allows a part.
    /// @param guest The paused guest.
    /// @param arguments The request's.
    [[nodiscard]] std::expected<MemoryWrite, RequestError> write(debug::PausedGuest& guest,
                                                                 json::Value const& arguments) const;

  private:
    /// A memory of the guest.
    struct Memory
    {
        uint32_t instance = 0; ///< Its instance.
        uint32_t index = 0;    ///< Its index there.

        [[nodiscard]] bool operator==(Memory const&) const = default;
    };

    /// The bytes a request is about.
    struct Range
    {
        Memory memory {};
        DataAddress first {};   ///< The first one.
        uint64_t available = 0; ///< How many there are from there on.
    };

    /// Finds the bytes that `memoryReference` and `offset` name.
    [[nodiscard]] std::expected<Range, RequestError> rangeOf(debug::PausedGuest& guest,
                                                             json::Value const& arguments) const;

    std::size_t _mostBytes;
    std::vector<Memory> _memories {}; ///< By number.
};

} // namespace isoline::dap::detail
