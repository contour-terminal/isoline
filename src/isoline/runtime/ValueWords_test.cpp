// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>

using isoline::binary::AbstractHeapType;
using isoline::binary::HeapType;
using isoline::binary::LastAbstractHeapType;
using isoline::runtime::bottomOf;
using isoline::runtime::decodeValue;
using isoline::runtime::encodeValue;
using isoline::runtime::RawValue;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Value;

namespace
{

/// An abstract heap and the bottom of its hierarchy, spelled out apart from HeapBottomTable.
struct ExpectedBottom
{
    AbstractHeapType heap;   ///< The heap a null may name.
    AbstractHeapType bottom; ///< The heap it is stored as.
};

/// Every AbstractHeapType, in enumerator order, and its hierarchy's bottom.
constexpr auto ExpectedBottoms = std::to_array<ExpectedBottom>({
    { .heap = AbstractHeapType::Func, .bottom = AbstractHeapType::NoFunc },
    { .heap = AbstractHeapType::Extern, .bottom = AbstractHeapType::NoExtern },
    { .heap = AbstractHeapType::Exn, .bottom = AbstractHeapType::NoExn },
    { .heap = AbstractHeapType::NoFunc, .bottom = AbstractHeapType::NoFunc },
    { .heap = AbstractHeapType::NoExtern, .bottom = AbstractHeapType::NoExtern },
    { .heap = AbstractHeapType::NoExn, .bottom = AbstractHeapType::NoExn },
    { .heap = AbstractHeapType::Bot, .bottom = AbstractHeapType::Bot },
    { .heap = AbstractHeapType::Concrete, .bottom = AbstractHeapType::NoFunc },
});

static_assert(ExpectedBottoms.size() == std::to_underlying(LastAbstractHeapType) + 1U,
              "ExpectedBottoms names every AbstractHeapType");

/// The type indices a null's tag word may carry: none, a small one, and the largest.
constexpr auto TypeIndices = std::to_array<uint32_t>({ 0, 3, 0xFFFF'FFFF });

/// The tag word of a null whose heap is @p heap.
[[nodiscard]] constexpr uint64_t nullTag(HeapType heap) noexcept
{
    return uint64_t { std::to_underlying(RefKind::Null) } | (uint64_t { std::to_underlying(heap.kind) } << 8U)
           | (uint64_t { heap.typeIndex } << 32U);
}

/// The null stored as @p bottom, with type index 0.
[[nodiscard]] constexpr Ref nullOf(AbstractHeapType bottom) noexcept
{
    return Ref { .kind = RefKind::Null, .heap = { .kind = bottom, .typeIndex = 0 }, .address = 0 };
}

} // namespace

TEST_CASE("ValueWords.nullDecodesAsTheBottom")
{
    for (auto const& expected: ExpectedBottoms)
        for (auto const typeIndex: TypeIndices)
        {
            auto const heap = HeapType { .kind = expected.heap, .typeIndex = typeIndex };
            CAPTURE(std::to_underlying(expected.heap), typeIndex);
            CHECK(bottomOf(heap) == HeapType { .kind = expected.bottom, .typeIndex = 0 });
            // A null cell of any heap, whatever its address word holds, decodes as the bottom.
            auto const raw = RawValue { .words = { nullTag(heap), 0x1234 } };
            CHECK(decodeValue(raw, isoline::binary::FuncRef) == Value { nullOf(expected.bottom) });
            // A null of any heap encodes as the bottom's words.
            auto const typed = Ref { .kind = RefKind::Null, .heap = heap, .address = 0 };
            CHECK(encodeValue(typed) == RawValue { .words = { nullTag({ .kind = expected.bottom }), 0 } });
        }
}

TEST_CASE("ValueWords.storedReferencesRoundTripExactly")
{
    // Every reference as an engine stores it, a null as its bottom, comes back bit for bit.
    auto const references = std::to_array<Ref>({
        nullOf(AbstractHeapType::NoFunc),
        nullOf(AbstractHeapType::NoExtern),
        nullOf(AbstractHeapType::NoExn),
        Ref { .kind = RefKind::Func, .heap = { .kind = AbstractHeapType::Func }, .address = 7 },
        Ref { .kind = RefKind::Extern, .heap = { .kind = AbstractHeapType::Extern }, .address = 0xFFFF'FFFF },
        Ref { .kind = RefKind::Exn, .heap = { .kind = AbstractHeapType::Exn }, .address = 1 },
    });
    for (auto const& reference: references)
    {
        CAPTURE(std::to_underlying(reference.kind), std::to_underlying(reference.heap.kind));
        auto const raw = encodeValue(reference);
        CHECK(decodeValue(raw, isoline::binary::FuncRef) == Value { reference });
        CHECK(encodeValue(decodeValue(raw, isoline::binary::FuncRef)) == raw);
    }
}

TEST_CASE("ValueWords.unknownHeapIsKeptForTheCheck")
{
    // A heap no enumerator names is given back as it is, for checkValues() to refuse.
    auto const unknown = HeapType { .kind = static_cast<AbstractHeapType>(0xFF), .typeIndex = 5 };
    CHECK(bottomOf(unknown) == unknown);
}
