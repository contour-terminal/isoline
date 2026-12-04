// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/Store.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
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
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheck.hpp>
#include <isoline/runtime/ValueWords.hpp>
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

    /// Grows @p elements by @p delta slots holding @p fill (a null as its hierarchy's bottom), and charges
    /// them to @p budget; leaves both unchanged on a refusal.
    /// @return Nothing, or why it was refused: TypeMaximum past @p limit, Limit past the budget,
    ///         HostMemory when allocation fails.
    [[nodiscard]] std::expected<void, Refusal> growElements(
        std::vector<Ref>& elements, uint64_t delta, uint64_t limit, Ref fill, Budget budget)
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

    /// Records @p refusal in @p slot unless the scope recorded one of its kind already.
    void recordFirst(std::optional<Refusal>& slot, Refusal refusal) noexcept
    {
        if (!slot)
            slot = refusal;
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

    /// @p memory's bytes as generated code reads them. Precondition (checked): @p memory is not null.
    [[nodiscard]] MemoryView viewOf(ILinearMemory* memory) noexcept
    {
        ISOLINE_PRECONDITION(memory != nullptr);
        auto const bytes = memory->bytes();
        return MemoryView { .base = bytes.data(), .bytes = bytes.size() };
    }

    /// @p elements as generated code reads them.
    [[nodiscard]] TableView viewOf(std::vector<Ref>& elements) noexcept
    {
        return TableView { .data = elements.data(), .size = elements.size() };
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
}

std::expected<void, Refusal> MemoryInstance::grow(uint64_t newBytes) noexcept
{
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

TableInstance::TableInstance(binary::TableType type, std::vector<Ref> elements) noexcept:
    type { type }, _elements { std::move(elements) }, _view { viewOf(_elements) }
{
}

TableInstance::TableInstance(TableInstance&& other) noexcept:
    type { other.type }, _elements { std::move(other._elements) }, _view { viewOf(_elements) }
{
    other.refreshView();
}

TableInstance& TableInstance::operator=(TableInstance&& other) noexcept
{
    type = other.type;
    _elements = std::move(other._elements);
    refreshView();
    other.refreshView();
    return *this;
}

void TableInstance::refreshView() noexcept
{
    _view = viewOf(_elements);
}

Store::Store(StoreLimits limits, StoreServices services):
    _allocator { &services.allocator },
    _requiredGuardBytes { services.requiredGuardBytes },
    _pollObserver { services.pollObserver },
    _roundingMode { services.roundingMode },
    _interrupter { std::make_shared<Interrupter>() },
    _interrupt { _interrupter.get() },
    _limits { limits },
    _heap { requireHeapMemory(services.heapMemory), checkedGcHeapBytes() },
    _collector { requireCollectorFactory(services.collector)() },
    _growthRecord {},
    _dispatchRows { services.dispatchRows }
{
    Require(_roundingMode != nullptr);
    Require(_collector != nullptr);
    // A host root's slot index has 20 bits (D9).
    Require(_limits.maxHostRoots <= MaxHostRoots);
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
    // Reserved above: these cannot fail.
    for (auto const& type: entry->second.types)
        _types.push_back(&type);
    for (auto const& layout: entry->second.layouts)
        _layouts.push_back(layout ? &*layout : nullptr);
    _typeUnits += units;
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

std::expected<FuncAddr, LimitExceeded> Store::addHostFunction(binary::FuncType type,
                                                              std::shared_ptr<IHostFunction> function)
{
    requireUnobserved();
    Require(function != nullptr);
    auto const ofItsOwn = binary::SubType { .composite = std::move(type) };
    auto const typeId = internRecursionGroup(std::span(&ofItsOwn, 1));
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

FuncAddr Store::addFunction(FunctionInstance function)
{
    requireUnobserved();
    if (_dispatchRows == DispatchRows::Omitted)
        return append(_functions, std::move(function));
    // The chunk comes first, so that running out of memory for it adds no function without a row.
    auto const rows = _dispatchView.rows;
    if (rows / DispatchChunkRows == _dispatchChunks.size())
    {
        _dispatchChunkRows.reserve(_dispatchChunks.size() + 1);
        _dispatchChunks.push_back(std::make_unique<std::array<FunctionDispatch, DispatchChunkRows>>());
        _dispatchChunkRows.push_back(_dispatchChunks.back()->data());
        _dispatchView.chunks = _dispatchChunkRows.data();
    }
    auto const typeId = function.typeId;
    auto const address = append(_functions, std::move(function));
    _dispatchChunkRows[address / DispatchChunkRows][address % DispatchChunkRows] =
        FunctionDispatch { .code = nullptr, .context = nullptr, .typeId = typeId };
    _dispatchView.rows = address + 1;
    return address;
}

void Store::bindDispatch(FuncAddr address,
                         uint32_t moduleInstance,
                         void const* code,
                         void const* context) noexcept
{
    requireUnobserved();
    ISOLINE_PRECONDITION(_dispatchRows == DispatchRows::Kept);
    ISOLINE_PRECONDITION(address < _dispatchView.rows);
    auto const& functions = _functions;
    ISOLINE_PRECONDITION(!functions[address].isHost());
    ISOLINE_PRECONDITION(functions[address].moduleInstance == moduleInstance);
    auto& row = _dispatchChunkRows[address / DispatchChunkRows][address % DispatchChunkRows];
    row.code = code;
    row.context = context;
}

std::expected<TableAddr, AllocationError> Store::addTable(binary::TableType type, Ref init)
{
    requireUnobserved();
    if (_tables.size() >= _limits.maxTables)
        return std::unexpected { LimitExceeded { .limit = Limit::Tables } };
    auto elements = std::vector<Ref> {};
    // Charged to a copy of the total, committed once the table is recorded, so that an append that
    // throws leaves no charge behind.
    auto total = _tableElements;
    // A host's null fills as its hierarchy's bottom, as every engine stores it.
    return growElements(elements,
                        type.limits.min,
                        slotLimit(type),
                        normalizedNull(init, StoreKinds { this }),
                        Budget { .total = total, .limit = _limits.maxTableElements, .unitCost = 1 })
        .transform_error(
            [](Refusal refusal) { return allocationError(refusal, ExternKind::Table, Limit::TableElements); })
        .transform([&] {
            auto const address = append(_tables, TableInstance { type, std::move(elements) });
            _tableElements = total;
            return address;
        });
}

std::expected<MemAddr, AllocationError> Store::addMemory(binary::MemoryType type)
{
    requireUnobserved();
    Require(type.pageSizeLog2 < binary::PageSizeLog2Limit);
    if (_memories.size() >= _limits.maxMemories)
        return std::unexpected { LimitExceeded { .limit = Limit::Memories } };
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
    auto const request = MemoryRequest {
        .type = type,
        .initialBytes = *initialBytes,
        .maximumBytes = std::min(pages, _limits.maxMemoryBytes / pageBytes) * pageBytes,
        .requiredGuardBytes = _requiredGuardBytes,
        .requiredTailBytes = requiredTailBytesOf(*initialBytes),
    };
    return _allocator->allocate(request)
        .transform_error([](Refusal refusal) { return embedderRefusal(refusal, AllocationRefusals); })
        .and_then([&](std::unique_ptr<ILinearMemory> memory)
                      -> std::expected<std::unique_ptr<ILinearMemory>, Refusal> {
            // The allocator's contract, not the guest's: a memory, of the size asked for.
            Require(memory != nullptr);
            Require(std::as_const(*memory).bytes().size() == request.initialBytes);
            if (memory->guardBytes() < request.requiredGuardBytes)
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
    return append(_tags, TagInstance { .typeId = typeId });
}

std::expected<ExnAddr, Trap> Store::addException(TagAddr tag, std::vector<Value> payload)
{
    requireUnobserved();
    // Every entry completes a paused collection first (D7): a guest's throw, or a host's, never meets one.
    Require(!isCollectionPaused());
    Require(tag < _tags.size());
    // A host may allocate one, so its payload is checked as host results are, references included:
    // what a handler pushes is read by the tag's params, and no forged funcref or exnref may enter.
    Require(checkValues(*this, payload, type(_tags[tag].typeId).params).has_value());
    // A host's null enters as its hierarchy's bottom, as every engine stores it.
    normalizeNulls(payload, StoreKinds { this });
    // A throw is a safepoint (D5): a stress collector collects at every one, the payload rooted.
    if (auto const stressed = stressSafepoint(payload); !stressed)
        return std::unexpected { stressed.error() };
    if (!exceptionFits(payload.size()))
    {
        // A host function's locals are no roots: under one, the caps hold as they are.
        if (_hostCalls == 0)
        {
            if (auto const collected =
                    collectWith(garbagecollection::CollectionCause::ExceptionArenaFull, payload, 0);
                !collected)
                return std::unexpected { collected.error() };
        }
        if (!exceptionFits(payload.size()))
            return trap(TrapCode::ExceptionLimitExceeded);
    }
    // The one step that may throw (bad_alloc) comes first, so that a failure changes nothing.
    auto const values = payload.size();
    auto entry = ExceptionEntry { .instance = { .tag = tag, .payload = std::move(payload) } };
    auto address = ExnAddr { 0 };
    if (_freeExceptions.empty())
        address = append(_exceptions, std::move(entry));
    else
    {
        address = _freeExceptions.back();
        _freeExceptions.pop_back();
        _exceptions[address] = std::move(entry);
    }
    _exceptionValues += values;
    return address;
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
                              .host = _host,
                              .pending = _pending },
                   .poll = _poll,
                   .pendingBytes = pendingBytes }
    {
    }

    Collection(Collection const&) = delete;
    Collection(Collection&&) = delete;
    Collection& operator=(Collection const&) = delete;
    Collection& operator=(Collection&&) = delete;
    ~Collection() = default;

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
            // Lists every Free slot highest first, so that allocations reuse the lowest address first. The
            // reservation comes first: past it, nothing may fail and lose a slot.
            auto& store = *_store;
            store._freeExceptions.reserve(store._exceptions.size());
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
                    entry = ExceptionEntry { .instance = {}, .slot = ExceptionSlot::Free };
                }
                store._freeExceptions.push_back(address);
            }
            forgetReached();
        }

        void forgetReached() noexcept override { std::ranges::fill(_store->_exceptionMarks, uint8_t { 0 }); }

      private:
        Store* _store;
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
                    && visitor.visitCells(RootEncoding::RefCell, table.elements()) == RootWalk::Stop)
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

    /// The host's handles (garbagecollection::RootCategory::Host): none until Task 13 gives hosts handles, as
    /// no collection runs under a host function until then.
    class NoHostRoots final: public garbagecollection::IRootSource
    {
      public:
        [[nodiscard]] garbagecollection::RootWalk visitRoots(
            garbagecollection::RootVisitor& /*visitor*/) override
        {
            return garbagecollection::RootWalk::Continue;
        }
    };

    /// Polls the store at PollSite::Collection, which charges no step, and keeps the trap a stopping poll
    /// returned. Outside an invocation there is no budget to poll against: a host's collection runs unpolled.
    class StorePoll final: public garbagecollection::ICollectionPoll
    {
      public:
        explicit StorePoll(Store& store) noexcept: _store { &store } {}

        [[nodiscard]] std::expected<void, garbagecollection::CollectionStop> poll() override
        {
            if (_store->_invocationDepth == 0 && !_store->isInvocationHeld())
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
    NoHostRoots _host;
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
    auto collection = Collection { *this, pending, pendingBytes };
    // A collection starts with no exception reached; a resumed one keeps what its earlier slices reached.
    _exceptionMarks.assign(_exceptions.size(), 0);
    auto const collected = _collector->collect(cause, collection.context());
    if (collected)
        recordCompletedCollection(cause);
    else if (_collector->isPaused())
        _pausedCause = cause;
    return collection.outcome(collected);
}

void Store::recordCompletedCollection(garbagecollection::CollectionCause cause) noexcept
{
    ++_completedCollections;
    _trigger.recordCollection(cause, _heap.usedBytes());
}

std::expected<void, Trap> Store::completePausedCollection(garbagecollection::PollMode mode)
{
    if (!_collector->isPaused())
        return {};
    requireUnobserved();
    auto collection = Collection { *this, {}, 0 };
    auto const resumed = _collector->resume(collection.context(), mode);
    if (resumed)
        recordCompletedCollection(_pausedCause);
    return collection.outcome(resumed);
}

std::expected<void, Trap> Store::stressSafepoint(std::span<Value> pending)
{
    if (_hostCalls != 0
        || _collector->traits().schedule != garbagecollection::CollectionSchedule::EverySafepoint)
        return {};
    return collectWith(garbagecollection::CollectionCause::Stress, pending, 0);
}

std::expected<void, Trap> Store::collect(garbagecollection::CollectionCause cause)
{
    if (_hostCalls != 0)
        return {};
    return collectWith(cause, {}, 0);
}

namespace
{
    /// Writes @p value into the field or element at @p at, stored as @p kind (D3): a packed kind keeps the
    /// i32's low bits, a reference its one-word form.
    void writeStored(std::byte* at, garbagecollection::StorageKind kind, Value const& value) noexcept
    {
        using garbagecollection::StorageKind;
        auto const write = [at](auto const bits) noexcept {
            std::memcpy(at, &bits, sizeof(bits));
        };
        switch (kind)
        {
            case StorageKind::I8: write(static_cast<uint8_t>(std::get<I32>(value).bits)); return;
            case StorageKind::I16: write(static_cast<uint16_t>(std::get<I32>(value).bits)); return;
            case StorageKind::I32: write(std::get<I32>(value).bits); return;
            case StorageKind::I64: write(std::get<I64>(value).bits); return;
            case StorageKind::F32: write(std::get<F32>(value).bits); return;
            case StorageKind::F64: write(std::get<F64>(value).bits); return;
            case StorageKind::V128: write(std::get<V128>(value).lanes); return;
            case StorageKind::Ref: write(referenceWord(std::get<Ref>(value))); return;
        }
    }
} // namespace

std::optional<garbagecollection::HeapOffset> Store::bumpOrGrow(uint64_t bytes)
{
    if (auto const offset = _heap.tryBump(bytes))
        return offset;
    if (!_heap.grow(bytes))
        return std::nullopt;
    return _heap.tryBump(bytes);
}

std::expected<garbagecollection::HeapOffset, Trap> Store::reserveObject(uint64_t bytes,
                                                                        std::span<Value> pending)
{
    requireUnobserved();
    Require(!isCollectionPaused());
    // Outside an invocation (a host's allocation) there is no budget to poll against, as at a collection.
    if (_invocationDepth != 0 || isInvocationHeld())
    {
        if (auto const polled = poll(PollSite::Allocation, bytes); !polled)
            return std::unexpected { polled.error() };
    }
    if (auto const stressed = stressSafepoint(pending); !stressed)
        return std::unexpected { stressed.error() };
    // The trigger is read before the bump, so that a stress run, whose collections empty the heap of
    // garbage, meets the real collections a plain run does (D5).
    if (_trigger.isDue() && _hostCalls == 0)
    {
        if (auto const collected = collectWith(garbagecollection::CollectionCause::HeapFull, pending, bytes);
            !collected)
            return std::unexpected { collected.error() };
    }
    auto offset = bumpOrGrow(bytes);
    if (!offset && _hostCalls == 0)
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

std::expected<Ref, Trap> Store::allocateStruct(TypeId type, std::span<Value> fields)
{
    Require(type < _types.size());
    auto const* const structType = std::get_if<binary::StructType>(&_types[type]->composite);
    Require(structType != nullptr && fields.size() == structType->fields.size());
    auto const& layout = *_layouts[type];
    auto const offset = reserveObject(layout.fixedBytes, fields);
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

std::expected<Ref, Trap> Store::allocateArray(TypeId type,
                                              uint32_t length,
                                              ArrayInit const& init,
                                              std::span<Value> pending)
{
    Require(type < _types.size());
    auto const* const arrayType = std::get_if<binary::ArrayType>(&_types[type]->composite);
    Require(arrayType != nullptr);
    auto const& layout = *_layouts[type];
    auto const elementBytes = uint64_t { layout.elementBytes } * length;
    switch (init.fill)
    {
        case ArrayFill::Default: Require(pending.empty()); break;
        case ArrayFill::Repeat: Require(pending.size() == 1); break;
        case ArrayFill::Each: Require(pending.size() == length); break;
        case ArrayFill::Bytes: Require(pending.empty() && init.bytes.size() == elementBytes); break;
    }
    auto const bytes = garbagecollection::arrayBytes(layout, length);
    auto const offset = reserveObject(bytes, pending);
    if (!offset)
        return std::unexpected { offset.error() };
    auto* const object = _heap.at(*offset);
    std::memset(object, 0, static_cast<std::size_t>(bytes));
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
        case ArrayFill::Repeat:
            for (auto const index: std::views::iota(uint32_t { 0 }, length))
                writeStored(elements + (uint64_t { index } * layout.elementBytes), kind, pending.front());
            break;
        case ArrayFill::Each:
            for (auto const index: std::views::iota(uint32_t { 0 }, length))
                writeStored(elements + (uint64_t { index } * layout.elementBytes), kind, pending[index]);
            break;
        case ArrayFill::Bytes:
            if (!init.bytes.empty())
                std::memcpy(elements, init.bytes.data(), init.bytes.size());
            break;
    }
    return Ref { .kind = RefKind::Array,
                 .heap = { .kind = binary::AbstractHeapType::Any },
                 .address = *offset };
}

uint32_t Store::addModuleInstance(ModuleInstance instance)
{
    requireUnobserved();
    Require(_moduleInstances.size() < _limits.maxInstances);
    // A function's frame cost comes from its validated module's frame shapes, so only an instance of
    // no code may lack one.
    Require(instance.validated != nullptr || instance.module == nullptr || instance.module->code.empty());
    return append(_moduleInstances, std::move(instance));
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
    });
    for (auto const& claim: claims)
    {
        // Every running total is charged within its limit, so the difference does not wrap.
        if (claim.demand > limitValue(_limits, claim.limit) - used(claim.limit))
            return std::unexpected { LimitExceeded { .limit = claim.limit } };
    }
    return {};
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
          .held = [](Store const& store) noexcept -> uint64_t { return store._invocationDepth; } },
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
        // The GC heap is charged by its own reservations (garbagecollection::Heap), never by a claim.
        { .limit = Limit::GcHeapBytes, .held = [](Store const&) noexcept -> uint64_t { return 0; } },
        // The host's roots are counted by the root table (D9), never by a claim.
        { .limit = Limit::HostRoots, .held = [](Store const&) noexcept -> uint64_t { return 0; } },
    });
    static_assert(meta::firstMisplacedRow<LastLimit>(Usages, &Usage::limit) == meta::NoMisplacedRow,
                  "Usages must hold one row per Limit, at the index of its enumerator");
    return Usages[static_cast<std::size_t>(limit)].held(*this);
}

Store::~Store()
{
    ISOLINE_PRECONDITION(!isInvocationHeld());
}

void Store::abandonHeldInvocations() noexcept
{
    // A store destroyed while a call runs is a programmer error, never a silent abandon.
    ISOLINE_PRECONDITION(_invocationDepth == 0);
    _heldDepth.reset();
    _stepsHeld = StepsHeld::No;
}

std::expected<void, Trap> Store::poll(PollSite site, uint64_t bytes) noexcept
{
    requireUnobserved();
    ISOLINE_PRECONDITION(_invocationDepth > 0 || isInvocationHeld());
    ISOLINE_PRECONDITION(_budgetState == BudgetState::Settled);
    if (_pollObserver != nullptr)
    {
        // The observer must not change the store (IPollObserver), as at poll().
        _pollObservation = PollObservation::Observing;
        _pollObserver->onPoll(site);
        _pollObservation = PollObservation::Idle;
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

std::size_t Store::tagCount() const noexcept
{
    return _tags.size();
}

void Store::releaseTrailing(TableAddr firstTable, MemAddr firstMemory) noexcept
{
    requireUnobserved();
    ISOLINE_PRECONDITION(firstTable <= _tables.size() && firstMemory <= _memories.size());
    for (auto const address: std::views::iota(firstTable, static_cast<TableAddr>(_tables.size())))
        _tableElements -= _tables[address].elements().size();
    _tables.truncate(firstTable);
    for (auto const address: std::views::iota(firstMemory, static_cast<MemAddr>(_memories.size())))
        _memoryBytes -= _memories[address].bytes().size();
    _memories.truncate(firstMemory);
}

GrowthRecord const& Store::growthRecord() const noexcept
{
    return _growthRecord;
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
    auto const& elements = table(owner.tables[forwarder->table]).elements();
    if (forwarder->element >= elements.size() || elements[forwarder->element].kind == RefKind::Null)
        return ForwarderBinding::Unfilled;
    // The check call_indirect makes, and the import's own: the function stays of the type it was bound at.
    auto const target = elements[forwarder->element].address;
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
        recordFirst(_growthRecord.memory, grown.error());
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
    auto const oldSize = uint64_t { instance.elements().size() };
    auto const grown =
        growElements(instance._elements,
                     delta,
                     slotLimit(instance.type),
                     normalizedNull(init, StoreKinds { this }),
                     Budget { .total = _tableElements, .limit = _limits.maxTableElements, .unitCost = 1 })
            .transform([oldSize] { return oldSize; });
    // A refused grow leaves the slots as they were; the view is refreshed whatever the outcome, from
    // where they are.
    instance.refreshView();
    if (!grown)
        recordFirst(_growthRecord.table, grown.error());
    return grown;
}

InvocationScope::InvocationScope(Store& store) noexcept:
    _store { &store }, _floatEnvironment { *store._roundingMode }
{
    // Invoking re-enters the guest, which may grow a memory: never from a poll observer.
    _store->requireUnobserved();
    ISOLINE_PRECONDITION(_store->checkInvocationNesting().has_value());
    // The outermost invocation's budget is fresh, unless a held one (SharedInvocationScope) began it;
    // nested ones share it.
    if (_store->_invocationDepth == 0 && !_store->isStepBudgetHeld())
        _store->_steps = 0;
    ++_store->_invocationDepth;
}

SharedInvocationScope::SharedInvocationScope(SharedInvocationScope&& other) noexcept:
    _store { other._store },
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
    return _store->_growthRecord;
}

HostCallScope::HostCallScope(Store& store) noexcept: _store { &store }
{
    ++_store->_hostCalls;
}

HostCallScope::~HostCallScope()
{
    --_store->_hostCalls;
    establishFloatDefaults(*_store->_roundingMode);
}

} // namespace isoline::runtime
