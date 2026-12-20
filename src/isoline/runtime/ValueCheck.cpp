// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/ValueCheck.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::runtime
{

namespace
{
    using binary::AbstractHeapType;

    /// The hierarchy a value's heap belongs to, which the value may name arbitrarily: nullopt for
    /// bot, which belongs to none, for a heap no AbstractHeapType names, and for a concrete type the
    /// store does not hold; a concrete type's by its composite kind.
    /// @param store The store.
    /// @param heap The heap a value claims.
    /// @return The top of its hierarchy, or nullopt.
    [[nodiscard]] std::optional<AbstractHeapType> familyOf(Store const& store, binary::HeapType heap) noexcept
    {
        if (heap.kind == AbstractHeapType::Bot
            || static_cast<std::size_t>(heap.kind) >= validate::HeapTable.size()
            || (heap.kind == AbstractHeapType::Concrete && heap.typeIndex >= store.typeCount()))
            return std::nullopt;
        return validate::topOf(heap, StoreTypeContext { store });
    }

    /// The largest payload an i31 holds.
    constexpr auto MaxI31Payload = (uint32_t { 1 } << 31) - 1;

    /// Whether the heap of @p store holds an object of @p row's composite kind at @p address.
    /// @param store The store.
    /// @param row The reference kind's row, a struct's or an array's.
    /// @param address The address.
    /// @return Whether it does.
    [[nodiscard]] bool isObjectOf(Store const& store, ReferenceRow const& row, uint32_t address) noexcept
    {
        auto const type = store.objectTypeAt(address);
        return type && binary::compositeKindOf(store.subType(*type).composite) == row.composite;
    }

    /// Whether the referent @p row names at @p address exists in @p store. Precondition: @p row is not a
    /// null's, which checkReference() settles before it asks.
    /// @param store The store.
    /// @param row The reference kind's row.
    /// @param address The address.
    /// @return Whether the store holds it: a host object always does, an i31 when its payload fits 31 bits,
    ///         a struct or an array when the heap holds an object of that composite kind there.
    [[nodiscard]] bool exists(Store const& store, ReferenceRow const& row, uint32_t address) noexcept
    {
        switch (row.referent)
        {
            case Referent::Host: return true;
            case Referent::Function: return address < store.functionCount();
            case Referent::Exception: return store.isLiveException(address);
            case Referent::Unboxed: return address <= MaxI31Payload;
            case Referent::Nothing: return false; // uncovered(exists-of-null)
            case Referent::Object: break;
        }
        return isObjectOf(store, row, address);
    }

    /// The defined type of the referent @p row names at @p address: a function's, or the one an object's
    /// header names. Precondition: the referent exists (exists()).
    /// @param store The store.
    /// @param row The reference kind's row.
    /// @param address The address.
    /// @return Its TypeId; nullopt for a referent of no defined type (a host object, an i31, an exception).
    [[nodiscard]] std::optional<TypeId> definedTypeOf(Store const& store,
                                                      ReferenceRow const& row,
                                                      uint32_t address) noexcept
    {
        if (row.referent == Referent::Function)
            return store.function(address).typeId;
        if (row.referent == Referent::Object)
            return store.objectTypeAt(address);
        return std::nullopt;
    }

    /// Whether the defined type of @p reference's referent is a subtype of @p type's concrete heap.
    /// @param store The store.
    /// @param row The reference kind's row.
    /// @param reference The reference, its referent existing.
    /// @param type A reference type to a concrete heap, in store form.
    /// @return Whether it is.
    [[nodiscard]] bool isOfDefinedType(Store const& store,
                                       ReferenceRow const& row,
                                       Ref const& reference,
                                       binary::ValueType const& type) noexcept
    {
        auto const defined = definedTypeOf(store, row, reference.address);
        return defined && store.isTypeSubtype(*defined, type.heap.typeIndex);
    }

    /// Whether ViewTable lists @p reference's kind viewed by its heap's kind.
    /// @param reference A non-null reference.
    /// @return Whether its view is legal.
    [[nodiscard]] bool isLegalView(Ref const& reference) noexcept
    {
        return std::ranges::any_of(ViewTable, [&](ViewRow const& row) {
            return row.kind == reference.kind && row.view == reference.heap.kind;
        });
    }

    /// Whether @p reference, whose referent exists and whose view is @p type's top, is of @p type's heap.
    /// @param store The store.
    /// @param row The reference kind's row.
    /// @param reference The reference.
    /// @param type A reference type, in store form.
    /// @return Whether the heap accepts it (RankTable, CastTable).
    [[nodiscard]] bool isAccepted(Store const& store,
                                  ReferenceRow const& row,
                                  Ref const& reference,
                                  binary::ValueType const& type) noexcept
    {
        switch (RankTable[static_cast<std::size_t>(validate::heapRow(type.heap.kind).rank)].acceptance)
        {
            case Acceptance::None: return false;
            case Acceptance::All: return true;
            case Acceptance::ByCast:
                return std::ranges::any_of(CastTable, [&](CastRow const& cast) {
                    return cast.heap == type.heap.kind && cast.kind == reference.kind;
                });
            case Acceptance::ByDefinedType: break;
        }
        return isOfDefinedType(store, row, reference, type);
    }

    /// Why @p reference is not of @p type in @p store, if it is not. A non-null reference is checked in the
    /// hierarchy its view names (D2), never by its referent alone: an externalized struct is an externref.
    /// @param store The store.
    /// @param reference The reference.
    /// @param type A reference type, in store form.
    /// @return Nothing, or the mismatch's kind.
    [[nodiscard]] std::expected<void, MismatchKind> checkReference(Store const& store,
                                                                   Ref const& reference,
                                                                   binary::ValueType const& type) noexcept
    {
        if (static_cast<std::size_t>(reference.kind) >= ReferenceTable.size())
            return std::unexpected { MismatchKind::Kind };
        auto const& row = ReferenceTable[static_cast<std::size_t>(reference.kind)];
        auto const typeTop = validate::topOf(type.heap, StoreTypeContext { store });
        if (row.referent == Referent::Nothing)
        {
            if (type.nullable == binary::Nullable::No)
                return std::unexpected { MismatchKind::NotNullable };
            if (familyOf(store, reference.heap) != typeTop)
                return std::unexpected { MismatchKind::Heap };
            return {};
        }
        if (!isLegalView(reference) || reference.heap.kind != typeTop)
            return std::unexpected { MismatchKind::Heap };
        if (!exists(store, row, reference.address))
            return std::unexpected { MismatchKind::ForeignReference };
        if (!isAccepted(store, row, reference, type))
            return std::unexpected { MismatchKind::Heap };
        return {};
    }

    /// Why @p value is not of @p type in @p store, if it is not.
    /// @param store The store.
    /// @param value The value.
    /// @param type Its type, in store form.
    /// @return Nothing, or the mismatch's kind.
    [[nodiscard]] std::expected<void, MismatchKind> checkValue(Store const& store,
                                                               Value const& value,
                                                               binary::ValueType const& type) noexcept
    {
        if (kindOf(value) != type.kind)
            return std::unexpected { MismatchKind::Kind };
        if (auto const* reference = std::get_if<Ref>(&value))
            return checkReference(store, *reference, type);
        return {};
    }

} // namespace

bool isReferenceOf(Store const& store, Ref const& reference, binary::ValueType const& type) noexcept
{
    return checkReference(store, reference, type).has_value();
}

std::expected<void, ValueMismatch> checkValues(Store const& store,
                                               std::span<Value const> values,
                                               std::span<binary::ValueType const> types) noexcept
{
    if (values.size() != types.size())
        return std::unexpected { ValueMismatch {
            .kind = MismatchKind::Count,
            .index = static_cast<uint32_t>(std::min(values.size(), types.size())) } };
    for (auto const index: std::views::iota(std::size_t { 0 }, values.size()))
        if (auto const checked = checkValue(store, values[index], types[index]); !checked)
            return std::unexpected { ValueMismatch { .kind = checked.error(),
                                                     .index = static_cast<uint32_t>(index) } };
    return {};
}

} // namespace isoline::runtime
