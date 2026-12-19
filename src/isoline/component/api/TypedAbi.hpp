// SPDX-License-Identifier: Apache-2.0
#pragma once

// The canonical ABI of the typed layer's direct route (D7's rule, Task 23b): what TypeOf's rows lower a C++
// value with and lift one by, straight between C++ and a callee's core values and linear memory, with no
// canonical::Values between. A value's shape and flattening are its C++ type's, computed at compile time
// (definitions.py's elem_size, alignment and flatten_type); bind checks the component's type against the
// C++ one, so they are the callee's. Strings and lists are copied once, from the C++ object into guest
// memory or out of it into the C++ object; host buffers come from the store's canonical::ScratchPool.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/Inline.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/GuestMemory.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Strings.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Unicode.hpp>
#include <isoline/component/canonical/Values.hpp>

namespace isoline::component::api::typed::detail
{

using binary::CoreValueKind;
using canonical::Trap;

/// A value's footprint in memory: definitions.py's elem_size and alignment.
struct Shape
{
    uint32_t size = 0;      ///< Its bytes.
    uint32_t alignment = 1; ///< Its alignment, a power of two.
};

/// definitions.py's align_to, for a power-of-two @p alignment.
[[nodiscard]] consteval uint32_t alignUp(uint32_t offset, uint32_t alignment) noexcept
{
    return (offset + alignment - 1) & ~(alignment - 1);
}

/// The bytes of the discriminant of a variant of @p cases cases (definitions.py's discriminant_type).
[[nodiscard]] consteval uint32_t discriminantBytes(std::size_t cases) noexcept
{
    if (cases <= 0x100)
        return 1;
    return cases <= 0x1'0000 ? 2 : 4;
}

/// The core type a variant's slot takes when two cases put @p first and @p second there
/// (definitions.py's join).
[[nodiscard]] consteval CoreValueKind join(CoreValueKind first, CoreValueKind second) noexcept
{
    if (first == second)
        return first;
    auto const isPair = [&](CoreValueKind one, CoreValueKind other) {
        return (first == one && second == other) || (first == other && second == one);
    };
    return isPair(CoreValueKind::I32, CoreValueKind::F32) ? CoreValueKind::I32 : CoreValueKind::I64;
}

/// The flattening of values laid side by side (a record's fields, a tuple's elements): theirs, in order.
template <std::size_t... Sizes>
[[nodiscard]] consteval auto concatenated(std::array<CoreValueKind, Sizes> const&... parts) noexcept
{
    auto result = std::array<CoreValueKind, (Sizes + ... + 0)> {};
    auto next = std::size_t { 0 };
    [[maybe_unused]] auto const append = [&](auto const& part) consteval {
        for (auto const kind: part)
            result[next++] = kind;
    };
    (append(parts), ...);
    return result;
}

/// @p part, @p Count times over: a fixed-length list's flattening (definitions.py's flatten_type of
/// `list<T, N>`).
template <std::size_t Count, std::size_t Size>
[[nodiscard]] consteval auto repeated(std::array<CoreValueKind, Size> const& part) noexcept
{
    auto result = std::array<CoreValueKind, Count * Size> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, result.size()))
        result[index] = part[index % Size];
    return result;
}

/// The flattening of a variant whose cases' payloads flatten to @p payloads (definitions.py's
/// flatten_variant): an i32 discriminant, then each slot the payloads share, joined.
template <std::size_t... Sizes>
[[nodiscard]] consteval auto variantFlattening(std::array<CoreValueKind, Sizes> const&... payloads) noexcept
{
    constexpr auto Slots = std::max({ std::size_t { 0 }, Sizes... });
    auto result = std::array<CoreValueKind, 1 + Slots> {};
    result[0] = CoreValueKind::I32;
    auto filled = std::array<bool, 1 + Slots> {};
    [[maybe_unused]] auto const share = [&](auto const& payload) consteval {
        for (auto const index: std::views::iota(std::size_t { 0 }, payload.size()))
        {
            auto& slot = result[1 + index];
            slot = filled[1 + index] ? join(slot, payload[index]) : payload[index];
            filled[1 + index] = true;
        }
    };
    (share(payloads), ...);
    return result;
}

/// The footprint of values laid side by side, each at its alignment (definitions.py's elem_size_record).
template <std::size_t Count>
[[nodiscard]] consteval Shape fieldsShape(std::array<Shape, Count> const& fields) noexcept
{
    auto size = uint32_t { 0 };
    auto alignment = uint32_t { 1 };
    for (auto const& field: fields)
    {
        size = alignUp(size, field.alignment) + field.size;
        alignment = std::max(alignment, field.alignment);
    }
    return Shape { .size = alignUp(size, alignment), .alignment = alignment };
}

/// The offset of each of the values laid side by side.
template <std::size_t Count>
[[nodiscard]] consteval std::array<uint32_t, Count> fieldOffsets(
    std::array<Shape, Count> const& fields) noexcept
{
    auto offsets = std::array<uint32_t, Count> {};
    auto size = uint32_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, Count))
    {
        size = alignUp(size, fields[index].alignment);
        offsets[index] = size;
        size += fields[index].size;
    }
    return offsets;
}

/// The largest alignment of a variant's payloads, and of its discriminant.
template <std::size_t Count>
[[nodiscard]] consteval uint32_t casesAlignment(std::array<Shape, Count> const& payloads) noexcept
{
    auto alignment = discriminantBytes(Count);
    for (auto const& payload: payloads)
        alignment = std::max(alignment, payload.alignment);
    return alignment;
}

/// The footprint of a variant of these payloads (definitions.py's elem_size_variant).
template <std::size_t Count>
[[nodiscard]] consteval Shape casesShape(std::array<Shape, Count> const& payloads) noexcept
{
    auto const alignment = casesAlignment(payloads);
    auto largest = uint32_t { 0 };
    for (auto const& payload: payloads)
        largest = std::max(largest, payload.size);
    return Shape { .size = alignUp(alignUp(discriminantBytes(Count), alignment) + largest, alignment),
                   .alignment = alignment };
}

/// Where a variant's payload begins: past its discriminant, at the payloads' alignment.
template <std::size_t Count>
[[nodiscard]] consteval uint32_t payloadOffset(std::array<Shape, Count> const& payloads) noexcept
{
    return alignUp(discriminantBytes(Count), casesAlignment(payloads));
}

/// definitions.py's canonicalize_nan32/64 in the DETERMINISTIC_PROFILE (Global Constraints): a NaN's bits
/// become the canonical NaN's.
template <typename Float>
[[nodiscard]] constexpr auto canonicalBits(Float value) noexcept
{
    if constexpr (std::is_same_v<Float, float>)
    {
        auto const bits = std::bit_cast<uint32_t>(value);
        auto const isNan = (bits & 0x7f80'0000U) == 0x7f80'0000U && (bits & 0x007f'ffffU) != 0;
        return isNan ? uint32_t { 0x7fc0'0000 } : bits;
    }
    else
    {
        auto const bits = std::bit_cast<uint64_t>(value);
        auto const isNan =
            (bits & 0x7ff0'0000'0000'0000U) == 0x7ff0'0000'0000'0000U && (bits & 0x000f'ffff'ffff'ffffU) != 0;
        return isNan ? uint64_t { 0x7ff8'0000'0000'0000 } : bits;
    }
}

/// The core value of @p kind holding the low bits of @p bits.
[[nodiscard]] constexpr isoline::api::Value coreValue(CoreValueKind kind, uint64_t bits) noexcept
{
    switch (kind)
    {
        case CoreValueKind::I32: return isoline::api::I32 { static_cast<uint32_t>(bits) };
        case CoreValueKind::I64: return isoline::api::I64 { bits };
        case CoreValueKind::F32: return isoline::api::F32 { static_cast<uint32_t>(bits) };
        case CoreValueKind::F64: break;
    }
    return isoline::api::F64 { bits };
}

/// The bits of a core value of one of the four number types (checked).
[[nodiscard]] inline uint64_t bitsOfCore(isoline::api::Value const& value) noexcept
{
    // By its index, not std::visit, which calls through a table of functions.
    if (auto const* number = std::get_if<isoline::api::I32>(&value))
        return number->bits;
    if (auto const* number = std::get_if<isoline::api::I64>(&value))
        return number->bits;
    if (auto const* number = std::get_if<isoline::api::F32>(&value))
        return number->bits;
    auto const* number = std::get_if<isoline::api::F64>(&value);
    Require(number != nullptr);
    return number->bits;
}

/// Core values written in order: a lowering's flat arguments or results.
class FlatWriter
{
  public:
    /// A writer at the first of @p values.
    explicit FlatWriter(std::span<isoline::api::Value> values) noexcept: _values { values } {}

    /// Appends a value of @p kind holding @p bits (checked: there is room).
    void push(CoreValueKind kind, uint64_t bits) noexcept
    {
        Require(_next < _values.size());
        _values[_next++] = coreValue(kind, bits);
    }

    /// Gives the values from @p first on the kinds of @p kinds, their bits kept, and appends values of the
    /// rest of them holding zero: a variant's payload as its joined slots carry it (lower_flat_variant).
    void join(std::size_t first, std::span<CoreValueKind const> kinds) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, kinds.size()))
        {
            auto const at = first + index;
            if (at < _next)
                _values[at] = coreValue(kinds[index], bitsOfCore(_values[at]));
            else
                push(kinds[index], 0);
        }
    }

    /// The values written.
    [[nodiscard]] std::size_t written() const noexcept { return _next; }

  private:
    std::span<isoline::api::Value> _values;
    std::size_t _next = 0;
};

/// Core values read in order: a lift's flat arguments or results. A narrower value read from a joined
/// variant slot is its low bits, which is what every row takes of the bits next() returns.
class FlatReader
{
  public:
    /// A reader at the first of @p values.
    explicit FlatReader(std::span<isoline::api::Value const> values) noexcept: _values { values } {}

    /// The bits of the next value (checked: one is left).
    [[nodiscard]] uint64_t next() noexcept
    {
        Require(_next < _values.size());
        return bitsOfCore(_values[_next++]);
    }

    /// Skips to the value at @p index, past a variant case's unused slots (checked: not backwards).
    void skipTo(std::size_t index) noexcept
    {
        Require(index >= _next && index <= _values.size());
        _next = index;
    }

    /// The values read.
    [[nodiscard]] std::size_t position() const noexcept { return _next; }

  private:
    std::span<isoline::api::Value const> _values;
    std::size_t _next = 0;
};

/// What a direct lowering writes through: the callee's (or, for a host function's results, the caller's)
/// side, its memory, `realloc` and string encoding, its polls and the store's scratch buffers.
struct Lowering
{
    canonical::LiftContext& context; ///< The side lowered into.
};

/// What a lift charges for one value besides the bytes it holds, the unit of both routes (Task 23b): a lift
/// charges a value as a canonical::Values holding it would, its node, a string's or list's range, and a
/// root per value of the call, so that a cap (FunctionTypeSpec::maxCallBytes, maxLiveValueBytes) admits the
/// same values on the direct route as on the Values route.
inline constexpr auto NodeBytes = uint64_t { sizeof(canonical::ValueNode) };
inline constexpr auto RangeBytes = uint64_t { sizeof(canonical::ValueRange) }; ///< A string's or list's.
inline constexpr auto RootBytes = uint64_t { sizeof(uint32_t) };               ///< One per value of a call.
/// The bytes a std::map node takes besides its entry, its links and colour: four words in libstdc++,
/// libc++ and the MSVC STL alike.
inline constexpr auto MapNodeOverheadBytes = uint64_t { 4 * sizeof(void*) };

/// What a direct lift reads through, and the budget the host bytes of what it builds are charged to while
/// the call runs: the store's live-value budget, and a host call's cap within it when it has one (every
/// charge taken from both, whole or not at all, as canonical::LiveBytesBudget's of a host call). The charges
/// end with the lift, once the C++ objects are the embedder's, as a canonical::Values the typed layer read
/// and destroyed did. They are the budget's local bytes (chargeLocal()): a lift is charged and released
/// on the store's thread, and nothing it holds outlives it.
class Lifting
{
  public:
    /// @param context The side lifted from.
    /// @param budget The store's budget; outlives the lift.
    /// @param callCap A host call's cap within it; none for none.
    Lifting(canonical::LiftContext& context,
            canonical::LiveBytesBudget& budget,
            std::optional<uint64_t> callCap = std::nullopt) noexcept:
        _context { &context }, _budget { &budget }, _callCap { callCap }
    {
    }
    Lifting(Lifting const&) = delete;
    Lifting& operator=(Lifting const&) = delete;
    Lifting(Lifting&&) = delete;
    Lifting& operator=(Lifting&&) = delete;
    ~Lifting() { _budget->releaseLocal(_charged); }

    /// The side lifted from.
    [[nodiscard]] canonical::LiftContext& context() const noexcept { return *_context; }

    /// Counts @p bytes that no allocation holds, a value's node or root (NodeBytes): charged with the next
    /// charge(), or by settle(), so that a call's fixed values cost one charge.
    void count(uint64_t bytes) noexcept { _counted += bytes; }

    /// Charges @p bytes before they are allocated, and what count() counted before them.
    /// @return Nothing; or HostCallBytes at a host call's cap, LiveValueBytes at the store's limit.
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<void, Trap> charge(uint64_t bytes)
    {
        auto const total = std::exchange(_counted, 0) + bytes;
        if (_callCap && total > *_callCap - _charged)
            return std::unexpected { canonical::trapOf(canonical::TrapCode::HostCallBytes, *_callCap) };
        if (auto charged = _budget->chargeLocal(total); !charged)
            return std::unexpected { canonical::trapOf(canonical::TrapCode::LiveValueBytes,
                                                       charged.error().limit) };
        _charged += total;
        return {};
    }

    /// Charges what count() counted since the last charge: the end of a lift.
    /// @return Nothing, or charge()'s trap.
    [[nodiscard]] std::expected<void, Trap> settle()
    {
        if (_counted == 0)
            return {};
        return charge(0);
    }

    /// Gives back @p bytes of what it charged, once the host freed them (checked: charged).
    void release(uint64_t bytes) noexcept
    {
        Require(bytes <= _charged);
        _budget->releaseLocal(bytes);
        _charged -= bytes;
    }

  private:
    canonical::LiftContext* _context;
    canonical::LiveBytesBudget* _budget;
    std::optional<uint64_t> _callCap;
    uint64_t _charged = 0; ///< What the lift charged so far, released at its end.
    uint64_t _counted = 0; ///< What count() counted since the last charge.
};

/// The most bytes a tuple a call reads or writes whole (its parameters, or its result, past the core
/// values) takes on the host's stack; a larger one goes through a scratch buffer.
inline constexpr auto StackTupleBytes = std::size_t { 64 };

/// Calls @p use with a host buffer of @p Size bytes for a tuple read or written whole: on the stack, zeroed,
/// up to StackTupleBytes, else a scratch buffer of @p scratch, zeroed as far as @p Size reaches.
template <std::size_t Size, typename Use>
[[nodiscard]] auto withBuffer(canonical::ScratchPool& scratch, Use const& use)
{
    static_assert(Size <= canonical::ScratchPool::BufferBytes);
    if constexpr (Size <= StackTupleBytes)
    {
        auto bytes = std::array<std::byte, Size> {};
        return use(std::span<std::byte> { bytes });
    }
    else
    {
        auto const lease = scratch.lease();
        auto const bytes = lease.bytes().first(Size);
        std::ranges::fill(bytes, std::byte {});
        return use(bytes);
    }
}

/// The little-endian bits of @p bytes, at most eight.
[[nodiscard]] inline uint64_t littleEndianBits(std::span<std::byte const> bytes) noexcept
{
    auto bits = uint64_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        bits |= uint64_t { std::to_integer<uint8_t>(bytes[index]) } << (8U * index);
    return bits;
}

/// Writes the low bytes of @p bits into @p bytes, little-endian.
inline void putLittleEndian(std::span<std::byte> bytes, uint64_t bits) noexcept
{
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        bytes[index] = static_cast<std::byte>((bits >> (8U * index)) & 0xffU);
}

/// The trap of a discriminant past a variant's, an enum's, an option's or a result's cases.
[[nodiscard]] inline Trap invalidDiscriminant(uint64_t discriminant, std::size_t cases)
{
    return canonical::trapOf(canonical::TrapCode::InvalidDiscriminant, discriminant, cases);
}

/// convert_i32_to_char: the code point of @p bits, or InvalidChar past U+10FFFF and on surrogates.
[[nodiscard]] inline std::expected<char32_t, Trap> charOf(uint64_t bits)
{
    if (bits >= 0x11'0000 || (bits >= 0xd800 && bits <= 0xdfff))
        return std::unexpected { canonical::trapOf(canonical::TrapCode::InvalidChar,
                                                   std::format("{:#x}", bits)) };
    return static_cast<char32_t>(bits);
}

/// Whether @p codePoint is a Unicode scalar value, which a `char` holds.
[[nodiscard]] constexpr bool isScalarValue(char32_t codePoint) noexcept
{
    return codePoint <= canonical::MaxCodePoint && (codePoint < 0xd800 || codePoint > 0xdfff);
}

/// Whether @p text is UTF-8 a string may hold: well-formed, and within MaxStringByteLength.
[[nodiscard]] inline bool isStringValue(std::string_view text) noexcept
{
    if (text.size() > canonical::MaxStringByteLength)
        return false;
    auto reader =
        canonical::CodePointReader { std::as_bytes(std::span { text }), canonical::SimpleEncoding::Utf8 };
    // ASCII, the common case, is valid byte by byte, and looked at eight at a time.
    reader.skipAscii(text.size());
    while (true)
    {
        auto const codePoint = reader.next();
        if (!codePoint)
            return false;
        if (!*codePoint)
            return true;
    }
}

/// An address or a length the direct route got back from the canonical layer: the route runs only with a
/// 32-bit memory (runtime::directPlanOf()), whose `realloc` returns an i32, so it fits 32 bits (checked).
/// @param value The address or the length.
/// @return It, narrowed.
[[nodiscard]] inline uint32_t narrowed(uint64_t value) noexcept
{
    Require(value <= std::numeric_limits<uint32_t>::max());
    return static_cast<uint32_t>(value);
}

/// A block of @p bytes at @p alignment from the lowering side's `realloc`, checked: definitions.py's
/// store_list_into_range's and lower_flat_values' allocation. A size past any 32-bit memory traps first.
[[nodiscard]] inline std::expected<uint32_t, Trap> allocate(Lowering& lowering,
                                                            uint64_t bytes,
                                                            uint32_t alignment)
{
    Require(lowering.context.memory != nullptr);
    if (bytes > std::numeric_limits<uint32_t>::max())
        // uncovered-begin(list-bytes)
        return std::unexpected { canonical::trapOf(
            canonical::TrapCode::OutOfBounds,
            std::format("a list of {} bytes, more than any 32-bit memory holds", bytes)) };
    // uncovered-end(list-bytes)
    return canonical::reallocate(*lowering.context.memory, 0, 0, alignment, bytes).transform(narrowed);
}

/// Writes @p bytes at @p address, then counts them for the polls: a block's elements or a tuple a lowering
/// filled. Precondition (checked): the bytes lie in a range checked before, in a block a `realloc` returned
/// or one checkRange() or checkList() passed, which a memory that only grows keeps in bounds; so only the
/// poll fails.
/// @return Nothing, or the trap of the poll (Interrupted, or the step charge's).
[[nodiscard]] ISOLINE_ALWAYS_INLINE inline std::expected<void, Trap> writeBlock(
    Lowering& lowering, uint32_t address, std::span<std::byte const> bytes)
{
    auto& memory = *lowering.context.memory;
    auto const written = memory.write(address, bytes);
    Require(written.has_value());
    return lowering.context.polls.copied(memory, bytes.size());
}

/// Reads @p out from @p address, then counts it for the polls. Precondition (checked): as writeBlock()'s.
/// @return Nothing, or the trap of the poll.
[[nodiscard]] ISOLINE_ALWAYS_INLINE inline std::expected<void, Trap> readBlock(Lifting& lifting,
                                                                               uint32_t address,
                                                                               std::span<std::byte> out)
{
    auto& memory = *lifting.context().memory;
    auto const read = memory.read(address, out);
    Require(read.has_value());
    return lifting.context().polls.copied(memory, out.size());
}

/// Reads @p out from @p address, aligned but not checked in range, then counts it for the polls: the read
/// checks the range as checkRange() does, with its trap.
/// @return Nothing, or the trap of the read (OutOfBounds) or the poll.
[[nodiscard]] ISOLINE_ALWAYS_INLINE inline std::expected<void, Trap> readUnchecked(Lifting& lifting,
                                                                                   uint32_t address,
                                                                                   std::span<std::byte> out)
{
    auto& memory = *lifting.context().memory;
    if (auto read = memory.read(address, out); !read)
        return read;
    return lifting.context().polls.copied(memory, out.size());
}

/// Stores @p text, UTF-8 that isStringValue() checked, in the lowering side's encoding (store_string).
/// @return Its block's address and its tagged code units there; or the trap of a `realloc`, a write or a
///         poll.
[[nodiscard]] inline std::expected<std::pair<uint32_t, uint32_t>, Trap> storeText(Lowering& lowering,
                                                                                  std::string_view text)
{
    auto const bytes = std::as_bytes(std::span { text });
    // UTF-8 into UTF-8 within one poll granule, the common case, inline: store_string_copy's one block of
    // the bytes, aligned to 1, written whole and counted for the polls, as storeValidString() copies it.
    if (lowering.context.encoding == canonical::StringEncoding::Utf8
        && bytes.size() <= isoline::api::BulkPollBytes)
    {
        auto const size = static_cast<uint32_t>(bytes.size());
        auto const block = canonical::reallocate(*lowering.context.memory, 0, 0, 1, size);
        if (!block)
            return std::unexpected { block.error() };
        return writeBlock(lowering, narrowed(*block), bytes).transform([&] {
            return std::pair { narrowed(*block), size };
        });
    }
    return canonical::storeValidString(
               lowering.context,
               canonical::StringValue { .bytes = bytes,
                                        .encoding = canonical::StringEncoding::Utf8,
                                        .taggedCodeUnits = static_cast<uint32_t>(bytes.size()) })
        .transform([](std::pair<uint64_t, uint64_t> stored) {
            return std::pair { narrowed(stored.first), narrowed(stored.second) };
        });
}

/// Lifts the string at @p address of @p taggedCodeUnits (load_string), checked before anything is allocated
/// for it, charged, copied once and validated; a string in UTF-16 or Latin-1 is then transcoded to UTF-8.
/// @return Its text; or the trap of a check, the budget, a read or a poll, or InvalidEncoding.
[[nodiscard]] ISOLINE_HOT inline std::expected<std::string, Trap> loadText(Lifting& lifting,
                                                                           uint32_t address,
                                                                           uint32_t taggedCodeUnits)
{
    auto& context = lifting.context();
    auto const length = canonical::checkString(context, address, taggedCodeUnits);
    if (!length)
        return std::unexpected { length.error() };
    if (auto charged = lifting.charge(*length); !charged)
        return std::unexpected { std::move(charged.error()) };
    auto text = std::string {};
    text.resize_and_overwrite(static_cast<std::size_t>(*length),
                              [](char*, std::size_t size) { return size; });
    auto const bytes = std::as_writable_bytes(std::span { text });
    if (auto copied = canonical::copyString(context, address, taggedCodeUnits, bytes); !copied)
        return std::unexpected { std::move(copied.error()) };
    if (context.encoding == canonical::StringEncoding::Utf8)
        return text;
    // The UTF-8 is charged before it is allocated, at the most its code units make (utf8ByteBound()), then at
    // the capacity the one reservation got; converted a granule at a time, polling, into that one buffer.
    // copyString() validated the text: its UTF-8 cannot fail.
    auto const simple = canonical::simpleEncodingOf(context.encoding, taggedCodeUnits);
    auto const most = canonical::utf8ByteBound(simple, *length);
    if (auto charged = lifting.charge(most); !charged)
        return std::unexpected { std::move(charged.error()) };
    auto utf8 = std::string {};
    utf8.reserve(static_cast<std::size_t>(most));
    if (auto charged = lifting.charge(utf8.capacity() - most); !charged)
        return std::unexpected { std::move(charged.error()) };
    auto const value = canonical::StringValue { .bytes = bytes,
                                                .encoding = context.encoding,
                                                .taggedCodeUnits = taggedCodeUnits };
    if (auto converted = canonical::appendValidUtf8(value, utf8, context.polls, *context.memory); !converted)
        return std::unexpected { std::move(converted.error()) };
    text = {};
    lifting.release(*length);
    return utf8;
}

} // namespace isoline::component::api::typed::detail
