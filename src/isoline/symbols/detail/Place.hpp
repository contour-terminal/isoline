// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

/// Why the bits of a value cannot be read.
///
/// The enumerators are the rows of MissingTable, in the same order.
enum class Missing : uint8_t
{
    NotAvailable, ///< Nobody can tell: the program does not keep them, or the debug information does not say.
    MaybeOverwritten, ///< The Wasm local they were in may have another value by now (LocalStates).
    Overwritten,      ///< It has one.
    Unjudged,         ///< It may have one: the code was too much to look at within the memory budget.
    Untraced,         ///< It may have one: SymbolOptions::locationBudget did not let anybody find out.
    /// They are in the function's stack frame, and the Wasm local that had its address may have another value
    /// by now (frameBaseLocalAt()).
    FrameLost,
    OutsideMemory, ///< They would lie outside of the memory.
    NoMemory,      ///< The module has no memory.
};

/// What a value's text says instead.
/// @param reason Why it cannot be read.
/// @return The words.
[[nodiscard]] std::string_view textOf(Missing reason) noexcept;

/// Why bits are missing whose Wasm local, or that of the address of their stack frame, the optimiser has
/// given to something else, or may have.
/// @param reason Why they cannot be read.
/// @return A sentence for a person; empty for any other reason.
[[nodiscard]] std::string_view explanationOf(Missing reason) noexcept;

/// Whether bits are missing for a reason that says nothing about the program: it may be sound.
/// @param reason Why they cannot be read.
/// @return true where the debug information, or what the optimiser made, does not let anybody know them.
[[nodiscard]] constexpr bool isUnknown(Missing reason) noexcept
{
    return reason != Missing::OutsideMemory && reason != Missing::NoMemory;
}

/// A piece of a variable that the guest was asked for in vain.
struct UnreadPiece
{
    uint64_t bit = 0;                    ///< Where it begins in the variable.
    Missing why = Missing::NotAvailable; ///< Why it is missing.
};

/// Where a value is, or a part of one: at an address, or within what the parts of a variable's location hold.
/// A small value; copies share the location.
class Place
{
  public:
    /// Nowhere: nothing of it can be read.
    Place() = default;

    /// In memory.
    /// @param address Its first byte.
    /// @return The place.
    [[nodiscard]] static Place at(uint64_t address) noexcept;

    /// Where a location expression leads.
    /// @param location What dwarf::evaluate() gave for the variable.
    /// @param unread Why pieces are missing that the guest was asked for in vain, by where they begin.
    /// @return The place of the whole variable.
    [[nodiscard]] static Place of(dwarf::Location location, std::vector<UnreadPiece> unread = {});

    /// The place of a part.
    /// @param bytes How far behind the start of this one it begins.
    /// @param bits How many bits further.
    /// @return It; outside of the memory if that is beyond the last address.
    [[nodiscard]] Place within(uint64_t bytes, uint64_t bits = 0) const;

    /// Its address in memory.
    /// @return It; nothing for what is not in memory as a whole, or does not begin at a byte.
    [[nodiscard]] std::optional<uint64_t> address() const noexcept;

    /// Where its first bit is kept, to tell two places apart.
    /// @return That, without a type; nothing for what is kept nowhere.
    [[nodiscard]] std::optional<ValuePlace> identity() const;

    /// Reads bits.
    /// @param guest What to read.
    /// @param count How many, at most Wide::Bits.
    /// @return Them, with 0 above; or why one of them cannot be read.
    [[nodiscard]] std::expected<Wide, Missing> read(IGuest& guest, uint32_t count) const;

    /// Whether anything of a larger value can be read: a page of its children may still tell why one cannot.
    /// @param guest What to read.
    /// @param bytes The size of the value.
    /// @return Nothing, or why there is nothing of it.
    [[nodiscard]] std::expected<void, Missing> probe(IGuest& guest, uint64_t bytes) const;

    /// Whether each of its bits is kept somewhere, and not just computed.
    /// @param count How many it has, at most Wide::Bits.
    /// @return true for one in memory or in Wasm values: there it can be changed, if anything can.
    [[nodiscard]] bool isKept(uint32_t count) const;

    /// Changes bits: all of them, or none. Every other bit that shares a byte or a Wasm value with them keeps
    /// its value.
    /// @param guest What to write.
    /// @param count How many, at most Wide::Bits.
    /// @param value Them.
    /// @return Nothing; NotAvailable if one of them is not kept anywhere, or cannot be changed there.
    [[nodiscard]] std::expected<void, Missing> write(IGuest& guest, uint32_t count, Wide const& value) const;

    /// How many bits the Wasm value has that holds the variable this is the place of, and nothing else.
    /// @param guest What to read.
    /// @return Their count; nothing for a variable that lies elsewhere or in pieces, and for a part of one.
    [[nodiscard]] std::optional<uint32_t> wasmBits(IGuest& guest) const;

  private:
    /// Bits that lie next to each other in one of the parts.
    struct Segment
    {
        dwarf::Piece piece {}; ///< The part.
        uint64_t bit = 0;      ///< Where the part begins in the variable.
        uint64_t from = 0;     ///< The first of them there, from its first byte on.
        uint32_t to = 0;       ///< The first of them in the value.
        uint32_t count = 0;    ///< How many.
    };

    /// Why a piece is unavailable that begins at @p bit of the variable.
    [[nodiscard]] Missing reasonOf(dwarf::Unavailable const& unavailable, uint64_t bit) const noexcept;

    /// Where each bit is.
    [[nodiscard]] std::expected<std::vector<Segment>, Missing> segments(uint32_t count) const;

    std::shared_ptr<dwarf::Location const> _location; ///< Null for a place at an address, and for nowhere.
    std::shared_ptr<std::vector<UnreadPiece> const> _unread; ///< Null if there is none.
    std::optional<uint64_t> _address;                        ///< Without a location; nothing for nowhere.
    Missing _reason = Missing::NotAvailable;                 ///< For nowhere: why nothing of it can be read.
    uint64_t _bitOffset = 0; ///< From the start of the location or the address.

    /// Whether it is a part of a value.
    enum class Extent : uint8_t
    {
        Whole,
        Part,
    };
    Extent _extent = Extent::Whole;
};

} // namespace isoline::symbols::detail
