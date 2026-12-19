// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <limits>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/OptimizationBarrier.hpp>
#include <isoline/runtime/SharedBulk.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::runtime
{

/// Whether @p count items from @p offset fit in @p size, without overflowing.
/// @param offset The first item's index.
/// @param count How many items.
/// @param size The size of what they must fit in.
/// @return Whether offset + count <= size.
[[nodiscard]] constexpr bool fits(uint64_t offset, uint64_t count, uint64_t size) noexcept
{
    return offset <= size && count <= size - offset;
}

/// The Spectre mask spread from @p signs, whose sign is set exactly where a check fails: all ones where it
/// passes, zero where it fails. Every mask of this file and of the interpreter's checks is spread here.
///
/// Outside constant evaluation, where the compiler has an optimization barrier, two values pass through it:
/// - the value before its sign is spread: the mask is computed from the data on the path the check lets
///   through, never folded into the check's outcome, which the compiler knows there;
/// - the spread sign: a mask the compiler knows to be 0 or all ones it may turn into a select on the sign,
///   and that into a branch, as Clang 20 does in the threaded dispatch's narrow loads (#388). Its complement
///   is taken after the barrier, so that arm64 takes it with the caller's and, in one bic.
/// @param signs The value whose sign decides.
/// @return The mask.
[[nodiscard]] constexpr uint64_t maskOfSign(int64_t signs) noexcept
{
    constexpr auto SignShift = std::numeric_limits<int64_t>::digits;
    if !consteval
    {
        if constexpr (HasOptimizationBarrier)
            signs = barrierValue(signs);
    }
    auto spread = signs >> SignShift;
    if !consteval
    {
        if constexpr (HasOptimizationBarrier)
            spread = barrierValue(spread);
    }
    return static_cast<uint64_t>(~spread);
}

/// The Spectre mask of @p count items from @p offset in something of @p size items: all ones where they fit
/// (fits()), zero where they do not, computed without a branch from the same bound, so that code running
/// ahead of a mispredicted check sees an empty range at the start, never one the guest chose.
///
/// It is the sign of the items left after the range, of the items left after its first, and of the offset
/// and the count themselves, any of them negative meaning the range does not fit. Sizes stay below 2^63 (what
/// they measure is allocated), so for an offset and a count below 2^63 the differences cannot wrap past the
/// sign, and an offset or a count of 2^63 or more never fits. Every bounds check of an executor derives its
/// mask from it: a memory access of width bytes, a table element, the ranges of a bulk operation.
///
/// A template over the unsigned type, so that a test can try every pair of a narrow one.
/// @param offset The first item.
/// @param count How many items.
/// @param size The size; below half the type's range.
/// @return The mask.
template <std::unsigned_integral U>
[[nodiscard]] constexpr U rangeMask(U offset, U count, U size) noexcept
{
    using Signed = std::make_signed_t<U>;
    auto const room = static_cast<Signed>(static_cast<U>(size - offset));
    auto const left = static_cast<Signed>(static_cast<U>(size - offset - count));
    auto const signs = left | room | static_cast<Signed>(offset) | static_cast<Signed>(count);
    return static_cast<U>(maskOfSign(signs)); // A narrower sign extends to the 64 bits it is spread over.
}

/// How large a bulk operation's offsets and counts may be, which decides how its ranges are checked.
enum class RangeWidth : uint8_t
{
    Wide,   ///< Any 64-bit values: fits() and rangeMask(), every term of them.
    Narrow, ///< Each offset and count below 2^32, as memory 0's of i32 addresses are (the interpreter's
            ///< twins).
};

/// One range of a bulk operation: @p count items from @p offset in something of @p size items.
struct ItemRange
{
    uint64_t offset; ///< The first item.
    uint64_t count;  ///< How many items.
    uint64_t size;   ///< The size of what they must fit in.
};

/// What checkedRanges() decides of a bulk operation's ranges.
struct CheckedRanges
{
    int64_t left;  ///< Negative exactly where a range does not fit.
    uint64_t mask; ///< Their Spectre mask: all ones where every one fits, zero otherwise.
};

/// The check of @p ranges, ranges of offsets and counts of @p Width, and their Spectre mask (fits(),
/// rangeMask()). Where the compiler has an optimization barrier, the check is the sign of `left`, the items
/// left after each range or'ed with, for a wide range, rangeMask()'s other terms: the items left after its
/// first item, and the offset and the count themselves. With every size below 2^63 (memories and tables are
/// allocated), that sign is set exactly where a range does not fit, and the mask is spread from it
/// (maskOfSign()). A narrow range's end is below 2^33, so the items left after it decide alone. Without a
/// barrier (MSVC), wide ranges take fits() and rangeMask(), every term of them. Two words, not an optional:
/// GCC keeps an optional's flag in memory.
/// @param ranges The ranges.
/// @return The check and the mask.
template <RangeWidth Width, std::size_t Count>
[[nodiscard]] ISOLINE_RUNTIME_BULK CheckedRanges
checkedRanges(std::array<ItemRange, Count> const& ranges) noexcept
{
    if constexpr (HasOptimizationBarrier)
    {
        auto left = int64_t { 0 };
        for (auto const& range: ranges)
        {
            left |= static_cast<int64_t>(range.size - range.offset - range.count);
            if constexpr (Width == RangeWidth::Wide)
                left |= static_cast<int64_t>(range.size - range.offset) | static_cast<int64_t>(range.offset)
                        | static_cast<int64_t>(range.count);
        }
        return CheckedRanges { .left = left, .mask = maskOfSign(left) };
    }
    else
    {
        auto checked = CheckedRanges { .left = 0, .mask = ~uint64_t { 0 } };
        for (auto const& range: ranges)
        {
            if (!fits(range.offset, range.count, range.size))
                checked.left = -1;
            if constexpr (Width == RangeWidth::Narrow)
                checked.mask &= maskOfSign(static_cast<int64_t>(range.size - range.offset - range.count));
            else
                checked.mask &= rangeMask<uint64_t>(range.offset, range.count, range.size);
        }
        return checked;
    }
}

/// A poll a bulk operation calls before each granule: Store::poll(PollSite::BulkGranule), or a test's.
template <typename Poll>
concept GranulePoll = std::is_nothrow_invocable_r_v<std::expected<void, Trap>, Poll&>;

/// The order in which a bulk operation visits its granules.
enum class GranuleOrder : uint8_t
{
    Ascending,  ///< From the first item up: a fill, or a copy whose destination is not above its source.
    Descending, ///< From the last granule down: a copy whose destination is above its source, so that
                ///< no granule overwrites the source of one still to come.
};

/// The granule order of a copy from @p source to @p destination: what keeps an overlapping copy
/// within one memory or table correct, and the order every engine copies in.
/// @param source The first source item.
/// @param destination The first destination item.
/// @return Descending when @p destination is above @p source; Ascending otherwise.
[[nodiscard]] constexpr GranuleOrder copyOrder(uint64_t source, uint64_t destination) noexcept
{
    return destination > source ? GranuleOrder::Descending : GranuleOrder::Ascending;
}

/// The size of the granule of @p granule items at @p offset of a bulk operation over @p count items: what is
/// left from @p offset, at most @p granule, and 0 where @p offset is not below @p count. Computed without a
/// branch, an and-mask spread from the sign of the items left after @p offset's item or'ed with @p offset
/// itself, so that code running past a mispredicted loop exit, at an offset beyond the (possibly masked to 0)
/// count, works on an empty granule rather than one of @p granule items where `count - offset` wrapped. The
/// count stays below 2^63 (what it covers is allocated), so the difference cannot wrap past the sign, and an
/// offset of 2^63 or more, a descending order's wrapped ordinal, is never inside. Outside constant evaluation
/// the spread mask, not the sign, passes through barrierValue() where the compiler has one: a mask it knows
/// to be 0 or all ones it turns into a branch on the sign that hands memset the unmasked size, while one it
/// cannot relate to anything it must and into the size. The Spectre lint (scripts/check-spectre-select.py)
/// does not yet check the size handed to memset or memmove; a bulk call should pass it only when one bound
/// covers both its address and its count.
/// @param count How many items the operation covers; below 2^63.
/// @param offset The granule's first item.
/// @param granule The items of a full granule.
/// @return The granule's size: min(@p granule, @p count - @p offset) where @p offset < @p count, else 0.
[[nodiscard]] constexpr uint64_t granuleSize(uint64_t count, uint64_t offset, uint64_t granule) noexcept
{
    constexpr auto SignShift = std::numeric_limits<int64_t>::digits;
    auto const left = static_cast<int64_t>(count - offset - 1) | static_cast<int64_t>(offset);
    auto inside = ~(left >> SignShift);
    if !consteval
    {
        if constexpr (HasOptimizationBarrier)
            inside = barrierValue(inside);
    }
    return std::min(granule, count - offset) & static_cast<uint64_t>(inside);
}

/// forEachGranule() over more than one granule: its loop. Inlined as forEachGranule() is, so that neither
/// the poll nor the work has its address taken: their state would otherwise stay in memory on the common,
/// one-granule path too. Spectre: past a mispredicted exit the offset is beyond the count, whose granule is
/// empty (granuleSize()).
template <GranulePoll Poll, typename Work>
[[nodiscard]] ISOLINE_RUNTIME_BULK std::expected<void, Trap> forEachOfGranules(
    uint64_t count, uint64_t granule, GranuleOrder order, Poll& poll, Work const& work)
{
    auto const granules = (count / granule) + (count % granule != 0 ? 1 : 0);
    for (auto const index: std::views::iota(uint64_t { 0 }, granules))
    {
        auto const ordinal = order == GranuleOrder::Ascending ? index : granules - 1 - index;
        auto const offset = ordinal * granule;
        if (auto const polled = poll(); !polled)
            return polled;
        work(offset, granuleSize(count, offset, granule));
    }
    return {};
}

/// Runs @p work over the items [0, @p count) in granules of @p granule items, the last one possibly
/// shorter, polling before each: the bounded unit of work between two polls of a bulk operation.
/// Nothing is polled when @p count is 0.
/// @param count How many items.
/// @param granule The items of one granule; not 0.
/// @param order Which granule comes first.
/// @param poll Polled before each granule; its error ends the work there.
/// @param work Called with each granule's first item and its size.
/// @return Nothing, or the poll's error.
template <GranulePoll Poll, typename Work>
[[nodiscard]] ISOLINE_RUNTIME_BULK std::expected<void, Trap> forEachGranule(
    uint64_t count, uint64_t granule, GranuleOrder order, Poll& poll, Work const& work)
{
    // One granule at most, as most bulk operations are: its poll and its work, without the loop's arithmetic,
    // which is most of a short copy's cost beside the copy itself.
    if (count > granule) [[unlikely]]
        return forEachOfGranules(count, granule, order, poll, work);
    if (count == 0)
        return {};
    if (auto const polled = poll(); !polled)
        return polled;
    work(0, count);
    return {};
}

/// The items of one granule of a bulk operation over items of type @p T: BulkPollBytes of them, so 65'536
/// bytes of a memory or BulkPollElements references of a table.
template <typename T>
inline constexpr auto GranuleItems = BulkPollBytes / sizeof(T);

/// Fills @p count items of @p target from @p destination with @p value, as memory.fill and table.fill do:
/// the range is checked before anything is written, so an out-of-bounds fill changes nothing, and masked by
/// rangeMask(), so that code ahead of a mispredicted check fills nothing. The fill runs
/// upwards in granules of GranuleItems<T>, polling before each, so a poll that fails leaves the granules
/// before it filled.
///
/// Every engine runs a fill through it (the reference interpreter and the production one), so that they poll
/// and leave partial writes alike.
/// @param target The memory's bytes or the table's elements.
/// @param destination The first item filled.
/// @param count How many items.
/// @param value What each becomes.
/// @param outOfBounds The trap an out-of-bounds range ends with.
/// @param poll Polled before each granule.
/// @return Nothing, the trap @p outOfBounds, or the poll's error.
template <RangeWidth Width = RangeWidth::Wide, typename T, GranulePoll Poll>
[[nodiscard]] ISOLINE_RUNTIME_BULK std::expected<void, Trap> fillItems(std::span<T> target,
                                                                       uint64_t destination,
                                                                       uint64_t count,
                                                                       std::type_identity_t<T> const& value,
                                                                       TrapCode outOfBounds,
                                                                       Poll& poll)
{
    // Spectre: ahead of a mispredicted check the range is masked to an empty one at the start (rangeMask()).
    auto const checked = checkedRanges<Width>(std::array { ItemRange { destination, count, target.size() } });
    if (checked.left < 0)
        return trap(outOfBounds);
    auto const mask = checked.mask;
    destination &= mask;
    count &= mask;
    return forEachGranule(count,
                          GranuleItems<T>,
                          GranuleOrder::Ascending,
                          poll,
                          // By value: a captured local's address would keep it in memory, granules or not.
                          [target, destination, &value](uint64_t offset, uint64_t size) {
                              auto const items =
                                  target.subspan(static_cast<std::size_t>(destination + offset),
                                                 static_cast<std::size_t>(size));
                              // A memory's bytes through the fill kernel at the host's tier (unsharedFill());
                              // a table's elements item by item.
                              if constexpr (std::same_as<std::remove_const_t<T>, std::byte>)
                                  unsharedFill(items.data(), std::to_integer<uint8_t>(value), items.size());
                              else
                                  std::ranges::fill(items, value);
                          });
}

/// Copies @p count items from @p source of @p from to @p destination of @p to, as memory.copy and
/// table.copy do, @p from and @p to being the same memory or table or two of them: both ranges are checked
/// before anything is written, so an out-of-bounds copy changes nothing, and masked by rangeMask(), so that
/// code ahead of a mispredicted check copies nothing. The copy runs in granules of
/// GranuleItems<T>, polling before each, in copyOrder()'s order, and within a granule in the same direction,
/// so that an overlapping copy within one memory or table is correct and a poll that fails leaves the
/// granules before it copied.
///
/// Every engine runs a copy through it (the reference interpreter and the production one), so that they poll
/// and leave partial writes alike.
/// @param from The source's bytes or elements.
/// @param source The first item copied.
/// @param to The destination's bytes or elements; may be @p from.
/// @param destination Where the first item goes.
/// @param count How many items.
/// @param outOfBounds The trap either range out of bounds ends with.
/// @param poll Polled before each granule.
/// @return Nothing, the trap @p outOfBounds, or the poll's error.
template <RangeWidth Width = RangeWidth::Wide, typename T, GranulePoll Poll>
[[nodiscard]] ISOLINE_RUNTIME_BULK std::expected<void, Trap> copyItems(std::span<T const> from,
                                                                       uint64_t source,
                                                                       std::type_identity_t<std::span<T>> to,
                                                                       uint64_t destination,
                                                                       uint64_t count,
                                                                       TrapCode outOfBounds,
                                                                       Poll& poll)
{
    // Spectre: ahead of a mispredicted check both ranges are masked to empty ones at the start (rangeMask()),
    // so no speculative copy moves host bytes into the guest's memory, where its next load could forward
    // them.
    auto const checked = checkedRanges<Width>(
        std::array { ItemRange { source, count, from.size() }, ItemRange { destination, count, to.size() } });
    if (checked.left < 0)
        return trap(outOfBounds);
    auto const mask = checked.mask;
    source &= mask;
    destination &= mask;
    count &= mask;
    auto const order = copyOrder(source, destination);
    // By value: a captured local's address would keep it in memory, granules or not.
    return forEachGranule(
        count, GranuleItems<T>, order, poll, [from, to, source, destination](uint64_t offset, uint64_t size) {
            auto const granuleFrom =
                from.subspan(static_cast<std::size_t>(source + offset), static_cast<std::size_t>(size));
            auto const granuleTo =
                to.subspan(static_cast<std::size_t>(destination + offset), static_cast<std::size_t>(size));
            // Bytes and other trivially copyable items move as one memmove, overlapping or not, onto itself
            // too: GCC 14's std::ranges::copy of std::byte copies item by item (shootout-memmove: 8.9x WAMR's
            // instructions).
            if constexpr (std::is_trivially_copyable_v<T>)
                std::memmove(granuleTo.data(), granuleFrom.data(), granuleFrom.size_bytes());
            else if (granuleFrom.data() == granuleTo.data())
                // A copy onto itself changes nothing, and std::ranges::copy may not overlap it.
                return;
            else if (copyOrder(source, destination) == GranuleOrder::Ascending)
                std::ranges::copy(granuleFrom, granuleTo.begin());
            else
                std::ranges::copy_backward(granuleFrom, granuleTo.end());
        });
}

/// Copies part of a segment into a table or memory, as table.init and memory.init do, and as
/// instantiation does with each whole active segment, each item made what @p target holds by @p project:
/// both ranges are checked before anything is copied, so an out-of-bounds copy changes nothing, and masked by
/// rangeMask(), so that code ahead of a mispredicted check copies nothing. The copy runs in granules of
/// BulkPollBytes bytes, polling before each, so a poll that fails leaves the granules before it copied.
/// @param segment The segment's items: element references or data bytes; empty once dropped.
/// @param source The first item of @p segment to copy.
/// @param count How many items to copy.
/// @param target The table's slots or the memory's bytes.
/// @param destination Where in @p target the first item goes.
/// @param outOfBounds The trap either range out of bounds ends with.
/// @param poll Polled before each granule.
/// @param project What a segment's item is in @p target: a reference's table slot (Store::slotOf()).
/// @return Nothing, the trap @p outOfBounds, or the poll's error.
template <typename S, typename T, GranulePoll Poll, std::invocable<S const&> Project>
[[nodiscard]] std::expected<void, Trap> copySegment(std::span<S const> segment,
                                                    uint64_t source,
                                                    uint64_t count,
                                                    std::span<T> target,
                                                    uint64_t destination,
                                                    TrapCode outOfBounds,
                                                    Poll poll,
                                                    Project project)
{
    // Spectre: ahead of a mispredicted check both ranges are masked to empty ones at the start (rangeMask()).
    auto const checked = checkedRanges<RangeWidth::Wide>(std::array {
        ItemRange { source, count, segment.size() }, ItemRange { destination, count, target.size() } });
    if (checked.left < 0)
        return trap(outOfBounds);
    auto const mask = checked.mask;
    source &= mask;
    destination &= mask;
    count &= mask;
    // A segment is never the table or memory it is copied into, so the granules go upwards. By value: a
    // captured local's address would keep it in memory, where the mask's value reaches the copy only through
    // it.
    return forEachGranule(
        count,
        GranuleItems<T>,
        GranuleOrder::Ascending,
        poll,
        [segment, target, source, destination, &project](uint64_t offset, uint64_t size) {
            std::ranges::transform(
                segment.subspan(static_cast<std::size_t>(source + offset), static_cast<std::size_t>(size)),
                target.begin() + static_cast<std::ptrdiff_t>(destination + offset),
                project);
        });
}

/// copySegment() of items @p target holds as they are: a data segment's bytes.
/// @param segment The segment's items; empty once dropped.
/// @param source The first item of @p segment to copy.
/// @param count How many items to copy.
/// @param target The memory's bytes; of the item type @p segment names.
/// @param destination Where in @p target the first item goes.
/// @param outOfBounds The trap either range out of bounds ends with.
/// @param poll Polled before each granule.
/// @return Nothing, the trap @p outOfBounds, or the poll's error.
template <typename T, GranulePoll Poll>
[[nodiscard]] std::expected<void, Trap> copySegment(std::span<T const> segment,
                                                    uint64_t source,
                                                    uint64_t count,
                                                    std::type_identity_t<std::span<T>> target,
                                                    uint64_t destination,
                                                    TrapCode outOfBounds,
                                                    Poll poll)
{
    return copySegment(
        segment, source, count, target, destination, outOfBounds, std::move(poll), std::identity {});
}

/// copySegment() of a data segment into a shared memory, as memory.init and an active data segment do there:
/// the same checks, masking and granules, each granule written in relaxed steps (sharedWrite()), since
/// another agent may read the bytes while they are written (D5).
/// @param segment The segment's bytes; empty once dropped.
/// @param source The first byte of @p segment to copy.
/// @param count How many bytes to copy.
/// @param target The shared memory's first byte.
/// @param targetBytes The memory's size, read once for the check, as instantiation's bounds checks are
///                    atomic.
/// @param destination Where in the memory the first byte goes.
/// @param outOfBounds The trap either range out of bounds ends with.
/// @param poll Polled before each granule.
/// @return Nothing, the trap @p outOfBounds, or the poll's error.
template <GranulePoll Poll>
[[nodiscard]] std::expected<void, Trap> copySegmentToShared(std::span<std::byte const> segment,
                                                            uint64_t source,
                                                            uint64_t count,
                                                            std::byte* target,
                                                            uint64_t targetBytes,
                                                            uint64_t destination,
                                                            TrapCode outOfBounds,
                                                            Poll poll)
{
    auto const checked = checkedRanges<RangeWidth::Wide>(std::array {
        ItemRange { source, count, segment.size() }, ItemRange { destination, count, targetBytes } });
    if (checked.left < 0)
        return trap(outOfBounds);
    auto const mask = checked.mask;
    source &= mask;
    destination &= mask;
    count &= mask;
    return forEachGranule(count,
                          GranuleItems<std::byte>,
                          GranuleOrder::Ascending,
                          poll,
                          [segment, target, source, destination](uint64_t offset, uint64_t size) {
                              sharedWrite(target + destination + offset,
                                          segment.subspan(static_cast<std::size_t>(source + offset),
                                                          static_cast<std::size_t>(size)));
                          });
}

/// fillItems() of a shared memory's bytes, as memory.fill does there: the same checks, masking and granules,
/// each granule written by sharedFill() (the fill kernel at the host's tier, x86-64's or arm64's, or relaxed
/// steps where the build has none), since another agent may read the bytes while they are written (D5).
/// @param target The memory's first byte.
/// @param targetBytes The memory's length, read once for the check.
/// @param destination The first byte filled.
/// @param count How many bytes.
/// @param value What each becomes.
/// @param outOfBounds The trap an out-of-bounds range ends with.
/// @param poll Polled before each granule.
/// @return Nothing, the trap @p outOfBounds, or the poll's error.
template <GranulePoll Poll>
[[nodiscard]] std::expected<void, Trap> fillSharedBytes(std::byte* target,
                                                        uint64_t targetBytes,
                                                        uint64_t destination,
                                                        uint64_t count,
                                                        uint8_t value,
                                                        TrapCode outOfBounds,
                                                        Poll& poll)
{
    auto const checked =
        checkedRanges<RangeWidth::Wide>(std::array { ItemRange { destination, count, targetBytes } });
    if (checked.left < 0)
        return trap(outOfBounds);
    auto const mask = checked.mask;
    destination &= mask;
    count &= mask;
    return forEachGranule(count,
                          GranuleItems<std::byte>,
                          GranuleOrder::Ascending,
                          poll,
                          [target, destination, value](uint64_t offset, uint64_t size) {
                              sharedFill(target + destination + offset, value, size);
                          });
}

/// copyItems() of bytes where either memory is shared, as memory.copy does there: the same checks, masking,
/// granules and order, each granule copied by sharedCopy() (the copy kernel at the host's tier, x86-64's or
/// arm64's, or relaxed steps where the build has none), overlap-safe, since another agent may access the
/// bytes while they are copied (D5).
/// @param from The source memory's first byte.
/// @param fromBytes The source's length, read once for the check.
/// @param source The first byte copied.
/// @param to The destination memory's first byte; may be @p from.
/// @param toBytes The destination's length, read once for the check.
/// @param destination Where the first byte goes.
/// @param count How many bytes.
/// @param outOfBounds The trap either range out of bounds ends with.
/// @param poll Polled before each granule.
/// @return Nothing, the trap @p outOfBounds, or the poll's error.
template <GranulePoll Poll>
[[nodiscard]] std::expected<void, Trap> copySharedBytes(std::byte const* from,
                                                        uint64_t fromBytes,
                                                        uint64_t source,
                                                        std::byte* to,
                                                        uint64_t toBytes,
                                                        uint64_t destination,
                                                        uint64_t count,
                                                        TrapCode outOfBounds,
                                                        Poll& poll)
{
    auto const checked = checkedRanges<RangeWidth::Wide>(
        std::array { ItemRange { source, count, fromBytes }, ItemRange { destination, count, toBytes } });
    if (checked.left < 0)
        return trap(outOfBounds);
    auto const mask = checked.mask;
    source &= mask;
    destination &= mask;
    count &= mask;
    return forEachGranule(count,
                          GranuleItems<std::byte>,
                          copyOrder(source, destination),
                          poll,
                          [from, to, source, destination](uint64_t offset, uint64_t size) {
                              sharedCopy(to + destination + offset, from + source + offset, size);
                          });
}

} // namespace isoline::runtime
