// SPDX-License-Identifier: Apache-2.0
#include <isoline/interpreter/SlotCodec.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <variant>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>

namespace isoline::interpreter
{

void storeValue(runtime::Value const& value, std::span<Slot> slots) noexcept
{
    auto const width = slotWidth(slotClassOf(binary::ValueType { .kind = runtime::kindOf(value) }));
    ISOLINE_PRECONDITION(slots.size() == width);
    auto words = std::array<uint64_t, 2> {};
    runtime::encodeWords(value, words);
    std::ranges::copy(std::span { words }.first(width), slots.begin());
}

runtime::Value loadValue(binary::ValueType const& type, std::span<Slot const> slots) noexcept
{
    auto const width = slotWidth(slotClassOf(type));
    ISOLINE_PRECONDITION(slots.size() == width);
    // A scalar's one slot is its first word; the second word of a scalar is 0.
    auto words = std::array<uint64_t, 2> {};
    std::ranges::copy(slots, words.begin());
    return runtime::decodeWords(type, words);
}

runtime::Ref loadReference(std::span<Slot const, 2> slots) noexcept
{
    return std::get<runtime::Ref>(
        runtime::decodeWords(binary::ValueType { .kind = binary::ValueKind::Ref }, slots));
}

void storeReference(runtime::Ref const& reference, std::span<Slot, 2> slots) noexcept
{
    runtime::encodeWords(reference, slots);
}

std::array<Slot, 2> nullSlots(binary::HeapType heap) noexcept
{
    // The null's fields as runtime::nullReference() makes them, composed in registers: a Ref built whole and
    // then read back goes through the stack, and makes the function save a frame on every call.
    return { runtime::referenceTagWord(runtime::Ref {
                 .kind = runtime::RefKind::Null, .heap = runtime::bottomOf(heap), .address = 0 }),
             0 };
}

} // namespace isoline::interpreter
