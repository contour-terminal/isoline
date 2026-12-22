// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/Aggregates.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/StoredValues.hpp>

namespace isoline::api
{

namespace
{
    using garbagecollection::StorageKind;

    /// Whether @p field names a concrete heap, which only a module's own types may name.
    [[nodiscard]] bool namesConcreteHeap(FieldType const& field) noexcept
    {
        auto const& value = field.storage.value;
        return field.storage.packed == PackedType::None && value.kind == ValueKind::Ref
               && value.heap.kind == binary::AbstractHeapType::Concrete;
    }

    /// The refusal of a host's allocation that trapped: the GC heap's limit, or, from a host function, a poll
    /// that stopped the allocation (an interrupt, a spent step budget), which leaves nothing allocated
    /// either.
    [[nodiscard]] RefError allocationRefusal(Trap const& /*trap*/) noexcept
    {
        return RefError::LimitExceeded;
    }

    /// The value a field stored as @p storage holds until a host's value is written into it: @p value
    /// itself, unless it is an object's handle, which is resolved only once the allocation is done (D9),
    /// and holds a null meanwhile.
    [[nodiscard]] Value placeholderFor(Value const& value) noexcept
    {
        return runtime::holdsObject(value) ? Value { Ref {} } : value;
    }
    /// Why a store of @p engine defines no struct or array type: InvalidType{ObjectsUnrooted} where the
    /// engine runs no GC (engines::runsObjects()), whose frames would hold the store's objects unrooted.
    /// @param engine The store's engine; one with a row (its Engine's constructor checked).
    /// @return The refusal; none where the store defines them.
    [[nodiscard]] std::optional<DefineError> objectTypeRefusal(runtime::ExecutionEngine engine) noexcept
    {
        if (engines::runsObjects(*engines::rowOf(engine)))
            return std::nullopt;
        // uncovered-begin(no-engine-without-gc)
        return DefineError { InvalidType { .reason = InvalidTypeReason::ObjectsUnrooted } };
        // uncovered-end(no-engine-without-gc)
    }
} // namespace

std::expected<StructTypeHandle, DefineError> Store::defineStructType(StructType const& type)
{
    completePausedCollection();
    if (auto const refused = objectTypeRefusal(_identity.engine))
        return std::unexpected { *refused }; // uncovered(no-engine-without-gc)
    if (std::ranges::any_of(type.fields, namesConcreteHeap))
        return std::unexpected { DefineError {
            InvalidType { .reason = InvalidTypeReason::ConcreteTypeIndex } } };
    auto const group = std::vector { SubType { .composite = type } };
    return _runtime.internRecursionGroup(group)
        .transform([&](runtime::TypeId id) { return StructTypeHandle { handleLink(), id }; })
        .transform_error([](LimitExceeded const& exceeded) { return DefineError { exceeded }; });
}

std::expected<ArrayTypeHandle, DefineError> Store::defineArrayType(ArrayType const& type)
{
    completePausedCollection();
    if (auto const refused = objectTypeRefusal(_identity.engine))
        return std::unexpected { *refused }; // uncovered(no-engine-without-gc)
    if (namesConcreteHeap(type.element))
        return std::unexpected { DefineError {
            InvalidType { .reason = InvalidTypeReason::ConcreteTypeIndex } } };
    auto const group = std::vector { SubType { .composite = type } };
    return _runtime.internRecursionGroup(group)
        .transform([&](runtime::TypeId id) { return ArrayTypeHandle { handleLink(), id }; })
        .transform_error([](LimitExceeded const& exceeded) { return DefineError { exceeded }; });
}

std::expected<OwnedRoot, RefError> Store::own(Ref const& reference) noexcept
{
    completePausedCollection();
    if (!runtime::isObjectReference(reference))
        return std::unexpected { RefError::NotAnObject };
    auto& roots = _runtime.hostRoots();
    return roots.resolve(reference)
        .and_then([&](Ref const& object) { return roots.owned(object); })
        .transform([&](Ref const& handle) { return OwnedRoot { *this, handle }; });
}

std::expected<Ref, RefError> Store::newStruct(StructTypeHandle const& type,
                                              std::span<Value const> fields) noexcept
{
    _runtime.requireUnobserved();
    completePausedCollection();
    if (!type.isOf(*_id))
        return std::unexpected { RefError::WrongStore };
    auto const& structType = std::get<StructType>(_runtime.subType(type.id()).composite);
    if (fields.size() != structType.fields.size())
        return std::unexpected { RefError::TypeMismatch };
    // Every value is checked first, so that a refusal allocates nothing; a handle's offset is not kept.
    auto pending = std::vector<Value> {};
    pending.reserve(fields.size());
    for (auto const [index, field]: core::views::enumerate(structType.fields))
    {
        auto const checked = storable(fields[index], binary::unpackedType(field.storage));
        if (!checked)
            return std::unexpected { checked.error() };
        pending.push_back(placeholderFor(*checked));
    }
    // Allocated first, its objects' fields nulls: the allocation may collect, which moves the objects the
    // handles name, so each is resolved only past it (D9).
    auto const made = _runtime.allocateStruct(type.id(), pending);
    if (!made)
        return std::unexpected { allocationRefusal(made.error()) };
    auto* const object = _runtime.objectAt(made->address);
    auto const& layout = _runtime.objectLayouts().layoutOf(type.id());
    for (auto const [index, field]: core::views::enumerate(fields))
    {
        if (!runtime::holdsObject(field))
            continue;
        auto const resolved = _runtime.hostRoots().resolve(std::get<Ref>(field));
        ISOLINE_INVARIANT(resolved.has_value()); // checked above, and no scope ended since
        runtime::writeStored(object + layout.fieldOffsets[index], StorageKind::Ref, *resolved);
    }
    return _runtime.hostRoots().scoped(*made, _runtime.innermostRootScope());
}

std::expected<Ref, RefError> Store::newArray(ArrayTypeHandle const& type,
                                             uint32_t length,
                                             Value const& init) noexcept
{
    _runtime.requireUnobserved();
    completePausedCollection();
    if (!type.isOf(*_id))
        return std::unexpected { RefError::WrongStore };
    auto const& element = std::get<ArrayType>(_runtime.subType(type.id()).composite).element;
    if (auto const checked = storable(init, binary::unpackedType(element.storage)); !checked)
        return std::unexpected { checked.error() };
    // Allocated first, each element its default: the allocation may collect, which moves the object init's
    // handle names, so it is resolved only past it (D9).
    auto const made = _runtime.allocateArray(type.id(), length, runtime::ArrayInit {}, {});
    if (!made)
        return std::unexpected { allocationRefusal(made.error()) };
    auto const value = storable(init, binary::unpackedType(element.storage));
    ISOLINE_INVARIANT(value.has_value()); // checked above, and no scope ended since
    auto* const object = _runtime.objectAt(made->address);
    auto const& layout = _runtime.objectLayouts().layoutOf(type.id());
    auto const kind = garbagecollection::storageKindOf(element.storage);
    for (auto const index: std::views::iota(uint32_t { 0 }, length))
        runtime::writeStored(
            object + layout.fixedBytes + (uint64_t { index } * layout.elementBytes), kind, *value);
    return _runtime.hostRoots().scoped(*made, _runtime.innermostRootScope());
}

std::expected<Value, RefError> Store::structGet(Ref const& object, uint32_t field) noexcept
{
    auto const reference = objectOf(object, RefKind::Struct);
    if (!reference)
        return std::unexpected { reference.error() };
    auto const type = _runtime.objectTypeAt(reference->address);
    ISOLINE_INVARIANT(type.has_value());
    auto const& fields = std::get<StructType>(_runtime.subType(*type).composite).fields;
    if (field >= fields.size())
        return std::unexpected { RefError::FieldIndex };
    auto const offset = _runtime.objectLayouts().layoutOf(*type).fieldOffsets[field];
    auto value = runtime::readStored(_runtime.objectAt(reference->address) + offset,
                                     garbagecollection::storageKindOf(fields[field].storage),
                                     binary::Extension::Zero);
    return toHandles(std::span { &value, 1 }).transform([&] { return value; });
}

std::expected<void, RefError> Store::structSet(Ref const& object, uint32_t field, Value const& value) noexcept
{
    _runtime.requireUnobserved();
    auto const reference = objectOf(object, RefKind::Struct);
    if (!reference)
        return std::unexpected { reference.error() };
    auto const type = _runtime.objectTypeAt(reference->address);
    ISOLINE_INVARIANT(type.has_value());
    auto const& fields = std::get<StructType>(_runtime.subType(*type).composite).fields;
    if (field >= fields.size())
        return std::unexpected { RefError::FieldIndex };
    auto const& declared = fields[field];
    if (declared.mutability != Mutability::Var)
        return std::unexpected { RefError::Immutable };
    auto const stored = storable(value, binary::unpackedType(declared.storage));
    if (!stored)
        return std::unexpected { stored.error() };
    auto const offset = _runtime.objectLayouts().layoutOf(*type).fieldOffsets[field];
    auto const kind = garbagecollection::storageKindOf(declared.storage);
    runtime::writeStored(_runtime.objectAt(reference->address) + offset, kind, *stored);
    if (kind == StorageKind::Ref)
        _runtime.recordReferenceStore(reference->address, offset);
    return {};
}

std::expected<uint32_t, RefError> Store::arrayLength(Ref const& array) noexcept
{
    return objectOf(array, RefKind::Array).transform([&](Ref const& reference) {
        auto length = uint32_t { 0 };
        std::memcpy(&length,
                    _runtime.objectAt(reference.address) + garbagecollection::ArrayLengthOffset,
                    sizeof(length));
        return length;
    });
}

std::expected<Value, RefError> Store::arrayGet(Ref const& array, uint32_t index) noexcept
{
    auto const length = arrayLength(array);
    if (!length)
        return std::unexpected { length.error() };
    if (index >= *length)
        return std::unexpected { RefError::OutOfBounds };
    auto const reference = objectOf(array, RefKind::Array);
    ISOLINE_INVARIANT(reference.has_value());
    auto const type = _runtime.objectTypeAt(reference->address);
    ISOLINE_INVARIANT(type.has_value());
    auto const& element = std::get<ArrayType>(_runtime.subType(*type).composite).element;
    auto const& layout = _runtime.objectLayouts().layoutOf(*type);
    auto value = runtime::readStored(_runtime.objectAt(reference->address) + layout.fixedBytes
                                         + (uint64_t { index } * layout.elementBytes),
                                     garbagecollection::storageKindOf(element.storage),
                                     binary::Extension::Zero);
    return toHandles(std::span { &value, 1 }).transform([&] { return value; });
}

std::expected<void, RefError> Store::arraySet(Ref const& array, uint32_t index, Value const& value) noexcept
{
    _runtime.requireUnobserved();
    auto const length = arrayLength(array);
    if (!length)
        return std::unexpected { length.error() };
    if (index >= *length)
        return std::unexpected { RefError::OutOfBounds };
    auto const reference = objectOf(array, RefKind::Array);
    ISOLINE_INVARIANT(reference.has_value());
    auto const type = _runtime.objectTypeAt(reference->address);
    ISOLINE_INVARIANT(type.has_value());
    auto const& element = std::get<ArrayType>(_runtime.subType(*type).composite).element;
    if (element.mutability != Mutability::Var)
        return std::unexpected { RefError::Immutable };
    auto const stored = storable(value, binary::unpackedType(element.storage));
    if (!stored)
        return std::unexpected { stored.error() };
    auto const& layout = _runtime.objectLayouts().layoutOf(*type);
    auto const offset = static_cast<uint32_t>(layout.fixedBytes + (uint64_t { index } * layout.elementBytes));
    auto const kind = garbagecollection::storageKindOf(element.storage);
    runtime::writeStored(_runtime.objectAt(reference->address) + offset, kind, *stored);
    if (kind == StorageKind::Ref)
        _runtime.recordReferenceStore(reference->address, offset);
    return {};
}

std::expected<bool, RefError> Store::matches(Ref const& reference, ValueType const& type) noexcept
{
    completePausedCollection();
    return _runtime.hostRoots().resolve(reference).transform(
        [&](Ref const& resolved) { return checkValue(Value { resolved }, type).has_value(); });
}

std::expected<bool, RefError> Store::sameReference(Ref const& first, Ref const& second) noexcept
{
    completePausedCollection();
    auto const& roots = _runtime.hostRoots();
    return roots.resolve(first).and_then([&](Ref const& one) {
        return roots.resolve(second).transform(
            [&](Ref const& other) { return runtime::referencesEqual(one, other); });
    });
}

} // namespace isoline::api
