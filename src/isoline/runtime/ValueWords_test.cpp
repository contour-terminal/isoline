// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <utility>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/validate/Subtyping.hpp>

using isoline::binary::AbstractHeapType;
using isoline::binary::HeapType;
using isoline::runtime::AbstractHeapsOnly;
using isoline::runtime::bottomOf;
using isoline::runtime::decodeValue;
using isoline::runtime::encodeValue;
using isoline::runtime::isStoredForm;
using isoline::runtime::normalizedNull;
using isoline::runtime::RawValue;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Value;

namespace
{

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
    // A null of any abstract heap encodes as its hierarchy's bottom (validate::HeapTable's bottom column),
    // with type index 0 and address 0, and those words decode as that bottom's null: encodeWords()
    // normalizes, decodeWords() only reads the stored form back. A concrete null is normalized where it
    // enters, with its composite kind (ValueWords.concreteNullTakesItsCompositeKindsBottom).
    for (auto const& row: isoline::validate::HeapTable)
        for (auto const typeIndex: TypeIndices)
        {
            if (row.kind == AbstractHeapType::Concrete)
                continue;
            auto const heap = HeapType { .kind = row.kind, .typeIndex = typeIndex };
            CAPTURE(std::to_underlying(row.kind), typeIndex);
            CHECK(bottomOf(heap, AbstractHeapsOnly {}) == HeapType { .kind = row.bottom, .typeIndex = 0 });
            auto const typed = Ref { .kind = RefKind::Null, .heap = heap, .address = 0 };
            auto const raw = encodeValue(typed);
            CHECK(raw == RawValue { .words = { nullTag({ .kind = row.bottom }), 0 } });
            CHECK(decodeValue(raw, isoline::binary::FuncRef) == Value { nullOf(row.bottom) });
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
    CHECK(bottomOf(unknown, AbstractHeapsOnly {}) == unknown);
}

TEST_CASE("ValueWords.concreteNullTakesItsCompositeKindsBottom")
{
    // A concrete type's null is its composite kind's: nofunc below a function type, none below a struct or
    // an array type, whatever its type index; it is never stored naming the type.
    using isoline::binary::CompositeKind;
    auto const expected = std::to_array<std::pair<CompositeKind, AbstractHeapType>>({
        { CompositeKind::Func, AbstractHeapType::NoFunc },
        { CompositeKind::Struct, AbstractHeapType::None },
        { CompositeKind::Array, AbstractHeapType::None },
    });
    for (auto const& [composite, bottom]: expected)
        for (auto const typeIndex: TypeIndices)
        {
            CAPTURE(std::to_underlying(composite), typeIndex);
            auto const kinds = [composite](uint32_t) noexcept {
                return composite;
            };
            auto const heap = HeapType { .kind = AbstractHeapType::Concrete, .typeIndex = typeIndex };
            CHECK(bottomOf(heap, kinds) == HeapType { .kind = bottom, .typeIndex = 0 });
            auto const typed = Ref { .kind = RefKind::Null, .heap = heap, .address = 0 };
            CHECK_FALSE(isStoredForm(typed));
            CHECK(normalizedNull(typed, kinds) == nullOf(bottom));
            CHECK(isStoredForm(normalizedNull(typed, kinds)));
        }
}

// The contract test below ends the process at a failed precondition, so it is hidden from the unit run:
// tests/CMakeLists.txt runs it in a process of its own and expects the precondition's text.

TEST_CASE("Contract.ValueWords.decodeRefusesATypedNull", "[.contract]")
{
    // The canary of the stored form: a null cell that names a type, not its hierarchy's bottom, was stored
    // past encodeWords(), and decoding refuses it instead of repairing it.
    isoline::runtime::testing::endAtContractViolation();
    auto const raw = RawValue { .words = { nullTag({ .kind = AbstractHeapType::Func }), 0 } };
    std::ignore = decodeValue(raw, isoline::binary::FuncRef);
    FAIL("SURVIVED: a null cell of heap func was decoded");
}
