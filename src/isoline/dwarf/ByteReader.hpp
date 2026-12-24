// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>

namespace isoline::dwarf
{

/// Whether @p address marks code that a linker dropped: all ones, or all ones less one, in the address size
/// of its unit.
/// @param address The address.
/// @param addressSize The size of an address in bytes, 4 or 8.
/// @return true when nothing lies there.
[[nodiscard]] bool isDeadAddress(uint64_t address, uint8_t addressSize) noexcept;

/// The two formats of DWARF, by the size of an offset.
enum class OffsetFormat : uint8_t
{
    Bits32,
    Bits64,
};

/// The length that begins a unit and every table of its own header.
struct InitialLength
{
    uint64_t bytes = 0;                         ///< The bytes that follow the length.
    OffsetFormat format = OffsetFormat::Bits32; ///< The format the length chooses.

    /// Compares two lengths.
    [[nodiscard]] bool operator==(InitialLength const&) const noexcept = default;
};

/// A forward cursor over a part of a section that reads the primitives of DWARF, little endian.
///
/// Every read checks what is left first: it consumes what it returns, or it consumes nothing and gives an
/// Error whose offset, counted from the start of the section, is where the read began. Nothing is copied:
/// strings and blocks are views into the section.
class ByteReader
{
  public:
    /// A reader of bytes @p begin to @p end of @p section. A bound past the section's end counts as its end,
    /// and a @p begin past @p end as @p end: there is then nothing to read.
    /// @param section The bytes of the whole section; they must outlive the reader and the views it gives.
    /// @param id Which section it is, for errors and counts.
    /// @param counters Where the bytes read are counted; it must outlive the reader.
    /// @param begin The first byte to read.
    /// @param end The byte after the last one to read.
    ByteReader(std::span<std::byte const> section,
               SectionId id,
               ReadCounters& counters,
               uint64_t begin = 0,
               uint64_t end = std::numeric_limits<uint64_t>::max()) noexcept;

    /// The section being read.
    /// @return Which one it is.
    [[nodiscard]] SectionId section() const noexcept { return _id; }

    /// The place of the next byte.
    /// @return Its offset from the start of the section.
    [[nodiscard]] uint64_t offset() const noexcept { return _position; }

    /// How much is left.
    /// @return The bytes not yet read.
    [[nodiscard]] uint64_t remaining() const noexcept { return _end - _position; }

    /// Whether everything is read.
    /// @return true when remaining() is 0.
    [[nodiscard]] bool atEnd() const noexcept { return _position == _end; }

    /// Reads one byte.
    /// @return The byte, or Truncated.
    [[nodiscard]] Expected<uint8_t> readU8();

    /// Reads a word of 2 bytes.
    /// @return The word, or Truncated.
    [[nodiscard]] Expected<uint16_t> readU16();

    /// Reads a word of 4 bytes.
    /// @return The word, or Truncated.
    [[nodiscard]] Expected<uint32_t> readU32();

    /// Reads a word of 8 bytes.
    /// @return The word, or Truncated.
    [[nodiscard]] Expected<uint64_t> readU64();

    /// Reads a word of any size, such as an address.
    /// @param size Its bytes, 1 to 8.
    /// @return The word, or Truncated; BadForm for another size.
    [[nodiscard]] Expected<uint64_t> readWord(uint8_t size);

    /// Reads an unsigned LEB128 number of at most 10 bytes.
    /// @return The number; Truncated, or BadForm for one that does not fit 64 bits or takes more bytes.
    [[nodiscard]] Expected<uint64_t> readUleb();

    /// Reads a signed LEB128 number of at most 10 bytes.
    /// @return The number; Truncated, or BadForm for one that does not fit 64 bits or takes more bytes.
    [[nodiscard]] Expected<int64_t> readSleb();

    /// Reads a block of bytes.
    /// @param count How many.
    /// @return A view of them, or Truncated.
    [[nodiscard]] Expected<std::span<std::byte const>> readBytes(uint64_t count);

    /// Steps over bytes, which count as read.
    /// @param count How many.
    /// @return Nothing, or Truncated.
    [[nodiscard]] Expected<void> skip(uint64_t count);

    /// Reads a string that ends with a zero byte, which is consumed too.
    /// @param longest The most bytes it may have before that zero; no more are looked at.
    /// @return A view of the string, without its end; Truncated, or LimitReached for a longer one.
    [[nodiscard]] Expected<std::string_view> readString(
        uint64_t longest = std::numeric_limits<uint64_t>::max());

    /// Reads the length a unit begins with, in either format. That so many bytes follow is not checked.
    /// @return The length; Truncated, or BadForm for a value the standard reserves.
    [[nodiscard]] Expected<InitialLength> readInitialLength();

    /// Steps over bytes and gives a reader for them alone. They count when that reader reads them.
    /// @param count How many.
    /// @return The reader, or Truncated.
    [[nodiscard]] Expected<ByteReader> take(uint64_t count);

  private:
    /// A failure at @p offset of this section.
    [[nodiscard]] std::unexpected<Error> failure(ErrorCode code, uint64_t offset) const noexcept;

    /// Consumes and counts @p count bytes, which are there.
    [[nodiscard]] std::span<std::byte const> consume(uint64_t count) noexcept;

    /// Reads a word of its own size.
    template <typename Word>
    [[nodiscard]] Expected<Word> readFixed();

    std::span<std::byte const> _section;
    ReadCounters* _counters;
    uint64_t _position;
    uint64_t _end;
    SectionId _id;
};

} // namespace isoline::dwarf
