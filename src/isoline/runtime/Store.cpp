// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/Store.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Forwarders.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheck.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/runtime/WaiterTable.hpp>
#include <isoline/runtime/Waiting.hpp>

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
    _dispatchRows { std::move(services.dispatchRows) },
    _threadContext { *this },
    _context { &_threadContext }
{
    Require(_roundingMode != nullptr && _sharedAllocator != nullptr);
    Require(!services.guardPageLayout.has_value() || isWellFormed(*services.guardPageLayout));
    Require(policyMatchesParkTarget(_waitPolicy, *_waitEnvironment));
    _threadContext._use = ExecutionContext::Use::Current;
    _threadContext._nestingLimit = nestingLimitOf(_limits, _threadContext);
}

std::expected<WaitOutcome, Trap> Store::atomicWait(SharedLinearMemory const& memory,
                                                   uint64_t address,
                                                   ExpectedValue expected,
                                                   int64_t timeoutNanoseconds) const noexcept
{
    if (_waitPolicy == WaitPolicy::Trap)
        return trap(TrapCode::WaitNotAllowed);
    return memory.waiters().wait(address,
                                 expected,
                                 timeoutNanoseconds,
                                 WaitContext { .waiter = _waitEnvironment->waiter(),
                                               .clock = _waitEnvironment->clock(),
                                               .interrupter = *_interrupt,
                                               .maxWaiters = memory.options().maxWaiters });
}

TypeId Store::internType(binary::FuncType type)
{
    requireUnobserved();
    auto const named = [this](binary::ValueType const& value) {
        return !binary::isConcreteRef(value) || value.heap.typeIndex < _types.size();
    };
    Require(std::ranges::all_of(type.params, named) && std::ranges::all_of(type.results, named));
    if (auto const found = findType(type))
        return *found;
    auto const next = typeCount();
    Require(next < std::numeric_limits<TypeId>::max());
    auto const units = typeUnits(type);
    Require(units <= _limits.maxTypes - _typeUnits);
    auto const entry = _typeIds.emplace(std::move(type), next).first;
    _types.push_back(&entry->first);
    _typeUnits += units;
    return next;
}

uint64_t Store::typeUnits(binary::FuncType const& type) noexcept
{
    return 1 + uint64_t { type.params.size() } + uint64_t { type.results.size() };
}

std::optional<TypeId> Store::findType(binary::FuncType const& type) const
{
    auto const entry = _typeIds.find(type);
    if (entry == _typeIds.end())
        return std::nullopt;
    return entry->second;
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
    if (!findType(type) && typeUnits(type) > _limits.maxTypes - used(Limit::Types))
        return std::unexpected { LimitExceeded { .limit = Limit::Types } };
    if (auto room = reserveFunctions(1); !room)
        return std::unexpected { room.error() };
    auto const typeId = internType(std::move(type));
    return addFunction(FunctionInstance {
        .typeId = typeId, .moduleInstance = 0, .codeIndex = 0, .host = std::move(function) });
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
    ++_callableGeneration;
    if (!_dispatchRows)
        return append(_functions, std::move(function));
    Require(_functions.size() < _dispatchRows->committed());
    auto const typeId = function.typeId;
    // A typed leaf host function's row holds its record, whose thunk compiled code calls natively
    // (docs/design/typed-host-functions.md); every other host function's, and a module function's, holds
    // none.
    // A context callable's record is tagged in its low bit (TypedHostContextTag), which the adapter tests.
    auto const* const typed = function.host ? function.host->typedRecord(*_types[typeId]) : nullptr;
    auto const tag = typed != nullptr && typed->kind == TypedHostKind::Context ? TypedHostContextTag : 0;
    void const* const context = reinterpret_cast<void const*>(reinterpret_cast<std::uintptr_t>(typed) | tag);
    auto const address = append(_functions, std::move(function));
    // The row's page is committed and zeroed, its object begun here.
    std::construct_at(
        _dispatchRows->rows() + address,
        FunctionDispatch {
            .code = nullptr, .context = context, .typeId = typeId, .address = address, .tailCode = nullptr });
    return address;
}

void Store::bindDispatch(FuncAddr address, uint32_t moduleInstance, DispatchTargets const& targets) noexcept
{
    requireUnobserved();
    ISOLINE_PRECONDITION(_dispatchRows.has_value());
    ISOLINE_PRECONDITION(address < _functions.size());
    auto const& functions = _functions;
    ISOLINE_PRECONDITION(!functions[address].isHost());
    ISOLINE_PRECONDITION(functions[address].moduleInstance == moduleInstance);
    auto& row = _dispatchRows->rows()[address];
    row.code = targets.code;
    row.tailCode = targets.tailCode;
    row.context = targets.context;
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
    auto const stored = storedFormOf(reference);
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
    auto global = GlobalInstance { .type = type, .cell = {} };
    global.assign(value);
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
    requireUnobserved();
    Require(tag < _tags.size());
    // A host may allocate one, so its payload is checked as host results are, references included:
    // what a handler pushes is read by the tag's params, and no forged funcref or exnref may enter.
    Require(checkValues(*this, payload, type(_tags[tag].typeId).params).has_value());
    // A host's null enters as its hierarchy's bottom, as every engine stores it.
    normalizeNulls(payload);
    if (!exceptionFits(payload.size()))
    {
        // A host function's locals are no roots: under one, the caps hold as they are. Compiled frames are
        // walked on every stack, from each waiting invocation's parked exit frame (execution::CompiledRoots;
        // P12 D6, #238).
        if (_hostCalls == 0)
        {
            if (auto const swept = sweepExceptions(payload); !swept)
                return std::unexpected { swept.error() };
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
    // observer's reads (api::Store::globalValue(), tableGet()) may reach it. Not through exceptionOf():
    // GCC builds its optional in memory field by field and reads it back whole, a load no store forwards
    // to, a stall of every result of every call.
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

std::expected<void, Trap> Store::sweepExceptions(std::span<Value const> pending)
{
    requireUnobserved();
    using Swept = std::expected<void, Trap>;
    auto& worklist = _exceptionWorklist;
    worklist.clear();
    // Every item it visits counts, and a poll precedes every SweepPollItems of them, the first
    // included (PollSiteTable's Sweep row): in the order the row states, which every engine follows.
    auto visited = uint64_t { 0 };
    auto const visit = [&]() noexcept -> Swept {
        if (visited++ % SweepPollItems != 0)
            return {};
        return poll(PollSite::Sweep);
    };
    auto const markValue = [&worklist](Value const& value) {
        if (auto const address = exceptionOf(value))
            worklist.push_back(*address);
    };
    auto const scan = [&](auto&& items, auto const& mark) -> Swept {
        for (auto const& item: items)
        {
            if (auto const polled = visit(); !polled)
                return polled;
            mark(item);
        }
        return {};
    };
    auto const markReference = [&markValue](Ref const& reference) {
        markValue(reference);
    };
    auto const markGlobal = [&markValue](GlobalInstance const& global) {
        markValue(global.value());
    };
    auto const markSlot = [&worklist, this](ExnAddr address) {
        if (_exceptions[address].slot == ExceptionSlot::Escaped)
            worklist.push_back(address);
    };
    // Only exn's hierarchy holds exnrefs, and of it only exn itself anything but null: tables of other
    // types are skipped whole, however large they grew.
    auto const scanExnTables = [&]() -> Swept {
        auto scanned = Swept {};
        for (auto const& table: _tables)
        {
            if (table.type.element.heap.kind == binary::AbstractHeapType::Exn)
                scanned = scanned.and_then([&] {
                    return scan(table.slots() | std::views::transform(&RefSlot::ref), markReference);
                });
        }
        return scanned;
    };
    // A segment of exnrefs has items of global.get only, and is dropped once used; the passive ones a
    // module keeps are as long as its bytes, so they are scanned whatever their type. Loops, not a
    // join of joins: GCC 14's release build reads the inner join iterator's optional as maybe
    // uninitialized. Past a failed scan, and_then scans nothing more.
    auto const scanKeptSegments = [&]() -> Swept {
        auto scanned = Swept {};
        for (auto const& module: _moduleInstances)
        {
            for (auto const& kept: module.elements)
            {
                if (kept)
                    scanned = scanned.and_then([&] { return scan(*kept, markReference); });
            }
        }
        return scanned;
    };
    _sweepRoots.ranges.clear();
    _sweepRoots.opaqueItems = 0;
    auto const* registration = _exceptionRoots;
    while (registration != nullptr)
    {
        registration->roots->appendExceptionRoots(_sweepRoots);
        registration = registration->next;
    }
    // The items the roots count rather than hand out are visited all the same, as many polls as reading
    // them one by one takes: one at every multiple of SweepPollItems among their visit indices. A poll's
    // outcome depends on its index alone, so where among the roots they are visited changes nothing.
    auto const visitOpaque = [&](uint64_t count) -> Swept {
        auto const first = (visited + SweepPollItems - 1) / SweepPollItems;
        auto const end = (visited + count + SweepPollItems - 1) / SweepPollItems;
        visited += count;
        for ([[maybe_unused]] auto const index: std::views::iota(first, end))
        {
            if (auto const polled = poll(PollSite::Sweep); !polled)
                return polled;
        }
        return {};
    };
    auto arena = std::views::iota(ExnAddr { 0 }, static_cast<ExnAddr>(_exceptions.size()));

    // Marks the roots, then what they reach through payloads, with no recursion.
    _exceptionMarks.assign(_exceptions.size(), 0);
    auto const trace = [&]() -> Swept {
        while (!worklist.empty())
        {
            auto const address = worklist.back();
            worklist.pop_back();
            Require(address < _exceptions.size() && _exceptions[address].slot != ExceptionSlot::Free);
            if (_exceptionMarks[address] != 0)
                continue;
            _exceptionMarks[address] = 1;
            if (auto const scanned = scan(_exceptions[address].instance.payload, markValue); !scanned)
                return scanned;
        }
        return {};
    };
    auto const marked = scan(pending, markValue)
                            .and_then([&] { return scan(_globals, markGlobal); })
                            .and_then(scanExnTables)
                            .and_then(scanKeptSegments)
                            .and_then([&] { return scan(_sweepRoots.ranges | std::views::join, markValue); })
                            .and_then([&] { return visitOpaque(_sweepRoots.opaqueItems); })
                            .and_then([&] { return scan(arena, markSlot); })
                            .and_then(trace);
    if (!marked)
        return marked;

    // Reclaims the rest, and lists every Free slot highest first, so that allocations reuse the lowest
    // address first. The reservation comes first: past it, nothing may fail and lose a slot.
    _freeExceptions.reserve(_exceptions.size());
    _freeExceptions.clear();
    for (auto const address: arena | std::views::reverse)
    {
        auto& entry = _exceptions[address];
        if (_exceptionMarks[address] != 0)
            continue;
        if (entry.slot != ExceptionSlot::Free)
        {
            _exceptionValues -= entry.instance.payload.size();
            entry = ExceptionEntry { .instance = {}, .slot = ExceptionSlot::Free };
        }
        _freeExceptions.push_back(address);
    }
    return {};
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
        { .limit = Limit::Functions, .demand = demand.functions },
    });
    for (auto const& claim: claims)
    {
        // Every running total is charged within its limit, so the difference does not wrap.
        if (claim.demand > limitValue(_limits, claim.limit) - used(claim.limit))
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
    // One row per Limit; the call depth is counted by the executor, not held here.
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
    auto holders = std::size_t { 0 };
    for (auto const* registration = _exceptionRoots; registration != nullptr;
         registration = registration->next)
        ++holders;
    return holders;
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
