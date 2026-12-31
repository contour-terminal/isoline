// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/Store.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Forwarders.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ListBlocks.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/StoredValues.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheck.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/runtime/ValueWords.hpp>
#include <isoline/runtime/WaiterTable.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::runtime
{

namespace
{
    using binary::ExternKind;
    using binary::Limits;

    /// The most units (pages or slots) a memory or table may reach: its maximum, capped by what its
    /// address type can index and by what a byte count can express.
    /// @param limits Its limits.
    /// @param addressReach The most units its address type can index.
    /// @param unitBytes The bytes one unit takes.
    /// @return The largest size it may grow to.
    [[nodiscard]] constexpr uint64_t unitLimit(Limits const& limits,
                                               uint64_t addressReach,
                                               uint64_t unitBytes) noexcept
    {
        auto const reach = std::min(addressReach, std::numeric_limits<uint64_t>::max() / unitBytes);
        return std::min(limits.max.value_or(reach), reach);
    }

    /// The most pages a memory may reach.
    [[nodiscard]] constexpr uint64_t pageLimit(binary::MemoryType const& type) noexcept
    {
        return unitLimit(type.limits, binary::maxPages(type), binary::pageSize(type));
    }

    /// Whether @p memory provides what its code relies on: at least @p requirements' guard, and a reach
    /// (its bytes plus its guard) of at least theirs. The reach is compared without the sum, so that an
    /// allocator declaring a guard near 2^64 cannot wrap it below the requirement.
    /// @param memory The memory, as its allocator handed it out.
    /// @param requirements What its type requires under the store's layout.
    /// @return Whether it does.
    [[nodiscard]] bool provides(ILinearMemory const& memory, MemoryRequirements const& requirements) noexcept
    {
        auto const size = static_cast<uint64_t>(memory.bytes().size());
        auto const guard = memory.guardBytes();
        return guard >= requirements.guardBytes
               && guard >= requirements.reachBytes - std::min(size, requirements.reachBytes);
    }

    /// Whether the shared memory @p memory reserves what a store relying on @p requirements would have
    /// reserved for it (reservationBytes()): code that elides its index check needs the whole reservation.
    /// @param memory The shared memory.
    /// @param requirements What its type requires under the store's layout.
    /// @return Whether it does.
    [[nodiscard]] bool provides(SharedLinearMemory const& memory,
                                MemoryRequirements const& requirements) noexcept
    {
        return memory.reservedBytes()
               >= reservationBytes(sharedBoundsStrategyFor(requirements),
                                   memory.effectiveMaximumPages() * binary::pageSize(memory.type()));
    }

    /// The most slots a table may reach.
    [[nodiscard]] constexpr uint64_t slotLimit(binary::TableType const& type) noexcept
    {
        return unitLimit(type.limits, binary::maxTableSize(type), sizeof(Ref));
    }

    /// What a memory's or a table's size is charged against: one of the store's running totals, the
    /// limit it may reach, and what one unit (page or slot) charges.
    struct Budget
    {
        uint64_t& total;   ///< The running total, never above limit.
        uint64_t limit;    ///< The StoreLimits value it is charged against.
        uint64_t unitCost; ///< What one unit charges: a page's bytes, or one element.
    };

    /// What growing from @p oldUnits by @p delta units charges @p budget, if it may.
    /// @param oldUnits The current size, at most @p limit.
    /// @param delta The units to add.
    /// @return The charge; or TypeMaximum past @p limit, Limit past what is left of the budget.
    [[nodiscard]] std::expected<uint64_t, Refusal> charge(uint64_t oldUnits,
                                                          uint64_t delta,
                                                          uint64_t limit,
                                                          Budget const& budget) noexcept
    {
        if (delta > limit - oldUnits)
            return std::unexpected { Refusal::TypeMaximum };
        // delta <= limit <= 2^64 / unitCost, so nothing overflows.
        auto const added = delta * budget.unitCost;
        if (added > budget.limit - budget.total)
            return std::unexpected { Refusal::Limit };
        return added;
    }

    /// Grows @p elements by @p delta slots holding @p fill (Store::slotOf()), and charges them to @p budget;
    /// leaves both unchanged on a refusal.
    /// @return Nothing, or why it was refused: TypeMaximum past @p limit, Limit past the budget,
    ///         HostMemory when allocation fails.
    [[nodiscard]] std::expected<void, Refusal> growElements(
        std::vector<RefSlot>& elements, uint64_t delta, uint64_t limit, RefSlot fill, Budget budget)
    {
        return charge(elements.size(), delta, limit, budget)
            .and_then([&](uint64_t added) -> std::expected<void, Refusal> {
                // Within limit, so the sum does not overflow.
                auto const units = elements.size() + delta;
                if (units > elements.max_size())
                    return std::unexpected { Refusal::HostMemory };
                try
                {
                    elements.resize(static_cast<std::size_t>(units), fill);
                }
                catch (std::bad_alloc const&)
                {
                    // uncovered-begin(bad-alloc)
                    return std::unexpected { Refusal::HostMemory };
                }
                // uncovered-end(bad-alloc)
                budget.total += added;
                return {};
            });
    }

    /// The refusals IMemoryAllocator::allocate() may report.
    constexpr auto AllocationRefusals =
        std::to_array({ Refusal::Embedder, Refusal::HostMemory, Refusal::Guard });

    /// The refusals ILinearMemory::grow() may report.
    constexpr auto GrowRefusals = std::to_array({ Refusal::Embedder, Refusal::HostMemory, Refusal::Guard });

    /// @p refusal as the embedder's allocator or memory reported it, attributed to whom it belongs:
    /// one of @p documented stays as it is; any other (TypeMaximum, Limit) is the store's alone to
    /// decide, so a storage claiming it is refusing on its own account, which is Embedder.
    /// @param refusal What the allocator or the memory returned.
    /// @param documented The refusals it is documented to return.
    /// @return The refusal to report.
    [[nodiscard]] constexpr Refusal embedderRefusal(Refusal refusal,
                                                    std::span<Refusal const> documented) noexcept
    {
        return std::ranges::find(documented, refusal) != documented.end() ? refusal : Refusal::Embedder;
    }

    /// The refusal to add a memory or a table of @p kind: a store limit as LimitExceeded of
    /// @p limit, every other refusal as an AllocationFailure.
    [[nodiscard]] AllocationError allocationError(Refusal refusal, ExternKind kind, Limit limit) noexcept
    {
        if (refusal == Refusal::Limit)
            return LimitExceeded { .limit = limit };
        return AllocationFailure { .kind = kind, .reason = refusal };
    }

    /// The instance at @p address of @p instances. Precondition (checked): it exists.
    template <typename Instances>
    [[nodiscard]] auto& at(Instances& instances, uint32_t address)
    {
        Require(address < instances.size());
        return instances[address];
    }

    /// Appends @p instance to @p instances.
    /// @return Its address.
    template <typename Instance>
    [[nodiscard]] uint32_t append(StableVector<Instance>& instances, Instance instance)
    {
        Require(instances.size() < std::numeric_limits<uint32_t>::max());
        instances.append(std::move(instance));
        return static_cast<uint32_t>(instances.size() - 1);
    }

    /// @p environment, which a store parks through and takes its interrupter's wake from.
    /// Precondition (checked): it is not null.
    [[nodiscard]] IWaitEnvironment* checkedWaitEnvironment(IWaitEnvironment* environment) noexcept
    {
        ISOLINE_PRECONDITION(environment != nullptr);
        return environment;
    }

    /// Whether @p policy and what @p environment's waiter parks go together (D8): WaitPolicy::Suspend parks a
    /// fiber, and only it does, so a store with no fiber to suspend cannot ask for it, and a fiber-parking
    /// waiter never parks a thread.
    /// @param policy The store's wait policy.
    /// @param environment The store's wait environment.
    /// @return Whether Suspend comes with ParkTarget::Fiber and every other policy with ParkTarget::Thread.
    [[nodiscard]] bool policyMatchesParkTarget(WaitPolicy policy,
                                               IWaitEnvironment const& environment) noexcept
    {
        return (policy == WaitPolicy::Suspend) == (environment.parkTarget() == ParkTarget::Fiber);
    }

    /// @p memory's bytes as generated code reads them. Precondition (checked): @p memory is not null.
    [[nodiscard]] MemoryView viewOf(ILinearMemory* memory) noexcept
    {
        ISOLINE_PRECONDITION(memory != nullptr);
        auto const bytes = memory->bytes();
        return MemoryView { .base = bytes.data(), .bytes = bytes.size() };
    }

    /// @p elements as generated code reads them.
    [[nodiscard]] TableView viewOf(std::vector<RefSlot>& slots) noexcept
    {
        return TableView { .data = slots.data(), .size = slots.size() };
    }

    /// The most invocations that may nest on @p context while it is current in a store limited by @p limits
    /// (ExecutionContext::admitsInvocation()): the store's limit, and the stack's own cap where it has one.
    [[nodiscard]] uint32_t nestingLimitOf(StoreLimits const& limits, ExecutionContext const& context) noexcept
    {
        return std::min(limits.maxNestedInvocations,
                        context.nestingCap().value_or(limits.maxNestedInvocations));
    }

    /// @p memory, which must be one (Require): a shared memory instance's, read before it is moved in.
    [[nodiscard]] SharedLinearMemory const& requireShared(std::shared_ptr<SharedLinearMemory> const& memory)
    {
        Require(memory != nullptr);
        return *memory;
    }

    /// @p memory, which StoreServices::heapMemory must name: a store has a heap whatever its collector.
    [[nodiscard]] garbagecollection::IHeapMemory& requireHeapMemory(
        garbagecollection::IHeapMemory* memory) noexcept
    {
        ISOLINE_PRECONDITION(memory != nullptr);
        return *memory;
    }

    /// What builds a store's collector (StoreServices::collector).
    using CollectorFactory = std::unique_ptr<garbagecollection::ICollector> (*)();

    /// @p factory, which StoreServices::collector must name: a store has a collector, if only the null one.
    [[nodiscard]] CollectorFactory requireCollectorFactory(CollectorFactory factory) noexcept
    {
        ISOLINE_PRECONDITION(factory != nullptr);
        return factory;
    }

} // namespace

MemoryInstance::MemoryInstance(binary::MemoryType type, std::unique_ptr<ILinearMemory> memory):
    type { type }, _memory { std::move(memory) }, _view { viewOf(_memory.get()) }
{
    Require(type.sharing == binary::Sharing::Unshared);
}

std::expected<void, Refusal> MemoryInstance::grow(uint64_t newBytes) noexcept
{
    ISOLINE_PRECONDITION(_memory != nullptr);
    auto const before = _view;
    auto grown = _memory->grow(GrowRequest { .newBytes = newBytes });
    _view = viewOf(_memory.get());
    if (grown)
    {
        auto const& memory = *_memory;
        ISOLINE_INVARIANT(_view.bytes == newBytes);
        ISOLINE_INVARIANT(keepsItsTail(memory));
    }
    else
        ISOLINE_INVARIANT(_view.bytes == before.bytes && (before.bytes == 0 || _view.base == before.base));
    return grown;
}

TableInstance::TableInstance(binary::TableType type, std::vector<RefSlot> slots) noexcept:
    type { type }, _slots { std::move(slots) }, _view { viewOf(_slots) }
{
}

TableInstance::TableInstance(TableInstance&& other) noexcept:
    type { other.type }, _slots { std::move(other._slots) }, _view { viewOf(_slots) }
{
    other.refreshView();
}

TableInstance& TableInstance::operator=(TableInstance&& other) noexcept
{
    type = other.type;
    _slots = std::move(other._slots);
    refreshView();
    other.refreshView();
    return *this;
}

Ref TableInstance::element(std::size_t index) const noexcept
{
    ISOLINE_PRECONDITION(index < _slots.size());
    return _slots[index].ref();
}

void TableInstance::refreshView() noexcept
{
    _view = viewOf(_slots);
}

MemoryInstance::MemoryInstance(std::shared_ptr<SharedLinearMemory> memory, uint64_t chargedBytes):
    type { requireShared(memory).type() }, _shared { std::move(memory) }, _sharedCharge { chargedBytes }
{
}

Store::Store(StoreLimits limits, StoreServices services):
    _allocator { &services.allocator },
    _guardPageLayout { services.guardPageLayout },
    _sharedAllocator { services.sharedAllocator },
    _sharedMemoryOptions { services.sharedMemoryOptions },
    _pollObserver { services.pollObserver },
    _roundingMode { services.roundingMode },
    _waitEnvironment { checkedWaitEnvironment(services.waitEnvironment) },
    _waitPolicy { services.waitPolicy },
    _interrupter { std::make_shared<Interrupter>(_waitEnvironment->interruptWake()) },
    _interrupt { _interrupter.get() },
    _limits { limits },
    _heap { requireHeapMemory(services.heapMemory), checkedGcHeapBytes() },
    _collector { requireCollectorFactory(services.collector)() },
    _collectionSchedule { _collector->traits().schedule },
    _collectorBarrier { _collector->traits().barrier },
    _hostRoots { services.storeTag, limits.maxHostRoots, services.firstHostRootGeneration },
    _dispatchRows { std::move(services.dispatchRows) },
    _threadContext { *this },
    _context { &_threadContext },
    _debugHook { services.debugHook }
{
    Require(_roundingMode != nullptr && _sharedAllocator != nullptr);
    Require(_collector != nullptr);
    // A host root's slot index has 20 bits (D9).
    Require(_limits.maxHostRoots <= MaxHostRoots);
    Require(!services.guardPageLayout.has_value() || isWellFormed(*services.guardPageLayout));
    Require(policyMatchesParkTarget(_waitPolicy, *_waitEnvironment));
    _threadContext._use = ExecutionContext::Use::Current;
    _threadContext._nestingLimit = nestingLimitOf(_limits, _threadContext);
    publishHeapView(HeapRegion::Moved);
}

std::expected<WaitOutcome, Trap> Store::atomicWait(SharedLinearMemory const& memory,
                                                   uint64_t address,
                                                   ExpectedValue expected,
                                                   int64_t timeoutNanoseconds) const noexcept
{
    if (_waitPolicy == WaitPolicy::Trap)
        return trap(TrapCode::WaitNotAllowed);
    auto waited = memory.waiters().wait(address,
                                        expected,
                                        timeoutNanoseconds,
                                        WaitContext { .waiter = _waitEnvironment->waiter(),
                                                      .clock = _waitEnvironment->clock(),
                                                      .interrupter = *_interrupt,
                                                      .maxWaiters = memory.options().maxWaiters });
    // A suspended wait resumes after other fibers of the store ran, and a collection of theirs may have
    // paused (D7). A wait that returns rather than traps finds none: a collection pauses only at the store's
    // interrupt, which stays raised, and the wait reads it after its park (WaiterTable::wait()), so the guest
    // goes on only where no paused collection waits to be completed (P20 Task 20).
    ISOLINE_INVARIANT(!waited || !_collector->isPaused());
    return waited;
}

uint64_t Store::checkedGcHeapBytes() const noexcept
{
    // Both halves of the heap are addressed by u32 offsets: checked here, before _heap is built of it.
    ISOLINE_PRECONDITION(_limits.maxGcHeapBytes <= garbagecollection::MaxHeapBytes);
    return _limits.maxGcHeapBytes;
}

garbagecollection::ObjectLayout const& Store::StoreLayouts::layoutOf(uint32_t typeId) const noexcept
{
    ISOLINE_PRECONDITION(typeId < _store->_layouts.size() && _store->_layouts[typeId] != nullptr);
    return *_store->_layouts[typeId];
}

std::expected<TypeId, LimitExceeded> Store::internRecursionGroup(std::span<binary::SubType const> group)
{
    requireUnobserved();
    auto const next = typeCount();
    auto const count = static_cast<uint64_t>(group.size());
    auto const inGroupForm = [&](binary::SubType const& type) {
        auto named = true;
        binary::forEachTypeIndex(type, [&](uint32_t reference) {
            named = named
                    && (reference < binary::IntraGroupReferenceMark
                            ? reference < next
                            : (reference & ~binary::IntraGroupReferenceMark) < count);
        });
        return named;
    };
    Require(std::ranges::all_of(group, inGroupForm));
    if (auto const found = _groups.find(group); found != _groups.end())
        return found->second.first;
    auto const units = typeUnits(group, subtypeDepths(group));
    if (units > _limits.maxTypes - used(Limit::Types))
        return std::unexpected { LimitExceeded { .limit = Limit::Types } };
    if (recordBytes(StoreRecords { .types = count, .typeUnits = units }) > instanceBytesLeft())
        return std::unexpected { LimitExceeded { .limit = Limit::InstanceBytes } };
    // TypeIds stay below the mark, so a reference in group form is a TypeId or a position, never both.
    Require(count < binary::IntraGroupReferenceMark - next);
    // Whatever may throw runs before the store changes, or is undone: _types and _displays stay one
    // entry per TypeId, and _groups holds a group only with its types.
    auto types = binary::resolveGroupForm(group, next);
    auto layouts = std::vector<std::optional<garbagecollection::ObjectLayout>> {};
    layouts.reserve(types.size());
    for (auto const& type: types)
    {
        if (std::holds_alternative<binary::FuncType>(type.composite))
            layouts.emplace_back();
        else
            layouts.emplace_back(garbagecollection::layoutOf(type.composite));
    }
    auto displays = std::vector<TypeDisplay> {};
    displays.reserve(types.size());
    for (auto const [position, type]: core::views::enumerate(types))
        displays.push_back(displayOf(type, next + static_cast<TypeId>(position), next, displays));
    // Grown geometrically, as StableVector::append() does: reserving exactly what each group adds would
    // copy every pointer on every intern.
    if (_types.capacity() - _types.size() < types.size())
        _types.reserve(std::max(_types.size() + types.size(), 2 * _types.capacity()));
    if (_layouts.capacity() - _layouts.size() < types.size())
        _layouts.reserve(std::max(_layouts.size() + types.size(), 2 * _layouts.capacity()));
    auto const entry =
        _groups
            .emplace(
                std::vector(group.begin(), group.end()),
                InternedGroup { .first = next, .types = std::move(types), .layouts = std::move(layouts) })
            .first;
    try
    {
        for (auto& display: displays)
            _displays.append(std::move(display));
    }
    catch (std::bad_alloc const&)
    {
        _displays.truncate(next);
        _groups.erase(entry);
        throw;
    }
    try
    {
        _displayEntries.reserve(_displays.size());
    }
    catch (std::bad_alloc const&)
    {
        _displays.truncate(next);
        _groups.erase(entry);
        throw;
    }
    // Reserved above: these cannot fail.
    for (auto const index: std::views::iota(std::size_t { next }, _displays.size()))
        _displayEntries.push_back(
            DisplayEntry { .ancestors = _displays[index].ancestors.data(), .depth = _displays[index].depth });
    for (auto const& type: entry->second.types)
        _types.push_back(&type);
    for (auto const& layout: entry->second.layouts)
    {
        _layouts.push_back(layout ? &*layout : nullptr);
        if (layout)
            _objectTypes = ObjectTypes::Interned;
    }
    _typeUnits += units;
    adoptInlineAllocations();
    publishHeapView(HeapRegion::Kept);
    return next;
}

TypeDisplay Store::displayOf(binary::SubType const& type,
                             TypeId id,
                             TypeId first,
                             std::span<TypeDisplay const> group) const
{
    if (!type.supertype)
        return TypeDisplay { .depth = 0, .ancestors = { id } };
    // Validation makes a supertype a type before its sub type, so its display is in place already.
    auto const supertype = *type.supertype;
    Require(supertype < id && (supertype < first || supertype - first < group.size()));
    auto const& above = supertype < first ? _displays[supertype] : group[supertype - first];
    auto ancestors = std::vector<TypeId> {};
    ancestors.reserve(above.ancestors.size() + 1);
    ancestors.assign(above.ancestors.begin(), above.ancestors.end());
    ancestors.push_back(id);
    return TypeDisplay { .depth = above.depth + 1, .ancestors = std::move(ancestors) };
}

std::vector<uint32_t> Store::subtypeDepths(std::span<binary::SubType const> group,
                                           std::span<uint32_t const> pending) const
{
    auto const interned = typeCount();
    auto depths = std::vector<uint32_t> {};
    depths.reserve(group.size());
    for (auto const& type: group)
    {
        if (!type.supertype)
        {
            depths.push_back(0);
            continue;
        }
        auto const reference = *type.supertype;
        auto const position = reference & ~binary::IntraGroupReferenceMark;
        if (reference >= binary::IntraGroupReferenceMark)
        {
            Require(position < depths.size());
            depths.push_back(depths[position] + 1);
        }
        else if (reference < interned)
            depths.push_back(_displays[reference].depth + 1);
        else
        {
            Require(reference - interned < pending.size());
            depths.push_back(pending[reference - interned] + 1);
        }
    }
    return depths;
}

binary::CompositeKind StoreTypeContext::compositeKind(uint32_t index) const noexcept
{
    auto const interned = _store->typeCount();
    if (index < interned)
        return binary::compositeKindOf(_store->subType(index).composite);
    ISOLINE_PRECONDITION(index - interned < _pending.size());
    return _pending[index - interned];
}

bool StoreTypeContext::isConcreteSubtype(uint32_t sub, uint32_t super) const noexcept
{
    // A pending type's supertypes are unknown here (isConcreteSubtype()'s doc): only identity shows.
    if (sub >= _store->typeCount())
        return sub == super;
    return _store->isTypeSubtype(sub, super);
}

std::optional<TypeId> Store::findRecursionGroup(std::span<binary::SubType const> group) const
{
    auto const found = _groups.find(group);
    if (found == _groups.end())
        return std::nullopt;
    return found->second.first;
}

TypeId Store::internType(binary::FuncType type)
{
    auto const function = binary::SubType { .composite = std::move(type) };
    auto const interned = internRecursionGroup(std::span(&function, 1));
    Require(interned.has_value());
    return *interned;
}

std::optional<TypeId> Store::findType(binary::FuncType const& type) const
{
    auto const function = binary::SubType { .composite = type };
    return findRecursionGroup(std::span(&function, 1));
}

uint64_t Store::typeUnits(binary::SubType const& type, uint32_t depth) noexcept
{
    auto const slots = [](binary::CompositeType const& composite) -> uint64_t {
        if (auto const* const function = std::get_if<binary::FuncType>(&composite))
            return uint64_t { function->params.size() } + uint64_t { function->results.size() };
        if (auto const* const structure = std::get_if<binary::StructType>(&composite))
            return uint64_t { structure->fields.size() };
        return 1; // An array type's element type.
    };
    // The display's depth + 1 TypeIds stand for the type itself where it has no supertype.
    return uint64_t { depth } + 1 + slots(type.composite);
}

uint64_t Store::typeUnits(std::span<binary::SubType const> group, std::span<uint32_t const> depths) noexcept
{
    ISOLINE_PRECONDITION(depths.size() == group.size());
    auto units = uint64_t { 0 };
    for (auto const [position, type]: core::views::enumerate(group))
        units += typeUnits(type, depths[position]);
    return units;
}

TypeId Store::typeCount() const noexcept
{
    return static_cast<TypeId>(_types.size());
}

std::expected<FuncAddr, AllocationError> Store::addHostFunction(binary::FuncType type,
                                                                std::shared_ptr<IHostFunction> function)
{
    requireUnobserved();
    Require(function != nullptr);
    if (auto room = reserveFunctions(1); !room)
        return std::unexpected { room.error() };
    auto const ofItsOwn = binary::SubType { .composite = std::move(type) };
    auto const group = std::span(&ofItsOwn, 1);
    // Both at once, so that a function refused for its own record leaves no type behind.
    auto needed = StoreRecords { .functions = 1 };
    auto const known = findRecursionGroup(group);
    if (!known)
    {
        needed.types = 1;
        needed.typeUnits = typeUnits(ofItsOwn, 0);
    }
    if (recordBytes(needed) > instanceBytesLeft())
        return std::unexpected { LimitExceeded { .limit = Limit::InstanceBytes } };
    // Most have a type the store holds already, which is not looked up again.
    auto const typeId = known ? std::expected<TypeId, LimitExceeded> { *known } : internRecursionGroup(group);
    if (!typeId)
        return std::unexpected { typeId.error() };
    return addFunction(FunctionInstance {
        .typeId = *typeId, .moduleInstance = 0, .codeIndex = 0, .host = std::move(function) });
}

FuncAddr Store::addModuleFunction(TypeId typeId, uint32_t moduleInstance, uint32_t codeIndex)
{
    Require(typeId < _types.size());
    return addFunction(FunctionInstance {
        .typeId = typeId, .moduleInstance = moduleInstance, .codeIndex = codeIndex, .host = {} });
}

std::expected<void, AllocationError> Store::reserveFunctions(uint64_t count) noexcept
{
    requireUnobserved();
    // The store holds maxFunctionInstances at most, so the difference does not wrap.
    if (count > _limits.maxFunctionInstances - used(Limit::Functions))
        return std::unexpected { LimitExceeded { .limit = Limit::Functions } };
    if (!_dispatchRows)
        return {};
    // Within maxFunctionInstances, a uint32_t.
    return _dispatchRows->commit(static_cast<uint32_t>(used(Limit::Functions) + count))
        .transform_error([](Refusal reason) {
            return AllocationError { AllocationFailure { .kind = binary::ExternKind::Func,
                                                         .reason = reason } };
        });
}

FuncAddr Store::addFunction(FunctionInstance function)
{
    requireUnobserved();
    Require(_functions.size() < _limits.maxFunctionInstances);
    function.type = &type(function.typeId); // checks that it is a function type
    ++_callableGeneration;
    if (!_dispatchRows)
        return append(_functions, std::move(function));
    Require(_functions.size() < _dispatchRows->committed());
    auto const typeId = function.typeId;
    // A typed leaf host function's row holds its record, whose thunk compiled code calls natively
    // (docs/design/typed-host-functions.md); every other host function's, and a module function's, holds
    // none.
    // A context or re-entry callable's record is tagged in its low bit (TypedHostContextTag), which the
    // adapter tests: both are called with the exit frame recorded and the caller written.
    auto const* const typed = function.host ? function.host->typedRecord(type(typeId)) : nullptr;
    auto const tag = typed != nullptr && typed->kind != TypedHostKind::Leaf ? TypedHostContextTag : 0;
    void const* const context = reinterpret_cast<void const*>(reinterpret_cast<std::uintptr_t>(typed) | tag);
    auto const address = append(_functions, std::move(function));
    // The row's page is committed and zeroed, its object begun here.
    std::construct_at(
        _dispatchRows->rows() + address,
        FunctionDispatch {
            .code = nullptr, .context = context, .typeId = typeId, .address = address, .tailCode = nullptr });
    return address;
}

void Store::bindDispatch(FuncAddr first,
                         uint32_t moduleInstance,
                         std::span<DispatchEntry const> entries,
                         void const* context) noexcept
{
    requireUnobserved();
    ISOLINE_PRECONDITION(_dispatchRows.has_value());
    if (entries.empty())
        return;
    ISOLINE_PRECONDITION(entries.size() <= _functions.size() && first <= _functions.size() - entries.size());
    // The instance's own functions are one run of addresses by code index: its ends bound it.
    auto const& functions = _functions;
    auto const last = static_cast<FuncAddr>(first + entries.size() - 1);
    ISOLINE_PRECONDITION(!functions[first].isHost() && !functions[last].isHost());
    ISOLINE_PRECONDITION(functions[first].moduleInstance == moduleInstance
                         && functions[last].moduleInstance == moduleInstance);
    ISOLINE_PRECONDITION(functions[first].codeIndex == 0 && functions[last].codeIndex == entries.size() - 1);
    // A debug build checks the run's interior too: a function between its ends that is not the instance's
    // own, at its code index, would be bound to another function's code with this instance's context.
    if constexpr (ThisBuildChecksDispatchRuns == DispatchRunCheck::Enforced)
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(entries.size())))
        {
            auto const& function = functions[first + index];
            auto const isModuleFunction = !function.isHost();
            ISOLINE_INVARIANT(isModuleFunction && function.moduleInstance == moduleInstance
                              && function.codeIndex == index);
        }
    auto const rows = std::span { _dispatchRows->rows() + first, entries.size() };
    for (auto const& [row, entry]: std::views::zip(rows, entries))
    {
        row.code = entry.code;
        row.tailCode = entry.tailCode;
        row.context = context;
    }
}

std::expected<TableAddr, AllocationError> Store::addTable(binary::TableType type, Ref init)
{
    requireUnobserved();
    if (_tables.size() >= _limits.maxTables)
        return std::unexpected { LimitExceeded { .limit = Limit::Tables } };
    auto elements = std::vector<RefSlot> {};
    // Charged to a copy of the total, committed once the table is recorded, so that an append that
    // throws leaves no charge behind.
    auto total = _tableElements;
    // A host's null fills as its hierarchy's bottom, as every engine stores it.
    return growElements(elements,
                        type.limits.min,
                        slotLimit(type),
                        slotOf(init),
                        Budget { .total = total, .limit = _limits.maxTableElements, .unitCost = 1 })
        .transform_error(
            [](Refusal refusal) { return allocationError(refusal, ExternKind::Table, Limit::TableElements); })
        .transform([&] {
            auto const address = append(_tables, TableInstance { type, std::move(elements) });
            _tableElements = total;
            return address;
        });
}

RefSlot Store::slotOf(Ref const& reference) const noexcept
{
    auto const stored = storedFormOf(reference, StoreKinds { this });
    if (stored.kind != RefKind::Func || !_dispatchRows)
        return RefSlot { wordOf(stored), nullptr };
    ISOLINE_PRECONDITION(stored.address < _functions.size());
    return RefSlot { wordOf(stored), _dispatchRows->rows() + stored.address };
}

std::expected<MemAddr, AllocationError> Store::addMemory(binary::MemoryType type, uint64_t reservedBytes)
{
    requireUnobserved();
    Require(type.pageSizeLog2 < binary::PageSizeLog2Limit);
    if (_memories.size() >= _limits.maxMemories)
        return std::unexpected { LimitExceeded { .limit = Limit::Memories } };
    if (type.sharing == binary::Sharing::Shared)
        return addSharedMemory(type, reservedBytes);
    auto const pageBytes = binary::pageSize(type);
    auto const pages = pageLimit(type);
    auto const initialBytes =
        charge(0,
               type.limits.min,
               pages,
               Budget { .total = _memoryBytes, .limit = _limits.maxMemoryBytes, .unitCost = pageBytes });
    if (!initialBytes)
        return std::unexpected { allocationError(
            initialBytes.error(), ExternKind::Memory, Limit::MemoryBytes) };
    // pages * pageBytes fits a u64 (pageLimit), and the store's limit caps every memory together.
    auto const requirements = memoryRequirementsFor(_guardPageLayout, type);
    auto const request = MemoryRequest {
        .type = type,
        .initialBytes = *initialBytes,
        .maximumBytes = std::min(pages, _limits.maxMemoryBytes / pageBytes) * pageBytes,
        .requiredGuardBytes = requirements.guardBytes,
        .requiredTailBytes = requiredTailBytesOf(*initialBytes),
        .requiredReachBytes = requirements.reachBytes,
    };
    return _allocator->allocate(request)
        .transform_error([](Refusal refusal) { return embedderRefusal(refusal, AllocationRefusals); })
        .and_then([&](std::unique_ptr<ILinearMemory> memory)
                      -> std::expected<std::unique_ptr<ILinearMemory>, Refusal> {
            // The allocator's contract, not the guest's: a memory, of the size asked for.
            Require(memory != nullptr);
            Require(std::as_const(*memory).bytes().size() == request.initialBytes);
            if (!provides(*memory, requirements))
                return std::unexpected { Refusal::Guard };
            // The tail, readable or guarded, that a speculative access past a small memory's end reads.
            if (!keepsItsTail(*memory))
                return std::unexpected { Refusal::Guard };
            return memory;
        })
        .transform_error(
            [](Refusal refusal) { return allocationError(refusal, ExternKind::Memory, Limit::MemoryBytes); })
        .transform([&](std::unique_ptr<ILinearMemory> memory) {
            // Recorded first and charged after, so that an append that throws leaves no charge behind.
            auto const address = append(_memories, MemoryInstance { type, std::move(memory) });
            _memoryBytes += request.initialBytes;
            return address;
        });
}

std::expected<MemAddr, AllocationError> Store::addSharedMemory(binary::MemoryType const& type,
                                                               uint64_t reservedBytes)
{
    // What is left of the budget, less what the caller's later memories need, which the clamp leaves them.
    auto const left = _limits.maxMemoryBytes - _memoryBytes;
    return SharedLinearMemory::create(type,
                                      left - std::min(left, reservedBytes),
                                      sharedBoundsStrategyFor(memoryRequirementsFor(_guardPageLayout, type)),
                                      _sharedMemoryOptions,
                                      *_sharedAllocator)
        .transform_error(
            [](Refusal refusal) { return allocationError(refusal, ExternKind::Memory, Limit::MemoryBytes); })
        .transform([&](std::shared_ptr<SharedLinearMemory> memory) {
            // Charged once, at its effective maximum (D4): its grows, from any store, charge nothing.
            auto const charged = memory->effectiveMaximumPages() * binary::pageSize(type);
            auto const clamp = memory->maximumClamp();
            // Recorded first and charged after, so that an append that throws leaves no charge behind.
            auto const address = append(_memories, MemoryInstance { std::move(memory), charged });
            _memoryBytes += charged;
            _context->_growthRecord.recordSharedMaximum(clamp);
            return address;
        });
}

std::expected<MemAddr, AllocationError> Store::importSharedMemory(std::shared_ptr<SharedLinearMemory> memory)
{
    requireUnobserved();
    Require(memory != nullptr);
    if (_memories.size() >= _limits.maxMemories)
        return std::unexpected { LimitExceeded { .limit = Limit::Memories } };
    // This store's executors keep to their own strategy, so the memory's reservation must cover what that
    // strategy would have reserved: a guard-page store cannot elide its index check on a shorter reservation.
    if (!provides(*memory, memoryRequirementsFor(_guardPageLayout, memory->type())))
        return std::unexpected { AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Guard } };
    return append(_memories, MemoryInstance { std::move(memory), 0 });
}

GlobalAddr Store::addGlobal(binary::GlobalType type, Value value)
{
    requireUnobserved();
    // Through assign(), whose check that the value is of the type's kind is the precondition.
    // A host's null enters as its hierarchy's bottom, as every engine stores it.
    auto global = GlobalInstance { .type = type, .cell = {} };
    global.assign(normalizedNull(value, StoreKinds { this }));
    return append(_globals, global);
}

std::expected<TagAddr, LimitExceeded> Store::addTag(TypeId typeId)
{
    requireUnobserved();
    Require(typeId < _types.size());
    if (_tags.size() >= _limits.maxTags)
        return std::unexpected { LimitExceeded { .limit = Limit::Tags } };
    ++_callableGeneration;
    return append(_tags, TagInstance { .typeId = typeId });
}

std::expected<ExnAddr, Trap> Store::addException(TagAddr tag, std::vector<Value> payload)
{
    // Three steps, each a lambda: inlined where the build optimizes, so that a throw calls one function (as
    // three calls they cost eh-deep-throw 0.15 % more instructions, eh-cxx-expressions 0.3 %); a frame each
    // where it does not (the debug and sanitizer builds, where every local takes a stack slot of its own), so
    // that a collection runs under this frame's few locals alone, deep in the Throw stub's reserve
    // (StackBounds.stubReserveCoversEveryStub).
    auto const check = [this, tag](std::span<Value> values) {
        requireUnobserved();
        // Every entry completes a paused collection first (D7): a guest's throw, or a host's, never meets
        // one.
        Require(!isCollectionPaused());
        Require(tag < _tags.size());
        // A host may allocate one, so its payload is checked as host results are, references included:
        // what a handler pushes is read by the tag's params, and no forged funcref or exnref may enter.
        Require(checkValues(*this, values, type(_tags[tag].typeId).params).has_value());
        // A host's null enters as its hierarchy's bottom, as every engine stores it.
        normalizeNulls(values, StoreKinds { this });
    };
    auto const makeRoom = [this](std::span<Value> values) -> std::expected<void, Trap> {
        // A throw is a safepoint (D5): a stress collector collects at every one, the payload rooted.
        if (auto const stressed = stressSafepoint(values); !stressed)
            return stressed;
        if (exceptionFits(values.size()))
            return {};
        // Under a host function too: what it holds is a handle (D9). Compiled frames are walked on every
        // stack, from each waiting invocation's parked exit frame (execution::CompiledRoots; P12 D6, #238).
        if (auto const collected =
                collectWith(garbagecollection::CollectionCause::ExceptionArenaFull, values, 0);
            !collected)
            return collected;
        if (!exceptionFits(values.size()))
            return trap(TrapCode::ExceptionLimitExceeded);
        return {};
    };
    auto const keep = [this, tag](std::vector<Value> values) {
        // The one step that may throw (bad_alloc) comes first, so that a failure changes nothing.
        auto const count = values.size();
        auto entry = ExceptionEntry { .instance = { .tag = tag, .payload = std::move(values) } };
        auto address = ExnAddr { 0 };
        if (_freeExceptions.empty())
        {
            // The free list's room for every slot, the new one too, taken here so that a collection's
            // reclaimUnreached() never allocates: it may run deep in a stub's reserve. Before the append, so
            // that a refusal changes nothing; doubled, so that the appends cost amortized constant time.
            if (_freeExceptions.capacity() <= _exceptions.size())
                _freeExceptions.reserve(std::max(_exceptions.size() + 1, 2 * _freeExceptions.capacity()));
            address = append(_exceptions, std::move(entry));
        }
        else
        {
            address = _freeExceptions.back();
            _freeExceptions.pop_back();
            _exceptions[address] = std::move(entry);
        }
        _exceptionValues += count;
        return address;
    };
    check(payload);
    if (auto const room = makeRoom(payload); !room)
        return std::unexpected { room.error() };
    return keep(std::move(payload));
}

void Store::markEscaped(Value const& value) noexcept
{
    // Bookkeeping, not storage: it flips an exception's slot, allocating and moving nothing, so a poll
    // observer's reads (api::Store::globalValue(), tableGet()) may reach it. Not through an optional address:
    // GCC builds the optional in memory field by field and reads it back whole, a load no store forwards
    // to, a stall of every result of every call. A paused collection is completed first by whoever calls
    // it (D7), so that what it escapes is a root the collection has seen settled.
    ISOLINE_PRECONDITION(!isCollectionPaused());
    if (auto const* reference = std::get_if<Ref>(&value);
        reference && reference->kind == RefKind::Exn && isLiveException(reference->address))
        _exceptions[reference->address].slot = ExceptionSlot::Escaped;
}

uint64_t Store::exceptionBytesBound(StoreLimits const& limits) noexcept
{
    // Per exception: its entry; the entry's address in the deque's map, in the address vector and in the free
    // list, each old and new, twice as large, while it grows; its mark, likewise; its place in a collection's
    // worklist; and the allocator's headers of the entry and the payload.
    constexpr auto AllocatorHeaderBytes = std::size_t { 16 };
    constexpr auto BytesPerException =
        uint64_t { sizeof(ExceptionEntry) + (3 * ((2 * sizeof(ExceptionEntry*)) + sizeof(ExnAddr) + 1))
                   + sizeof(ExnAddr) + (2 * AllocatorHeaderBytes) };
    return (limits.maxExceptions * BytesPerException) + (limits.maxExceptionValues * sizeof(Value));
}

uint64_t Store::listSlackBytesBound() noexcept
{
    // Every StableVector of the store.
    return listSlackBytes<FunctionInstance,
                          TableInstance,
                          MemoryInstance,
                          GlobalInstance,
                          TagInstance,
                          ExceptionEntry,
                          ModuleInstance,
                          TypeDisplay>();
}

std::size_t Store::liveExceptions() const noexcept
{
    return _exceptions.size() - _freeExceptions.size();
}

bool Store::exceptionFits(std::size_t payloadSize) const noexcept
{
    return liveExceptions() < _limits.maxExceptions
           && payloadSize <= _limits.maxExceptionValues - _exceptionValues;
}

/// One collection's view of the store (garbagecollection::CollectionContext): the exception arena, the
/// store's roots, the registered sources, the pending values and the poll, built on the stack for one
/// collection or one resumed slice of it.
class Store::Collection
{
  public:
    /// The collection of @p store, with @p pending as the allocation's roots.
    /// @param store The store; it outlives the collection.
    /// @param pending The values being allocated, rewritten in place.
    /// @param pendingBytes The bytes of the allocation that collects; 0 when none does.
    Collection(Store& store, std::span<Value> pending, uint64_t pendingBytes) noexcept:
        _exceptions { store },
        _storeRoots { store },
        _pending { pending },
        _poll { store },
        _context { .heap = store._heap,
                   .layouts = store._objectLayouts,
                   .exceptions = _exceptions,
                   .roots = { .store = _storeRoots,
                              .registrations = store._rootSources,
                              .host = store._hostRoots,
                              .pending = _pending },
                   .poll = _poll,
                   .pendingBytes = pendingBytes }
    {
    }

    Collection(Collection const&) = delete;
    Collection(Collection&&) = delete;
    Collection& operator=(Collection const&) = delete;
    Collection& operator=(Collection&&) = delete;
    ~Collection() { _exceptions.releaseReclaimed(); }

    /// What the collector works on.
    [[nodiscard]] garbagecollection::CollectionContext& context() noexcept { return _context; }

    /// What a collector's outcome means to the store: a stop is the trap of the poll that stopped it, a
    /// refused reservation nothing (no room to copy into: nothing moved, nothing reclaimed).
    /// @param outcome The collector's outcome.
    /// @return Nothing, or the poll's trap.
    [[nodiscard]] std::expected<void, Trap> outcome(
        std::expected<void, garbagecollection::CollectionStop> const& outcome) const noexcept
    {
        if (outcome || outcome.error() == garbagecollection::CollectionStop::ReservationRefused)
            return {};
        return std::unexpected { _poll.trap() };
    }

  private:
    /// The exception arena as a collection reaches it (D8): marks per slot, escaped exceptions as roots.
    class ExceptionSpace final: public garbagecollection::IExceptionSpace
    {
      public:
        explicit ExceptionSpace(Store& store) noexcept: _store { &store } {}

        [[nodiscard]] std::size_t slotCount() const noexcept override { return _store->_exceptions.size(); }

        [[nodiscard]] garbagecollection::ExceptionReach reach(uint32_t address) noexcept override
        {
            auto& marks = _store->_exceptionMarks;
            auto const& exceptions = _store->_exceptions;
            ISOLINE_PRECONDITION(address < marks.size() && exceptions[address].slot != ExceptionSlot::Free);
            if (marks[address] != 0)
                return garbagecollection::ExceptionReach::Again;
            marks[address] = 1;
            return garbagecollection::ExceptionReach::First;
        }

        [[nodiscard]] garbagecollection::RootWalk reachEscaped(
            garbagecollection::RootVisitor& visitor) override
        {
            for (auto const address:
                 std::views::iota(ExnAddr { 0 }, static_cast<ExnAddr>(_store->_exceptions.size())))
            {
                if (_store->_exceptions[address].slot == ExceptionSlot::Escaped
                    && visitor.visitException(address) == garbagecollection::RootWalk::Stop)
                    return garbagecollection::RootWalk::Stop;
            }
            return garbagecollection::RootWalk::Continue;
        }

        [[nodiscard]] garbagecollection::RootWalk visitPayload(
            uint32_t address, garbagecollection::RootVisitor& visitor) override
        {
            return visitor.visitCells(garbagecollection::RootEncoding::ValueCell,
                                      std::span { _store->_exceptions[address].instance.payload });
        }

        void reclaimUnreached() noexcept override
        {
            // Lists every Free slot highest first, so that allocations reuse the lowest address first.
            // Nothing here allocates or frees, deep in the collector's frames as it runs, which may be the
            // Throw stub's (its reserve; StackBounds.stubReserveCoversEveryStub): addException() keeps the
            // free list's capacity for every slot, and a reclaimed payload is released at the collection's
            // end (releaseReclaimed()), where the store's frame is the deepest.
            auto& store = *_store;
            ISOLINE_INVARIANT(store._freeExceptions.capacity() >= store._exceptions.size());
            store._freeExceptions.clear();
            for (auto const address:
                 std::views::iota(ExnAddr { 0 }, static_cast<ExnAddr>(store._exceptions.size()))
                     | std::views::reverse)
            {
                auto& entry = store._exceptions[address];
                if (store._exceptionMarks[address] != 0)
                    continue;
                if (entry.slot != ExceptionSlot::Free)
                {
                    store._exceptionValues -= entry.instance.payload.size();
                    entry.slot = ExceptionSlot::Free;
                    ++_reclaimed;
                }
                store._freeExceptions.push_back(address);
            }
            forgetReached();
        }

        void forgetReached() noexcept override { std::ranges::fill(_store->_exceptionMarks, uint8_t { 0 }); }

        /// Releases the payloads of the exceptions reclaimUnreached() reclaimed, which it left in their Free
        /// slots: run once the collector returned, so that the frees run in the store's frame, not the
        /// collector's.
        void releaseReclaimed() noexcept
        {
            if (_reclaimed == 0)
                return;
            auto& exceptions = _store->_exceptions;
            for (auto const address: std::views::iota(ExnAddr { 0 }, static_cast<ExnAddr>(exceptions.size())))
            {
                if (auto& entry = exceptions[address]; entry.slot == ExceptionSlot::Free)
                    entry.instance = {};
            }
            _reclaimed = 0;
        }

      private:
        Store* _store;
        std::size_t _reclaimed = 0; ///< The exceptions reclaimed whose payloads are not yet released.
    };

    /// The store's own roots (garbagecollection::RootCategory::Store), escaped exceptions aside: each global,
    /// one root each; each slot of each table whose elements can refer to a GC object or an exception (the
    /// any, extern and exn hierarchies; func's tables are skipped whole); each item of each element segment
    /// not dropped.
    class StoreRoots final: public garbagecollection::IRootSource
    {
      public:
        explicit StoreRoots(Store& store) noexcept: _store { &store } {}

        [[nodiscard]] garbagecollection::RootWalk visitRoots(garbagecollection::RootVisitor& visitor) override
        {
            using garbagecollection::RootEncoding;
            using garbagecollection::RootWalk;
            auto& store = *_store;
            for (auto& global: store._globals)
            {
                auto const walk = global.type.type.kind == binary::ValueKind::Ref
                                      ? visitor.visit(RootEncoding::RawValueCell, &global.cell)
                                      : visitor.visitOpaque(1);
                if (walk == RootWalk::Stop)
                    return RootWalk::Stop;
            }
            auto const context = StoreTypeContext { store };
            for (auto& table: store._tables)
            {
                if (validate::topOf(table.type.element.heap, context) != binary::AbstractHeapType::Func
                    && visitor.visitCells(RootEncoding::TableSlot, table.slots()) == RootWalk::Stop)
                    return RootWalk::Stop;
            }
            // A dropped segment is nullopt; the kept ones are as long as their module's bytes, whatever their
            // type, so each is visited.
            for (auto& module: store._moduleInstances)
            {
                for (auto& kept: module.elements)
                {
                    if (kept
                        && visitor.visitCells(RootEncoding::RefCell, std::span { *kept }) == RootWalk::Stop)
                        return RootWalk::Stop;
                }
            }
            return RootWalk::Continue;
        }

      private:
        Store* _store;
    };

    /// Polls the store at PollSite::Collection, which charges no step, and keeps the trap a stopping poll
    /// returned. Outside an invocation there is no budget to poll against: a host's collection runs unpolled.
    class StorePoll final: public garbagecollection::ICollectionPoll
    {
      public:
        explicit StorePoll(Store& store) noexcept: _store { &store } {}

        [[nodiscard]] std::expected<void, garbagecollection::CollectionStop> poll() override
        {
            if (!_store->isInvoking())
                return {};
            auto polled = _store->poll(PollSite::Collection);
            if (polled)
                return {};
            _trap = polled.error();
            return std::unexpected { _trap.code == TrapCode::StepLimitExceeded
                                         ? garbagecollection::CollectionStop::StepLimitExceeded
                                         : garbagecollection::CollectionStop::Interrupted };
        }

        /// The trap of the poll that stopped the collection.
        [[nodiscard]] Trap trap() const noexcept { return _trap; }

      private:
        Store* _store;
        Trap _trap { TrapCode::Interrupted };
    };

    ExceptionSpace _exceptions;
    StoreRoots _storeRoots;
    garbagecollection::ValueSpanRoots _pending;
    StorePoll _poll;
    garbagecollection::CollectionContext _context;
};

std::expected<void, Trap> Store::collectWith(garbagecollection::CollectionCause cause,
                                             std::span<Value> pending,
                                             uint64_t pendingBytes)
{
    requireUnobserved();
    Require(!_collector->isPaused());
    adoptInlineAllocations();
    auto collection = Collection { *this, pending, pendingBytes };
    // A collection starts with no exception reached; a resumed one keeps what its earlier slices reached.
    _exceptionMarks.assign(_exceptions.size(), 0);
    auto const collected = _collector->collect(cause, collection.context());
    rereadCollectionSchedule();
    if (collected)
        recordCompletedCollection(cause);
    else if (_collector->isPaused())
        _pausedCause = cause;
    Require(_pausedCause.has_value() == _collector->isPaused());
    _rootSources.setUnregistering(_pausedCause ? garbagecollection::Unregistering::TailOnly
                                               : garbagecollection::Unregistering::Any);
    // After the trigger learned of it: the limit reads what the trigger has left.
    publishHeapView(HeapRegion::Moved);
    return collection.outcome(collected);
}

void Store::rereadCollectionSchedule() noexcept
{
    _collectionSchedule = _collector->traits().schedule;
}

void Store::recordCompletedCollection(garbagecollection::CollectionCause cause) noexcept
{
    ++_completedCollections;
    _trigger.recordCollection(cause, _heap.usedBytes());
}

std::expected<void, Trap> Store::resumePausedCollection(garbagecollection::PollMode mode)
{
    Require(_pausedCause.has_value() && _collector->isPaused());
    requireUnobserved();
    auto collection = Collection { *this, {}, 0 };
    auto const resumed = _collector->resumeCollection(collection.context(), mode);
    rereadCollectionSchedule();
    if (resumed)
        recordCompletedCollection(*_pausedCause);
    if (!_collector->isPaused())
    {
        _pausedCause.reset();
        _rootSources.setUnregistering(garbagecollection::Unregistering::Any);
    }
    publishHeapView(HeapRegion::Moved);
    return collection.outcome(resumed);
}

std::expected<void, Trap> Store::stressSafepoint(std::span<Value> pending)
{
    if (_collectionSchedule != garbagecollection::CollectionSchedule::EverySafepoint)
        return {};
    return collectWith(garbagecollection::CollectionCause::Stress, pending, 0);
}

std::expected<void, Trap> Store::collect(garbagecollection::CollectionCause cause)
{
    return collectWith(cause, {}, 0);
}

void Store::publishHeapView(HeapRegion region) noexcept
{
    auto const start = _heap.activeHalfStart();
    auto const bump = uint64_t { _heap.bumpOffset() };
    _gcHeapView.base = _heap.bound() == 0 ? nullptr : _heap.base() - std::ptrdiff_t { start };
    _gcHeapView.activeHalfStart = start;
    _gcHeapView.bound = _heap.bound();
    _gcHeapView.bump = bump;
    _gcHeapView.displays = _displayEntries.data();
    // Past the bump pointer only what this publish zeroed, or an earlier one of the same region did, is known
    // zero: the store's own allocations write their bytes below the bump pointer they leave.
    if (region == HeapRegion::Moved || _zeroedEnd < bump)
        _zeroedEnd = bump;
    // Generated code allocates inline only where the runtime's allocation would neither collect nor poll
    // anything but its own charge (D5): never under a collector that collects at every safepoint, nor while
    // a collection is in progress, and never past the bytes the trigger has left.
    auto limit = bump;
    if (_inlineAllocation == InlineAllocation::Open
        && _heap.phase() == garbagecollection::HeapPhase::Allocating && !_collector->isPaused()
        && _collector->traits().schedule == garbagecollection::CollectionSchedule::Trigger)
    {
        auto const room = std::min({ uint64_t { start } + _heap.bound() - bump,
                                     _trigger.bytesUntilDue(),
                                     InlineAllocationWindowBytes });
        limit = bump + (room & ~uint64_t { garbagecollection::ObjectAlignment - 1 });
        // Zeroed ahead: what is zero already, or twice the zeroed memory allocated since the last publish, so
        // that a run of runtime allocations that write their objects themselves zeroes little for nothing.
        auto const wanted = std::max(InlineAllocationMinimumWindowBytes, 2 * _zeroDemandSincePublish);
        limit = std::min(limit, std::max(_zeroedEnd, bump + wanted));
    }
    _zeroDemandSincePublish = 0;
    if (limit > _zeroedEnd)
    {
        std::memset(_heap.base() + (_zeroedEnd - start), 0, static_cast<std::size_t>(limit - _zeroedEnd));
        _zeroedEnd = limit;
    }
    _gcHeapView.limit = limit;
}

GcHeapView const& Store::lendHeapViewToGeneratedCode() noexcept
{
    if (_inlineAllocation == InlineAllocation::Closed)
    {
        _inlineAllocation = InlineAllocation::Open;
        // Nothing allocated inline yet, so nothing to adopt: the window opens past the heap's bump pointer.
        publishHeapView(HeapRegion::Kept);
    }
    return _gcHeapView;
}

void Store::adoptInlineAllocations() noexcept
{
    auto const bump = _gcHeapView.bump;
    auto const heapBump = uint64_t { _heap.bumpOffset() };
    if (bump == heapBump)
        return;
    // Generated code advances the bump pointer up to the limit, never past it, nor back.
    ISOLINE_INVARIANT(bump > heapBump && bump <= _gcHeapView.limit);
    _heap.adoptBump(static_cast<garbagecollection::HeapOffset>(bump));
    _trigger.recordAllocation(bump - heapBump);
    _inlineAllocatedBytes += bump - heapBump;
    _zeroDemandSincePublish += bump - heapBump;
}

std::optional<garbagecollection::HeapOffset> Store::bumpOrGrow(uint64_t bytes)
{
    auto region = HeapRegion::Kept;
    // Every collection and growth published the heap as moved, so _zeroedEnd is this half's: the bytes the
    // bump takes below it are zero, written by nothing since that publish zeroed them.
    auto const zeroedEnd = _zeroedEnd;
    auto offset = _heap.tryBump(bytes);
    if (!offset && _heap.grow(bytes))
    {
        region = HeapRegion::Moved;
        offset = _heap.tryBump(bytes);
    }
    _reservationZeroedEnd = region == HeapRegion::Kept ? zeroedEnd : 0;
    publishHeapView(region);
    return offset;
}

std::expected<garbagecollection::HeapOffset, Trap> Store::reserveObject(uint64_t bytes,
                                                                        std::span<Value> pending,
                                                                        WindowDemand demand)
{
    requireUnobserved();
    Require(!isCollectionPaused());
    adoptInlineAllocations();
    if (demand == WindowDemand::Counted)
        _zeroDemandSincePublish += bytes;
    // The pending values are rooted as a span of their own (RootCategory::Pending): a view over a registered
    // source's cells would be reported twice, its object forwarded once and the other report's view left
    // stale (D18).
    Require(!_rootSources.holdsCellIn(std::as_bytes(pending)));
    // Outside an invocation (a host's allocation) there is no budget to poll against, as at a collection.
    if (isInvoking())
    {
        if (auto const polled = poll(PollSite::Allocation, bytes); !polled)
            return std::unexpected { polled.error() };
    }
    if (auto const stressed = stressSafepoint(pending); !stressed)
        return std::unexpected { stressed.error() };
    // The trigger is read before the bump, so that a stress run, whose collections empty the heap of
    // garbage, meets the real collections a plain run does (D5).
    if (_trigger.isDue())
    {
        if (auto const collected = collectWith(garbagecollection::CollectionCause::HeapFull, pending, bytes);
            !collected)
            return std::unexpected { collected.error() };
    }
    auto offset = bumpOrGrow(bytes);
    if (!offset)
    {
        if (auto const collected = collectWith(garbagecollection::CollectionCause::HeapFull, pending, bytes);
            !collected)
            return std::unexpected { collected.error() };
        offset = bumpOrGrow(bytes);
    }
    if (!offset)
        return std::unexpected { Trap { TrapCode::AllocationLimitExceeded } };
    _trigger.recordAllocation(bytes);
    return *offset;
}

std::optional<TypeId> Store::objectTypeAt(garbagecollection::HeapOffset offset) const noexcept
{
    auto const first = uint64_t { _heap.activeHalfStart() } + _heap.gapBytes();
    if (offset % garbagecollection::ObjectHeaderBytes != 0 || !_heap.isInToSpace(offset) || offset < first
        || uint64_t { offset } + garbagecollection::ObjectHeaderBytes > _heap.bumpOffset())
        return std::nullopt;
    auto type = TypeId {};
    std::memcpy(&type, _heap.at(offset) + garbagecollection::ObjectTypeIdOffset, sizeof(type));
    if (type >= _types.size())
        return std::nullopt;
    return type;
}

std::byte* Store::objectAt(garbagecollection::HeapOffset object) noexcept
{
    ISOLINE_PRECONDITION(!isCollectionPaused() && objectTypeAt(object).has_value());
    return _heap.at(object);
}

std::expected<Ref, Trap> Store::allocateStruct(TypeId type, std::span<Value> fields)
{
    Require(type < _types.size());
    auto const* const structType = std::get_if<binary::StructType>(&_types[type]->composite);
    Require(structType != nullptr && fields.size() == structType->fields.size());
    auto const& layout = *_layouts[type];
    auto const offset = reserveObject(layout.fixedBytes, fields, WindowDemand::Counted);
    if (!offset)
        return std::unexpected { offset.error() };
    auto* const object = _heap.at(*offset);
    std::memset(object, 0, layout.fixedBytes);
    std::memcpy(object + garbagecollection::ObjectTypeIdOffset, &type, sizeof(type));
    for (auto const [index, field]: core::views::enumerate(structType->fields))
        writeStored(object + layout.fieldOffsets[index],
                    garbagecollection::storageKindOf(field.storage),
                    fields[index]);
    return Ref { .kind = RefKind::Struct,
                 .heap = { .kind = binary::AbstractHeapType::Any },
                 .address = *offset };
}

std::expected<Ref, Trap> Store::allocateDefaultStruct(TypeId type)
{
    Require(type < _types.size());
    auto const* const structType = std::get_if<binary::StructType>(&_types[type]->composite);
    Require(structType != nullptr);
    auto const& layout = *_layouts[type];
    auto const offset = reserveObject(layout.fixedBytes, {}, WindowDemand::Counted);
    if (!offset)
        return std::unexpected { offset.error() };
    auto* const object = _heap.at(*offset);
    std::memset(object, 0, layout.fixedBytes);
    std::memcpy(object + garbagecollection::ObjectTypeIdOffset, &type, sizeof(type));
    // Zero is every numeric default; a reference's null has a word of its own.
    for (auto const [index, field]: core::views::enumerate(structType->fields))
        if (garbagecollection::storageKindOf(field.storage) == garbagecollection::StorageKind::Ref)
            writeStored(object + layout.fieldOffsets[index],
                        garbagecollection::StorageKind::Ref,
                        defaultValue(binary::unpackedType(field.storage), StoreKinds { this }));
    return Ref { .kind = RefKind::Struct,
                 .heap = { .kind = binary::AbstractHeapType::Any },
                 .address = *offset };
}

std::expected<Ref, Trap> Store::allocateArray(TypeId type,
                                              uint32_t length,
                                              ArrayInit const& init,
                                              std::span<Value> pending)
{
    auto const reservation = arrayReservationOf(type, length, init, pending.size());
    auto const offset = reserveObject(reservation.bytes, pending, reservation.demand);
    if (!offset)
        return std::unexpected { offset.error() };
    initializeArray(*offset, type, length, init, pending);
    return Ref { .kind = RefKind::Array,
                 .heap = { .kind = binary::AbstractHeapType::Any },
                 .address = *offset };
}

Store::ArrayReservation Store::arrayReservationOf(TypeId type,
                                                  uint32_t length,
                                                  ArrayInit const& init,
                                                  std::size_t pendingValues) const
{
    Require(type < _types.size());
    auto const* const arrayType = std::get_if<binary::ArrayType>(&_types[type]->composite);
    Require(arrayType != nullptr);
    auto const& layout = *_layouts[type];
    auto const elementBytes = uint64_t { layout.elementBytes } * length;
    switch (init.fill)
    {
        case ArrayFill::Default: Require(pendingValues == 0); break;
        case ArrayFill::Repeat: Require(pendingValues == 1); break;
        case ArrayFill::Each: Require(pendingValues == length); break;
        case ArrayFill::Bytes: Require(pendingValues == 0 && init.bytes.size() == elementBytes); break;
    }
    // A default array, or one short enough for generated code's fill, is what an inline allocation takes.
    return ArrayReservation { .bytes = garbagecollection::arrayBytes(layout, length),
                              .demand = init.fill == ArrayFill::Default || length <= InlineFillElements
                                            ? WindowDemand::Counted
                                            : WindowDemand::None };
}

void Store::initializeArray(garbagecollection::HeapOffset offset,
                            TypeId type,
                            uint32_t length,
                            ArrayInit const& init,
                            std::span<Value const> pending)
{
    auto const* const arrayType = std::get_if<binary::ArrayType>(&_types[type]->composite);
    auto const& layout = *_layouts[type];
    auto const elementBytes = uint64_t { layout.elementBytes } * length;
    auto const bytes = garbagecollection::arrayBytes(layout, length);
    auto* const object = _heap.at(offset);
    // The bytes the inline window's publish zeroed ahead of the bump pointer are zero still: only the rest.
    auto const zeroed = std::min(std::max(_reservationZeroedEnd, uint64_t { offset }) - offset, bytes);
    auto const zero = [&](uint64_t from, uint64_t to) {
        from = std::max(from, zeroed);
        if (from < to)
            std::memset(object + from, 0, static_cast<std::size_t>(to - from));
    };
    // A fill that writes every element leaves only the header and the padding past the elements to zero:
    // nothing runs between the reservation and the fill, so no reader ever sees the bytes in between.
    if (init.fill == ArrayFill::Default)
        zero(0, bytes);
    else
    {
        zero(0, layout.fixedBytes);
        zero(layout.fixedBytes + elementBytes, bytes);
    }
    std::memcpy(object + garbagecollection::ObjectTypeIdOffset, &type, sizeof(type));
    std::memcpy(object + garbagecollection::ArrayLengthOffset, &length, sizeof(length));
    auto* const elements = object + layout.fixedBytes;
    auto const kind = layout.elementKind;
    switch (init.fill)
    {
        case ArrayFill::Default: {
            // Zero is every numeric default; a reference's null has a word of its own.
            if (kind != garbagecollection::StorageKind::Ref)
                break;
            auto const null =
                defaultValue(binary::unpackedType(arrayType->element.storage), StoreKinds { this });
            for (auto const index: std::views::iota(uint32_t { 0 }, length))
                writeStored(elements + (uint64_t { index } * layout.elementBytes), kind, null);
            break;
        }
        case ArrayFill::Repeat: {
            if (length == 0)
                break;
            // The first element written, its bytes then doubled into the rest.
            writeStored(elements, kind, pending.front());
            auto filled = uint64_t { layout.elementBytes };
            while (filled < elementBytes)
            {
                auto const chunk = std::min(filled, elementBytes - filled);
                std::memcpy(elements + filled, elements, static_cast<std::size_t>(chunk));
                filled += chunk;
            }
            break;
        }
        case ArrayFill::Each:
            for (auto const index: std::views::iota(uint32_t { 0 }, length))
                writeStored(elements + (uint64_t { index } * layout.elementBytes), kind, pending[index]);
            break;
        case ArrayFill::Bytes:
            if (!init.bytes.empty())
                std::memcpy(elements, init.bytes.data(), init.bytes.size());
            break;
    }
}

uint32_t Store::addModuleInstance(ModuleInstance instance, uint64_t ownBytes)
{
    requireUnobserved();
    Require(_moduleInstances.size() < _limits.maxInstances);
    // A function's frame cost comes from its validated module's frame shapes, so only an instance of
    // no code may lack one.
    Require(instance.validated != nullptr || instance.module == nullptr || instance.module->code.empty());
    _ownInstanceBytes += ownBytes;
    return append(_moduleInstances, std::move(instance));
}

StoreRecords Store::records() const noexcept
{
    return StoreRecords { .functions = _functions.size(),
                          .tables = _tables.size(),
                          .memories = _memories.size(),
                          .globals = _globals.size(),
                          .tags = _tags.size(),
                          .types = _types.size(),
                          .typeUnits = _typeUnits };
}

uint64_t Store::instanceBytesLeft() const noexcept
{
    return _limits.maxInstanceBytes - std::min(_limits.maxInstanceBytes, used(Limit::InstanceBytes));
}

std::expected<void, LimitExceeded> Store::chargeInstanceBytes(uint64_t bytes) noexcept
{
    if (bytes > instanceBytesLeft())
        return std::unexpected { LimitExceeded { .limit = Limit::InstanceBytes } };
    _ownInstanceBytes += bytes;
    return {};
}

std::expected<void, LimitExceeded> Store::checkInstanceDemand(InstanceDemand const& demand) const
{
    struct Claim
    {
        Limit limit;     ///< The limit it is checked against.
        uint64_t demand; ///< What the instance will add.
    };
    // In Limit order, so that the first limit a demand exceeds is the one reported.
    auto const claims = std::to_array<Claim>({
        { .limit = Limit::MemoryBytes, .demand = demand.memoryBytes },
        { .limit = Limit::TableElements, .demand = demand.tableElements },
        { .limit = Limit::Memories, .demand = demand.memories },
        { .limit = Limit::Tables, .demand = demand.tables },
        { .limit = Limit::Instances, .demand = 1 },
        { .limit = Limit::Types, .demand = demand.typeUnits },
        { .limit = Limit::Tags, .demand = demand.tags },
        { .limit = Limit::Functions, .demand = demand.functions },
        { .limit = Limit::InstanceBytes,
          .demand = demand.ownBytes
                    + recordBytes(StoreRecords { .functions = demand.functions,
                                                 .tables = demand.tables,
                                                 .memories = demand.memories,
                                                 .globals = demand.globals,
                                                 .tags = demand.tags,
                                                 .types = demand.types,
                                                 .typeUnits = demand.typeUnits }) },
    });
    for (auto const& claim: claims)
    {
        // Every running total but the instances' bytes, which an embedder's own entities add to unrefused, is
        // charged within its limit.
        auto const limit = limitValue(_limits, claim.limit);
        if (claim.demand > limit - std::min(limit, used(claim.limit)))
            return std::unexpected { LimitExceeded { .limit = claim.limit } };
    }
    return {};
}

bool Store::providesGuardPageLayout(MemAddr address, binary::MemoryType const& type) const noexcept
{
    auto const& instance = memory(address);
    auto const requirements = memoryRequirementsFor(_guardPageLayout, type);
    if (auto const& shared = instance.shared(); shared != nullptr)
        return provides(*shared, requirements);
    return provides(instance.storage(), requirements);
}

uint64_t Store::used(Limit limit) const noexcept
{
    struct Usage
    {
        Limit limit;                                   ///< The limit; equal to the row's index.
        uint64_t (*held)(Store const& store) noexcept; ///< What the store holds of it.
    };
    // One row per Limit; the call depth is counted by the executor, not held here, nor are the GC heap's
    // bytes and the host's roots, which no instantiation claims.
    static constexpr auto Usages = std::to_array<Usage>({
        { .limit = Limit::CallDepth, .held = [](Store const&) noexcept -> uint64_t { return 0; } },
        { .limit = Limit::StackValues,
          .held = [](Store const& store) noexcept -> uint64_t { return store._chargedStackValues; } },
        { .limit = Limit::NestedInvocations,
          .held = [](Store const& store) noexcept -> uint64_t { return store._context->_invocationDepth; } },
        { .limit = Limit::MemoryBytes,
          .held = [](Store const& store) noexcept -> uint64_t { return store._memoryBytes; } },
        { .limit = Limit::TableElements,
          .held = [](Store const& store) noexcept -> uint64_t { return store._tableElements; } },
        { .limit = Limit::Memories,
          .held = [](Store const& store) noexcept -> uint64_t { return store._memories.size(); } },
        { .limit = Limit::Tables,
          .held = [](Store const& store) noexcept -> uint64_t { return store._tables.size(); } },
        { .limit = Limit::Instances,
          .held = [](Store const& store) noexcept -> uint64_t { return store._moduleInstances.size(); } },
        { .limit = Limit::Exceptions,
          .held = [](Store const& store) noexcept -> uint64_t { return store.liveExceptions(); } },
        { .limit = Limit::ExceptionValues,
          .held = [](Store const& store) noexcept -> uint64_t { return store._exceptionValues; } },
        { .limit = Limit::Types,
          .held = [](Store const& store) noexcept -> uint64_t { return store._typeUnits; } },
        { .limit = Limit::Tags,
          .held = [](Store const& store) noexcept -> uint64_t { return store._tags.size(); } },
        { .limit = Limit::Steps,
          .held = [](Store const& store) noexcept -> uint64_t { return store._steps; } },
        { .limit = Limit::Functions,
          .held = [](Store const& store) noexcept -> uint64_t { return store._functions.size(); } },
        // The GC heap is charged by its own reservations (garbagecollection::Heap), never by a claim.
        { .limit = Limit::GcHeapBytes, .held = [](Store const&) noexcept -> uint64_t { return 0; } },
        // The host's roots are counted by the root table (D9), never by a claim.
        { .limit = Limit::HostRoots,
          .held = [](Store const& store) noexcept -> uint64_t { return store._hostRoots.used(); } },
        { .limit = Limit::InstanceBytes,
          .held = [](Store const& store) noexcept -> uint64_t {
              return store._ownInstanceBytes + recordBytes(store.records());
          } },
    });
    static_assert(meta::firstMisplacedRow<LastLimit>(Usages, &Usage::limit) == meta::NoMisplacedRow,
                  "Usages must hold one row per Limit, at the index of its enumerator");
    return Usages[static_cast<std::size_t>(limit)].held(*this);
}

Store::~Store()
{
    // A store is destroyed on the thread's own stack, never on a fiber's (P12 D6), and with no invocation
    // suspended on one: a fiber's context the store does not run on still counts.
    ISOLINE_PRECONDITION(_context == &_threadContext);
    ISOLINE_PRECONDITION(_contextsAway == 0);
    ISOLINE_PRECONDITION(!isInvocationHeld());
    _threadContext._use = ExecutionContext::Use::Idle;
}

void Store::abandonHeldInvocations() noexcept
{
    // A store destroyed while a call runs is a programmer error, never a silent abandon.
    ISOLINE_PRECONDITION(_context == &_threadContext);
    ISOLINE_PRECONDITION(_threadContext._invocationDepth == 0);
    _threadContext._heldDepth.reset();
    _stepsHeld = StepsHeld::No;
}

ExecutionContext& Store::switchExecutionContext(ExecutionContext& next) noexcept
{
    requireUnobserved();
    // A fiber switches only in a host call, which settled the budget (P12 D6): an unsettled one would leave
    // the lent counts of one stack's generated code to another's.
    ISOLINE_PRECONDITION(_frameAdmission.budget == BudgetState::Settled);
    ISOLINE_PRECONDITION(next._store == this);
    ISOLINE_PRECONDITION(next._use == ExecutionContext::Use::Idle);
    // A fiber resumed inside a guest call charges the running host entry's budget, as each of its new
    // invocations does (InvocationScope::enter()): never a finished entry's, nor none.
    ISOLINE_PRECONDITION(&next == &_threadContext || next._invocationDepth == 0 || isStepBudgetRunning());
    auto& previous = *_context;
    if (previous.hasInvocations())
        ++_contextsAway;
    if (next.hasInvocations())
        --_contextsAway;
    previous._use = ExecutionContext::Use::Idle;
    next._use = ExecutionContext::Use::Current;
    next._nestingLimit = nestingLimitOf(_limits, next);
    _context = &next;
    return previous;
}

std::expected<void, Trap> Store::poll(PollSite site, uint64_t bytes) noexcept
{
    requireUnobserved();
    ISOLINE_PRECONDITION(_context->_invocationDepth > 0 || isInvocationHeld());
    ISOLINE_PRECONDITION(_frameAdmission.budget == BudgetState::Settled);
    if (_pollObserver != nullptr)
    {
        // The observer must not change the store (IPollObserver), as at poll().
        _frameAdmission.observation = PollObservation::Observing;
        _pollObserver->onPoll(site);
        _frameAdmission.observation = PollObservation::Idle;
    }
    if (_interrupt->state() == InterruptState::Interrupted)
        return trap(TrapCode::Interrupted);
    auto const steps = stepsCharged(PollSiteTable[static_cast<std::size_t>(site)].charge, bytes);
    if (steps > _limits.maxSteps - std::min(_steps, _limits.maxSteps))
        return trap(TrapCode::StepLimitExceeded);
    _steps += steps;
    return {};
}

uint32_t Store::hostCallsInProgress() const noexcept
{
    return _hostCalls;
}

std::size_t Store::exceptionRootHolders() const noexcept
{
    return _rootSources.size();
}

std::size_t Store::moduleInstanceCount() const noexcept
{
    return _moduleInstances.size();
}

bool Store::isLiveException(ExnAddr address) const noexcept
{
    return address < _exceptions.size() && _exceptions[address].slot != ExceptionSlot::Free;
}

std::size_t Store::memoryCount() const noexcept
{
    return _memories.size();
}

std::size_t Store::tableCount() const noexcept
{
    return _tables.size();
}

void Store::releaseTrailing(TableAddr firstTable, MemAddr firstMemory) noexcept
{
    requireUnobserved();
    ISOLINE_PRECONDITION(firstTable <= _tables.size() && firstMemory <= _memories.size());
    for (auto const address: std::views::iota(firstTable, static_cast<TableAddr>(_tables.size())))
        _tableElements -= _tables[address].size();
    _tables.truncate(firstTable);
    for (auto const address: std::views::iota(firstMemory, static_cast<MemAddr>(_memories.size())))
        _memoryBytes -= _memories[address].chargedBytes();
    _memories.truncate(firstMemory);
}

TableInstance const& Store::table(TableAddr address) const
{
    return at(_tables, address);
}

TableInstance& Store::table(TableAddr address)
{
    return at(_tables, address);
}

TagInstance const& Store::tag(TagAddr address) const
{
    return at(_tags, address);
}

ExceptionInstance const& Store::exception(ExnAddr address) const
{
    Require(isLiveException(address));
    return _exceptions[address].instance;
}

ForwarderBinding Store::bindForwarder(uint32_t instance, uint32_t function)
{
    auto& importer = moduleInstance(instance);
    Require(importer.module != nullptr
            && function < importer.module->importedCount(binary::ExternKind::Func));
    auto const& bound = this->function(importer.functions[function]);
    if (bound.isHost())
        return ForwarderBinding::NotForwarder;
    auto const& owner = moduleInstance(bound.moduleInstance);
    auto const forwarder = forwarderOf(*owner.module, bound.codeIndex);
    if (!forwarder)
        return ForwarderBinding::NotForwarder;
    auto const& forwarded = table(owner.tables[forwarder->table]);
    if (forwarder->element >= forwarded.size() || forwarded.element(forwarder->element).kind == RefKind::Null)
        return ForwarderBinding::Unfilled;
    // The check call_indirect makes, and the import's own: the function stays of the type it was bound at.
    auto const target = forwarded.element(forwarder->element).address;
    auto const typeId = this->function(target).typeId;
    if (typeId != owner.types[forwarder->typeIndex] || typeId != bound.typeId)
        return ForwarderBinding::TypeMismatch;
    importer.functions[function] = target;
    return ForwarderBinding::Bound;
}

std::expected<uint64_t, Refusal> Store::growMemory(MemAddr address, uint64_t deltaPages)
{
    requireUnobserved();
    auto& instance = memory(address);
    if (auto const& shared = instance.shared(); shared != nullptr)
    {
        auto const grown = shared->grow(deltaPages);
        if (!grown)
            _context->_growthRecord.recordMemory(grown.error());
        return grown;
    }
    auto const pageBytes = binary::pageSize(instance.type);
    auto const oldPages = uint64_t { instance.bytes().size() / pageBytes };
    // Growing by nothing always succeeds and changes nothing, so neither the storage nor the embedder
    // is asked, and nothing is recorded.
    if (deltaPages == 0)
        return oldPages;
    auto const grown =
        charge(oldPages,
               deltaPages,
               pageLimit(instance.type),
               Budget { .total = _memoryBytes, .limit = _limits.maxMemoryBytes, .unitCost = pageBytes })
            .and_then([&](uint64_t added) {
                return instance.grow((oldPages + deltaPages) * pageBytes)
                    .transform_error([](Refusal refusal) { return embedderRefusal(refusal, GrowRefusals); })
                    .transform([&] {
                        _memoryBytes += added;
                        ++_memoryGeneration;
                        return oldPages;
                    });
            });
    if (!grown)
        _context->_growthRecord.recordMemory(grown.error());
    else
        // The memory's contract, not the guest's (ILinearMemory::guardBytes()): what the code relies on
        // must hold after every grow. Checked after the fact, since a grown memory cannot shrink back.
        Require(provides(*instance._memory, memoryRequirementsFor(_guardPageLayout, instance.type)));
    return grown;
}

uint64_t const* Store::memoryGenerationAddress() const noexcept
{
    return &_memoryGeneration;
}

std::expected<uint64_t, Refusal> Store::growTable(TableAddr address, uint64_t delta, Ref init)
{
    requireUnobserved();
    auto& instance = table(address);
    auto const oldSize = uint64_t { instance.size() };
    auto const grown =
        growElements(instance._slots,
                     delta,
                     slotLimit(instance.type),
                     slotOf(init),
                     Budget { .total = _tableElements, .limit = _limits.maxTableElements, .unitCost = 1 })
            .transform([oldSize] { return oldSize; });
    // A refused grow leaves the slots as they were; the view is refreshed whatever the outcome, from
    // where they are.
    instance.refreshView();
    if (!grown)
        _context->_growthRecord.recordTable(grown.error());
    return grown;
}

// uncovered-begin(frame-refused)
void Store::refuseFrame() const noexcept
{
    requireUnobserved();
    ISOLINE_PRECONDITION(_frameAdmission.budget == BudgetState::Settled);
    // Not reached: FrameAdmission's word is zero exactly when both states are.
    std::abort();
}
// uncovered-end(frame-refused)

// The current context is loaded once. The floating-point scope pins on every context: on a fiber's, the host
// code running there may have changed the environment since the switch onto it pinned it. The pin comes last,
// so that nothing is left to do after its call.
InvocationScope::InvocationScope(Store& store) noexcept:
    _store { &store }, _context { &enter() }, _floatEnvironment { *store._roundingMode }
{
}

inline ExecutionContext& InvocationScope::enter() noexcept
{
    auto& context = *_store->_context;
    // Invoking re-enters the guest, which may grow a memory: never from a poll observer.
    _store->requireUnobserved();
    ISOLINE_PRECONDITION(context.admitsInvocation());
    // The outermost invocation on the thread's own stack starts a fresh budget, unless a held one
    // (SharedInvocationScope) began it; nested ones share it. A fiber's invocations charge the budget of the
    // host entry that resumed the fiber, which must be running (P12 D6).
    if (&context != &_store->_threadContext)
        ISOLINE_PRECONDITION(_store->isStepBudgetRunning());
    else if (context._invocationDepth == 0 && !_store->isStepBudgetHeld())
        _store->_steps = 0;
    ++context._invocationDepth;
    return context;
}

SharedInvocationScope::SharedInvocationScope(SharedInvocationScope&& other) noexcept:
    _store { other._store },
    _context { other._context },
    _role { std::exchange(other._role, Role::Joins) },
    _depth { other._depth },
    _outerDepth { other._outerDepth },
    _outer { other._outer }
{
}

void SharedInvocationScope::abandon() noexcept
{
    _role = Role::Joins;
}

GrowthRecord const& SharedInvocationScope::refusedGrowth() const noexcept
{
    return _context->_growthRecord;
}

StepBudgetScope::StepBudgetScope(Store& store, uint64_t steps) noexcept:
    _store { &store }, _taken { store._steps }
{
    ISOLINE_PRECONDITION(store.isStepBudgetRunning());
    ISOLINE_PRECONDITION(store.budgetState() == BudgetState::Settled);
    // Every engine counts down from the limit (PollGate::reload()), so a smaller budget is one partly used.
    store._steps = store._limits.maxSteps - std::min(steps, store._limits.maxSteps);
}

StepBudgetScope::~StepBudgetScope()
{
    ISOLINE_PRECONDITION(_store->budgetState() == BudgetState::Settled);
    _store->_steps = _taken;
}

HostCallScope::HostCallScope(Store& store, HostOrigin origin) noexcept: _store { &store }, _origin { origin }
{
    if (_origin == HostOrigin::Embedder)
        ++_store->_hostCalls;
}

HostCallScope::~HostCallScope()
{
    if (_origin == HostOrigin::Embedder)
        --_store->_hostCalls;
    establishFloatDefaults(*_store->_roundingMode);
}

} // namespace isoline::runtime
