// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>

namespace isoline::dap::detail
{

/// Output to be sent in one event: whole characters, where the guest wrote such.
struct OutputPart
{
    OutputCategory category = OutputCategory::Console; ///< What it is.
    std::string text {};                               ///< The text; it may hold bytes that are no UTF-8.

    /// Compares two parts.
    [[nodiscard]] bool operator==(OutputPart const&) const = default;
};

/// The guest's output that waits to be sent, in its order, bounded: once it is full, writers are told, and
/// owed a call when there is room again. It locks nothing.
class OutputQueue
{
  public:
    /// @param limits How much may wait, and how much goes into one event.
    explicit OutputQueue(Limits const& limits) noexcept;

    /// Takes output.
    /// @return Full where as much waits as may; the writer is then owed a call.
    [[nodiscard]] Room write(OutputCategory category, std::string_view bytes);

    /// The next part to send, no larger than one event may be.
    /// @return It; nothing where none waits.
    [[nodiscard]] std::optional<OutputPart> take();

    /// Every part to send. A character whose end was not written yet stays.
    [[nodiscard]] std::vector<OutputPart> takeAll();

    /// Every part to send, characters whose end was not written included: nothing more will be written.
    [[nodiscard]] std::vector<OutputPart> takeRest();

    /// Drops what waits and what will be written: nobody reads it any more.
    void drop();

    /// Whether a writer that was told Full is to be called now, which settles it.
    [[nodiscard]] bool takeOwedCall() noexcept;

    /// How many bytes wait.
    [[nodiscard]] std::size_t size() const noexcept { return _size; }

  private:
    /// Whether anybody reads the output.
    enum class Reader : uint8_t
    {
        Gone,
        There,
    };

    /// Whether a writer waits for room.
    enum class Owed : uint8_t
    {
        Nothing,
        Call,
    };

    [[nodiscard]] bool isFull() const noexcept { return _size >= _mostWaiting; }

    std::size_t _mostWaiting; ///< How many bytes may wait before a writer is told Full.
    std::size_t _partSize;    ///< The most bytes of one part.
    std::deque<OutputPart> _parts {};
    std::size_t _size = 0; ///< The bytes of _parts.
    /// For each category, the bytes of a character whose end was not written yet.
    std::array<std::string, OutputCategoryTable.size()> _unfinished {};
    Reader _reader = Reader::There;
    Owed _owed = Owed::Nothing;
};

/// How much of @p text can be cut off without cutting a character of UTF-8 in two.
/// @param text The text, any bytes.
/// @return Its size, or up to three bytes less where it ends within a character.
[[nodiscard]] std::size_t endOfCharacters(std::string_view text) noexcept;

/// @p name as a person is shown it: without control characters, and cut to @p most bytes. A module may name a
/// function anything.
[[nodiscard]] std::string shownName(std::string_view name, std::size_t most);

} // namespace isoline::dap::detail
