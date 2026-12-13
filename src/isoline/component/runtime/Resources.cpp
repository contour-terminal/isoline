// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Resources.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Streams.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::TrapCode;
using canonical::trapOf;

namespace
{

    /// How a trap names a resource type by its implementor, by ResourceImplementor alternative: the
    /// component-model suite's words for a guest's.
    constexpr auto ImplementorWords = std::to_array<std::string_view>({
        "guest-defined resource",
        "host-defined resource",
    });

    static_assert(ImplementorWords.size() == std::variant_size_v<ResourceImplementor>);

} // namespace

std::expected<ResourceTypeIndex, Trap> ResourceTypeTable::create(ResourceImplementor implementor)
{
    if (_types.size() >= _cap)
        return std::unexpected { trapOf(TrapCode::ResourceTypes, _cap) };
    _types.push_back(std::move(implementor));
    return ResourceTypeIndex { static_cast<uint32_t>(_types.size()) };
}

ResourceImplementor const& ResourceTypeTable::operator[](ResourceTypeIndex type) const noexcept
{
    ISOLINE_PRECONDITION(contains(type));
    return _types[type.value - 1];
}

uint32_t InstanceTables::add()
{
    return add(CanBlock::No, ThreadUse::None);
}

uint32_t InstanceTables::add(CanBlock canBlock, ThreadUse threadUse)
{
    _instances.emplace_back(
        static_cast<uint32_t>(_instances.size()), *_budget, _maxIndex, _maxThreads, canBlock, threadUse);
    return static_cast<uint32_t>(_instances.size() - 1);
}

ComponentInstanceState& InstanceTables::operator[](uint32_t instance) noexcept
{
    ISOLINE_PRECONDITION(instance < _instances.size());
    return _instances[instance];
}

ResourceTypeIndex ResourceBindings::operator[](types::ResourceTypeId resource) const noexcept
{
    auto const found = _types.find(resource);
    ISOLINE_PRECONDITION(found != _types.end());
    return found->second;
}

void ResourceBindings::bindElementType(types::TypeId type, ElementTypeId id)
{
    auto const bound = _elementTypes.emplace(type, id);
    Require(bound.second);
}

ElementTypeId ResourceBindings::elementTypeOf(types::TypeId type) const noexcept
{
    auto const found = _elementTypes.find(type);
    ISOLINE_PRECONDITION(found != _elementTypes.end());
    return found->second;
}

ResourceStore::~ResourceStore()
{
    destroyHostResources();
}

void ResourceStore::destroyHostResources() noexcept
{
    ISOLINE_PRECONDITION(_tasks.size() == 0);
    for (auto const instance: std::views::iota(std::size_t { 0 }, _instances.size()))
    {
        _instances[static_cast<uint32_t>(instance)].handles.forEachSlot([&](uint32_t, HandleEntry& entry) {
            auto* const handle = std::get_if<ResourceHandle>(&entry);
            if (handle == nullptr || handle->ownership != Ownership::Own)
                return;
            auto const* const host = std::get_if<HostImplementor>(&_types[handle->type]);
            if (host == nullptr)
                return;
            auto const rep = handle->rep;
            // The slot is freed in place (no free-list entry: the table is being torn down), so a
            // second teardown finds nothing.
            entry = FreeSlot {};
            if (host->destructor)
                host->destructor->destroy(hostRepresentation(rep));
        });
    }
    auto orphans = std::exchange(_orphans, {});
    for (auto const& orphan: orphans)
        if (auto const* const host = std::get_if<HostImplementor>(&_types[orphan.type]);
            host && host->destructor)
            host->destructor->destroy(hostRepresentation(orphan.rep));
}

void ResourceStore::releaseHandles() noexcept
{
    // First the lends: a handle freed with its host resource takes its count with it.
    for (auto const instance: std::views::iota(std::size_t { 0 }, _instances.size()))
        _instances[static_cast<uint32_t>(instance)].handles.endLends();
    destroyHostResources();
    for (auto const instance: std::views::iota(std::size_t { 0 }, _instances.size()))
        _instances[static_cast<uint32_t>(instance)].handles.clear();
}

void ResourceStore::adoptOrphans(std::span<ResourceValue const> owns)
{
    _orphans.insert(_orphans.end(), owns.begin(), owns.end());
}

Trap wrongHandleType(ResourceTypeTable const& types,
                     uint32_t index,
                     ResourceTypeIndex expected,
                     ResourceTypeIndex found)
{
    auto const expectedKind = types[expected].index();
    auto const foundKind = types[found].index();
    auto foundWords = std::string { ImplementorWords[foundKind] };
    if (foundKind == expectedKind)
        foundWords = "a different " + foundWords;
    return trapOf(TrapCode::WrongHandleType, index, ImplementorWords[expectedKind], foundWords);
}

std::expected<std::reference_wrapper<ResourceHandle>, Trap> resourceHandleAt(ResourceStore& resources,
                                                                             uint32_t instance,
                                                                             ResourceTypeIndex type,
                                                                             uint32_t index)
{
    auto entry = resources.instances()[instance].handles.get(index);
    if (!entry)
        return std::unexpected { std::move(entry.error()) };
    auto* const handle = std::get_if<ResourceHandle>(&entry->get());
    if (handle == nullptr)
        return std::unexpected { wrongHandleKind(
            index, ImplementorWords[resources.types()[type].index()], entry->get()) };
    if (handle->type != type)
        return std::unexpected { wrongHandleType(resources.types(), index, type, handle->type) };
    return std::ref(*handle);
}

std::expected<Waitable*, Trap> waitableAt(InstanceTables& instances,
                                          uint32_t instance,
                                          uint32_t index,
                                          WaitableKind kind)
{
    auto entry = instances[instance].handles.get(index);
    if (!entry)
        return std::unexpected { std::move(entry.error()) };
    auto const* const waitable = std::get_if<WaitableEntry>(&entry->get());
    if (waitable == nullptr || waitable->kind != kind)
        return std::unexpected { wrongHandleKind(
            index, WaitableKindWords[static_cast<std::size_t>(kind)], entry->get()) };
    return waitable->waitable;
}

std::expected<End*, Trap> endAt(
    InstanceTables& instances, uint32_t instance, uint32_t index, WaitableKind kind, ElementTypeId elements)
{
    auto const found = waitableAt(instances, instance, index, kind);
    if (!found)
        return std::unexpected { found.error() };
    auto* const end = static_cast<End*>(*found);
    if (end->elementType().identity != elements)
    {
        auto const word = WaitableKindWords[static_cast<std::size_t>(kind)];
        return std::unexpected { trapOf(
            TrapCode::WrongHandleType, index, word, std::format("a {} of other elements", word)) };
    }
    return end;
}

std::expected<WaitableSet*, Trap> waitableSetAt(InstanceTables& instances, uint32_t instance, uint32_t index)
{
    auto entry = instances[instance].handles.get(index);
    if (!entry)
        return std::unexpected { std::move(entry.error()) };
    auto const* const set = std::get_if<WaitableSetEntry>(&entry->get());
    if (set == nullptr)
        return std::unexpected { wrongHandleKind(
            index, handleKindWords(HandleEntry { WaitableSetEntry {} }), entry->get()) };
    return set->set;
}

HandleTable& ResourceOperations::table() noexcept
{
    return _resources->instances()[_instance].handles;
}

std::expected<ResourceValue, Trap> ResourceOperations::liftOwn(types::ResourceTypeId type, uint32_t index)
{
    auto const expected = (*_bindings)[type];
    auto found = resourceHandleAt(*_resources, _instance, expected, index);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    auto const& handle = found->get();
    if (handle.lendCount != 0)
        return std::unexpected { trapOf(TrapCode::LendOutstanding) };
    if (handle.ownership != Ownership::Own)
        return std::unexpected { trapOf(TrapCode::OwnExpected, index) };
    auto const value = ResourceValue { .type = expected, .rep = handle.rep, .ownership = Ownership::Own };
    _liftedOwns.push_back(value);
    auto removed = table().remove(index);
    Require(removed.has_value());
    return value;
}

std::expected<ResourceValue, Trap> ResourceOperations::liftBorrow(types::ResourceTypeId type, uint32_t index)
{
    auto* const subtask = std::get_if<Subtask*>(&_scope);
    Require(subtask != nullptr && *subtask != nullptr);
    auto const expected = (*_bindings)[type];
    auto found = resourceHandleAt(*_resources, _instance, expected, index);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    auto const rep = found->get().rep;
    if (auto lent = (*subtask)->addLender(_resources->instances(),
                                          Lender { .componentInstance = _instance, .handleIndex = index });
        !lent)
        return std::unexpected { std::move(lent.error()) };
    return ResourceValue { .type = expected, .rep = rep, .ownership = Ownership::Borrow };
}

std::expected<ResourceTypeIndex, Trap> ResourceOperations::checkLowered(types::ResourceTypeId type,
                                                                        ResourceValue value) const
{
    auto const expected = (*_bindings)[type];
    if (!_resources->types().contains(value.type) || value.type != expected)
        return std::unexpected { trapOf(TrapCode::WrongResource, value.rep) };
    return expected;
}

std::expected<uint32_t, Trap> ResourceOperations::lowerOwn(types::ResourceTypeId type, ResourceValue value)
{
    auto const expected = checkLowered(type, value);
    if (!expected)
        return std::unexpected { expected.error() };
    auto added =
        table().add(ResourceHandle { .type = *expected, .rep = value.rep, .ownership = Ownership::Own });
    if (added)
        _loweredOwns.push_back(*added);
    return added;
}

namespace
{
    /// What a stream's or a future's value is in the canonical ABI: a readable end, and its elements.
    struct ReadableEndType
    {
        WaitableKind kind = WaitableKind::ReadableStream; ///< That, or ReadableFuture.
        ElementType elements {};                          ///< What it reads.
    };

    /// What a value of the stream or future type @p type of @p arena is, in the instance of @p bindings.
    [[nodiscard]] ReadableEndType readableEndOf(types::TypeArena const& arena,
                                                types::TypeId type,
                                                ResourceBindings const& bindings) noexcept
    {
        return ReadableEndType { .kind = arena[type].kind == types::ValueKind::Stream
                                             ? WaitableKind::ReadableStream
                                             : WaitableKind::ReadableFuture,
                                 .elements = elementsOf(arena, type, bindings) };
    }
} // namespace

std::expected<canonical::EndValue, Trap> ResourceOperations::liftEnd(types::TypeArena const& arena,
                                                                     types::TypeId type,
                                                                     uint32_t index)
{
    auto const wanted = readableEndOf(arena, type, *_bindings);
    auto const found =
        endAt(_resources->instances(), _instance, index, wanted.kind, wanted.elements.identity);
    if (!found)
        return std::unexpected { found.error() };
    auto& end = **found;
    if (auto const admitted = end.admitLift(); !admitted)
        return std::unexpected { admitted.error() };
    auto const removed = table().remove(index);
    Require(removed.has_value());
    // A guest hands the end on: a hold the host had before a guest took it is over, whoever holds it next.
    end.endHostHold();
    end.release();
    return end.ref();
}

std::expected<uint32_t, Trap> ResourceOperations::lowerEnd(types::TypeArena const& arena,
                                                           types::TypeId type,
                                                           canonical::EndValue value)
{
    auto const wanted = readableEndOf(arena, type, *_bindings);
    auto* const end = _ends->find(value);
    // An end the host made carries no identity: its host side says whether it takes the guest's elements,
    // which the end adopts (rekey()).
    auto const* const host = end != nullptr ? end->otherHostPeer() : nullptr;
    auto const identified =
        end != nullptr
        && (end->elementType().identity == UnidentifiedElement
                ? host != nullptr && host->endpoint().accepts(arena, wanted.elements.element)
                : end->elementType().identity == wanted.elements.identity);
    // definitions.py asserts all of it: between two guests validation and the lift made it so.
    if (end == nullptr || end->kind() != wanted.kind || end->owner().has_value()
        || end->state() != EndState::Idle || !identified)
        return std::unexpected { trapOf(TrapCode::LowerWrongEnd, endKindRow(wanted.kind).familyWord) };
    // Recorded first, so that nothing can fail once the table holds it.
    _loweredEnds.push_back(LoweredEnd { .index = 0, .end = end });
    auto added = table().add(WaitableEntry { .kind = wanted.kind, .waitable = end });
    if (!added)
    {
        _loweredEnds.pop_back();
        return added;
    }
    _loweredEnds.back().index = *added;
    end->rekey(_instance, *added, wanted.elements);
    return added;
}

void ResourceOperations::rollBackLoweredOwns() noexcept
{
    for (auto const index: _loweredOwns)
        std::ignore = table().remove(index);
    _loweredOwns.clear();
    for (auto const& lowered: _loweredEnds)
    {
        std::ignore = table().remove(lowered.index);
        lowered.end->release();
    }
    _loweredEnds.clear();
}

std::expected<uint32_t, Trap> ResourceOperations::lowerBorrow(types::ResourceTypeId type, ResourceValue value)
{
    auto const* const taskId = std::get_if<TaskId>(&_scope);
    Require(taskId != nullptr);
    auto* const task = _resources->tasks().find(*taskId);
    Require(task != nullptr);
    auto const expected = checkLowered(type, value);
    if (!expected)
        return std::unexpected { expected.error() };
    // Into the instance that implements the resource, a borrow is its representation: no handle.
    // definitions.py's flatten_borrow gives it the rep's own core type there; the validator, as
    // wasmparser 0.262's push_wasm_types does, flattens every borrow to i32, so a `(rep i64)`
    // representation past 32 bits traps rather than reaching the core function truncated.
    if (auto const* guest = std::get_if<GuestImplementor>(&_resources->types()[*expected]);
        guest != nullptr && guest->componentInstance == _instance)
    {
        if (value.rep > std::numeric_limits<uint32_t>::max())
            return std::unexpected { trapOf(TrapCode::RepresentationTooWide, value.rep) };
        return static_cast<uint32_t>(value.rep);
    }
    auto const index = table().add(ResourceHandle {
        .type = *expected, .rep = value.rep, .ownership = Ownership::Borrow, .borrowScope = *taskId });
    if (index)
        ++task->borrowCount;
    return index;
}

} // namespace isoline::component::runtime
