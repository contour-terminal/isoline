// SPDX-License-Identifier: Apache-2.0
#include <isoline/debug/PausedGuest.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Extern.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/detail/BreakpointTable.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/ValueCheck.hpp>

namespace isoline::debug
{

namespace
{
    using binary::ExternKind;
    using runtime::ModuleInstance;

    /// The address of the entity @p index of the instance at @p instance, by the index space @p entities.
    /// @return It; NoSuchInstance or NoSuchEntity.
    [[nodiscard]] std::expected<uint32_t, DebugError> addressOf(
        runtime::Store const& store,
        uint32_t instance,
        std::vector<uint32_t> ModuleInstance::* entities,
        uint32_t index)
    {
        if (instance >= store.moduleInstanceCount())
            return std::unexpected { DebugError::NoSuchInstance };
        auto const& addresses = store.moduleInstance(instance).*entities;
        if (index >= addresses.size())
            return std::unexpected { DebugError::NoSuchEntity };
        return addresses[index];
    }

    /// What the client is told for each reason the store refuses a handle, or a read through one, by
    /// enumerator.
    constexpr auto RefusalOf = std::to_array<DebugError>({
        DebugError::Expired,          // Released
        DebugError::TypeMismatch,     // NotAnObject
        DebugError::ForeignReference, // WrongStore
        DebugError::OutOfBounds,      // FieldIndex
        DebugError::Immutable,        // Immutable
        DebugError::TypeMismatch,     // TypeMismatch
        DebugError::OutOfBounds,      // OutOfBounds
        DebugError::HostRootLimit,    // LimitExceeded
    });
    static_assert(RefusalOf.size() == std::to_underlying(runtime::LastRefError) + 1, "a row per RefError");

    /// Its row of RefusalOf.
    [[nodiscard]] DebugError debugErrorOf(runtime::RefError error) noexcept
    {
        return RefusalOf[std::to_underlying(error)];
    }

    /// Whether @p value is a reference to an exception. The client may hold a stale one
    /// (PausedGuest::store()), whose address another exception has by now, so none is ever written to the
    /// guest.
    [[nodiscard]] bool isException(api::Value const& value) noexcept
    {
        auto const* const reference = std::get_if<runtime::Ref>(&value);
        return reference != nullptr && reference->kind == runtime::RefKind::Exn;
    }

    /// The type of the local @p local, the parameters first, of the function @p codeIndex of @p instance, in
    /// store form.
    /// @return It; NoSuchLocal where the function has none.
    [[nodiscard]] std::expected<binary::ValueType, DebugError> typeOfLocal(ModuleInstance const& instance,
                                                                           uint32_t codeIndex,
                                                                           uint32_t local)
    {
        auto const& function = instance.module->code[codeIndex];
        auto const& params = instance.module->funcType(function.typeIndex).params;
        auto const type = local < params.size()
                              ? std::optional { params[local] }
                              : binary::localType(function, local - static_cast<uint32_t>(params.size()));
        if (!type)
            return std::unexpected { DebugError::NoSuchLocal };
        return binary::mapTypeIndex(*type, [&](uint32_t index) { return instance.types[index]; });
    }

    /// The error of a call refused for @p refusal before it began.
    [[nodiscard]] GuestCallError refusedCall(CallRefusal refusal)
    {
        return GuestCallError { api::CallError { .detail =
                                                     runtime::Trap { runtime::TrapCode::WaitNotAllowed },
                                                 .refusedGrowth = {} },
                                refusal };
    }

    /// Whether calling @p function with @p args may reach a component's `context.get` or `context.set`:
    /// through the functions among them, and the functions, the tables and the globals of each one's
    /// instance. A reference in an object or an exception is not followed.
    [[nodiscard]] bool mayReachContextSlots(runtime::Store const& store,
                                            runtime::FuncAddr function,
                                            std::span<runtime::Value const> args)
    {
        auto seen = std::vector<bool>(store.moduleInstanceCount());
        auto pending = std::vector { function };
        auto const follow = [&](runtime::Value const& value) {
            // A function reference carries no store (checkValues()): an address this store holds is its
            // function, which the call would run, wherever the reference is from. Any other address the call
            // refuses.
            if (auto const* const held = std::get_if<runtime::Ref>(&value);
                held != nullptr && held->kind == runtime::RefKind::Func
                && held->address < store.functionCount())
                pending.push_back(held->address);
        };
        std::ranges::for_each(args, follow);
        while (!pending.empty())
        {
            auto const& next = store.function(pending.back());
            pending.pop_back();
            if (next.contextSlot)
                return true;
            if (next.isHost() || seen[next.moduleInstance])
                continue;
            seen[next.moduleInstance] = true;
            auto const& instance = store.moduleInstance(next.moduleInstance);
            pending.insert(pending.end(), instance.functions.begin(), instance.functions.end());
            for (auto const table: instance.tables)
                for (auto const& slot: store.table(table).slots())
                    follow(slot.ref());
            for (auto const global: instance.globals)
                follow(store.global(global).value());
        }
        return false;
    }
} // namespace

namespace detail
{

    std::vector<FrameInfo> StackReader::frames() const
    {
        auto frames = std::vector<FrameInfo> {};
        for (auto const* const invocation: _invocations)
        {
            // Above it is the host function that made the newer one, or that it waits in.
            if (invocation != _invocations.front() || _top == FrameKind::Host)
                frames.push_back(FrameInfo { .kind = FrameKind::Host });
            for (auto const frame: std::views::iota(uint32_t { 0 }, invocation->frameCount()))
            {
                auto const position = invocation->position(frame);
                frames.push_back(FrameInfo { .kind = FrameKind::Wasm,
                                             .instance = position.instance,
                                             .location = _table->locationOf(position) });
            }
        }
        return frames;
    }

    std::expected<StackReader::WasmFrame, DebugError> StackReader::wasmFrame(uint32_t frame) const
    {
        // As frames() lists them.
        auto left = frame;
        for (auto* const invocation: _invocations)
        {
            if (invocation != _invocations.front() || _top == FrameKind::Host)
            {
                if (left == 0)
                    break; // a host frame
                --left;
            }
            if (left < invocation->frameCount())
                return WasmFrame { .invocation = invocation, .frame = left };
            left -= invocation->frameCount();
        }
        return std::unexpected { DebugError::NoSuchFrame };
    }

    std::expected<OffsetRange, DebugError> StackReader::bodyOf(uint32_t frame) const
    {
        return wasmFrame(frame).transform([this](WasmFrame const& found) {
            return _table->bodyAt(found.invocation->position(found.frame));
        });
    }

    std::expected<std::vector<DebugValue>, DebugError> StackReader::locals(uint32_t frame) const
    {
        return wasmFrame(frame).and_then([&](WasmFrame const& found) {
            std::ignore = settledStore();
            auto values = std::vector<runtime::Value> {};
            found.invocation->readLocals(found.frame, values);
            return present(values);
        });
    }

    std::expected<std::vector<DebugValue>, DebugError> StackReader::operands(uint32_t frame) const
    {
        return wasmFrame(frame).and_then(
            [&](WasmFrame const& found) -> std::expected<std::vector<DebugValue>, DebugError> {
                if (!found.invocation->hasOperands(found.frame))
                    return std::unexpected { DebugError::NotOffered };
                std::ignore = settledStore();
                auto values = std::vector<runtime::Value> {};
                found.invocation->readOperands(found.frame, values);
                return present(values);
            });
    }

    runtime::Store& StackReader::settledStore() const
    {
        auto& store = _store->runtimeStore({});
        // Unpolled, it always completes.
        Require(store.completePausedCollection(garbagecollection::PollMode::None).has_value());
        return store;
    }

    std::expected<std::vector<DebugValue>, DebugError> StackReader::present(
        std::span<runtime::Value const> values) const
    {
        auto& store = _store->runtimeStore({});
        auto& roots = store.hostRoots();
        auto held = std::vector(values.begin(), values.end());
        // Refused as a whole where they do not fit, so that a refusal takes no handle.
        auto const objects = static_cast<uint64_t>(std::ranges::count_if(held, runtime::holdsObject));
        if (objects > store.limits().maxHostRoots - roots.used()
            || !runtime::rootForHost(roots, store.innermostRootScope(), held))
            return std::unexpected { DebugError::HostRootLimit };
        // A loop, not views::transform | ranges::to: Clang rejects that pipe over libstdc++ 14's adaptor
        // closure.
        auto presented = std::vector<DebugValue> {};
        presented.reserve(held.size());
        for (auto const& value: held)
            presented.push_back(lent(value));
        return presented;
    }

    DebugValue StackReader::lent(api::Value const& value) const
    {
        if (isException(value))
            return BorrowedException { currentLoan(), std::get<runtime::Ref>(value).address };
        return value;
    }

    BorrowedException::Loan StackReader::currentLoan() const
    {
        return BorrowedException::Loan { .store = _store->id().serial(),
                                         .period = *_period,
                                         .collections = _store->runtimeStore({}).completedCollections() };
    }

} // namespace detail

SuspendedStack::SuspendedStack(api::StackId id,
                               std::weak_ptr<void> rest,
                               std::vector<runtime::IDebuggedInvocation*> invocations,
                               detail::BreakpointTable const& table,
                               api::Store& store,
                               uint64_t const& period):
    _id { id },
    _rest { std::move(rest) },
    _invocations { std::move(invocations) },
    _table { &table },
    _store { &store },
    _period { &period },
    // Where its newest invocation has no frame left, a host function took the last one's place.
    _top { _invocations.front()->frameCount() != 0 && table.waitsAt(_invocations.front()->position(0))
               ? FrameKind::Wasm
               : FrameKind::Host },
    _frames { reader().frames() }
{
}

api::Module const* SuspendedStack::moduleOf(FrameInfo const& frame) const noexcept
{
    return frame.kind == FrameKind::Host || _rest.expired() ? nullptr : _table->moduleOf(frame.instance);
}

api::Store* SuspendedStack::store() const noexcept
{
    return _rest.expired() ? nullptr : _store;
}

std::expected<OffsetRange, DebugError> SuspendedStack::bodyOf(uint32_t frame) const
{
    if (_rest.expired())
        return std::unexpected { DebugError::Expired };
    return reader().bodyOf(frame);
}

std::expected<std::vector<DebugValue>, DebugError> SuspendedStack::locals(uint32_t frame) const
{
    if (_rest.expired())
        return std::unexpected { DebugError::Expired };
    return reader().locals(frame);
}

std::expected<std::vector<DebugValue>, DebugError> SuspendedStack::operands(uint32_t frame) const
{
    if (_rest.expired())
        return std::unexpected { DebugError::Expired };
    return reader().operands(frame);
}

std::span<FrameInfo const> PausedGuest::frames() const noexcept
{
    if (_frames.empty())
        _frames = _reader.frames();
    return _frames;
}

api::Module const* PausedGuest::moduleOf(FrameInfo const& frame) const noexcept
{
    return frame.kind == FrameKind::Host ? nullptr : moduleOf(frame.instance);
}

api::Module const* PausedGuest::moduleOf(uint32_t instance) const noexcept
{
    return _table->moduleOf(instance);
}

std::expected<std::vector<DebugValue>, DebugError> PausedGuest::thrownPayload()
{
    if (!_cause.thrown)
        return std::unexpected { DebugError::NotOffered };
    auto& store = settledStore();
    auto operands = std::vector<runtime::Value> {};
    _reader.invocations().front()->readOperands(0, operands);
    if (_cause.thrown->instruction == ThrowInstruction::ThrowRef)
        return present(store.exception(std::get<runtime::Ref>(operands.back()).address).payload);
    auto const count = store.type(store.tag(_cause.thrown->tag).typeId).params.size();
    return present(std::span { operands }.last(count));
}

std::expected<void, DebugError> PausedGuest::setLocal(uint32_t frame, uint32_t local, api::Value value)
{
    return _reader.wasmFrame(frame).and_then([&](detail::StackReader::WasmFrame const& found) {
        auto const position = found.invocation->position(found.frame);
        return typeOfLocal(settledStore().moduleInstance(position.instance), position.codeIndex, local)
            .and_then([&](binary::ValueType const& type) { return storable(value, type); })
            .transform([&](runtime::Value const& stored) {
                found.invocation->writeLocal(found.frame, local, stored);
            });
    });
}

std::expected<DebugValue, DebugError> PausedGuest::global(uint32_t instance, uint32_t index)
{
    return addressOf(settledStore(), instance, &ModuleInstance::globals, index)
        .and_then([&](uint32_t address) { return present(settledStore().global(address).value()); });
}

std::expected<void, DebugError> PausedGuest::setGlobal(uint32_t instance, uint32_t index, api::Value value)
{
    return addressOf(settledStore(), instance, &ModuleInstance::globals, index)
        .and_then([&](uint32_t address) -> std::expected<void, DebugError> {
            auto const& type = settledStore().global(address).type;
            if (isException(value))
                return std::unexpected { type.mutability == binary::Mutability::Const
                                             ? DebugError::Immutable
                                             : refusalOf(value, type.type) };
            auto const handle = _store->entity({}, { .kind = ExternKind::Global, .address = address });
            return _store->setGlobal(std::get<api::Global>(handle), value)
                .transform_error([&](api::GlobalAccessError error) {
                    return error == api::GlobalAccessError::Immutable ? DebugError::Immutable
                                                                      : refusalOf(value, type.type);
                });
        });
}

std::expected<uint64_t, DebugError> PausedGuest::tableSize(uint32_t instance, uint32_t index)
{
    return addressOf(settledStore(), instance, &ModuleInstance::tables, index)
        .transform([&](uint32_t address) { return uint64_t { settledStore().table(address).size() }; });
}

std::expected<DebugValue, DebugError> PausedGuest::tableElement(uint32_t instance,
                                                                uint32_t index,
                                                                uint64_t at)
{
    return addressOf(settledStore(), instance, &ModuleInstance::tables, index)
        .and_then([&](uint32_t address) -> std::expected<DebugValue, DebugError> {
            auto const& table = settledStore().table(address);
            if (at >= table.size())
                return std::unexpected { DebugError::OutOfBounds };
            return present(runtime::Value { table.element(static_cast<std::size_t>(at)) });
        });
}

std::expected<void, DebugError> PausedGuest::setTableElement(uint32_t instance,
                                                             uint32_t index,
                                                             uint64_t at,
                                                             api::Ref value)
{
    return addressOf(settledStore(), instance, &ModuleInstance::tables, index)
        .and_then([&](uint32_t address) -> std::expected<void, DebugError> {
            auto const& table = settledStore().table(address);
            if (isException(value))
                return std::unexpected { at >= table.size() ? DebugError::OutOfBounds
                                                            : refusalOf(value, table.type.element) };
            auto const handle = _store->entity({}, { .kind = ExternKind::Table, .address = address });
            return _store->tableSet(std::get<api::Table>(handle), at, value)
                .transform_error([&](api::TableAccessError error) {
                    return error == api::TableAccessError::OutOfBounds ? DebugError::OutOfBounds
                                                                       : refusalOf(value, table.type.element);
                });
        });
}

std::expected<uint64_t, DebugError> PausedGuest::memorySize(uint32_t instance, uint32_t index)
{
    return addressOf(settledStore(), instance, &ModuleInstance::memories, index)
        .transform([&](uint32_t address) { return settledStore().memory(address).sizeBytes(); });
}

std::expected<void, DebugError> PausedGuest::readMemory(uint32_t instance,
                                                        uint32_t index,
                                                        uint64_t at,
                                                        std::span<std::byte> into)
{
    return addressOf(settledStore(), instance, &ModuleInstance::memories, index)
        .and_then([&](uint32_t address) {
            auto const read = [&]() -> std::expected<void, api::MemoryAccessError> {
                if (into.empty())
                    return {};
                // A shared memory's bytes are no span: other threads may write them meanwhile.
                if (auto const& shared = settledStore().memory(address).shared())
                    return api::SharedMemory { shared }.read(at, into);
                auto const handle = _store->entity({}, { .kind = ExternKind::Memory, .address = address });
                return _store->memoryRange(std::get<api::Memory>(handle), at, into.size())
                    .transform(
                        [&](std::span<std::byte const> bytes) { std::ranges::copy(bytes, into.begin()); });
            };
            return read().transform_error([](api::MemoryAccessError) { return DebugError::OutOfBounds; });
        });
}

std::expected<void, DebugError> PausedGuest::writeMemory(uint32_t instance,
                                                         uint32_t index,
                                                         uint64_t at,
                                                         std::span<std::byte const> from)
{
    return addressOf(settledStore(), instance, &ModuleInstance::memories, index)
        .and_then([&](uint32_t address) {
            auto const write = [&]() -> std::expected<void, api::MemoryAccessError> {
                if (from.empty())
                    return {};
                if (auto const& shared = settledStore().memory(address).shared())
                    return api::SharedMemory { shared }.write(at, from);
                auto const handle = _store->entity({}, { .kind = ExternKind::Memory, .address = address });
                return _store->memoryRange(std::get<api::Memory>(handle), at, from.size())
                    .transform([&](std::span<std::byte> bytes) { std::ranges::copy(from, bytes.begin()); });
            };
            return write().transform_error([](api::MemoryAccessError) { return DebugError::OutOfBounds; });
        });
}

std::expected<ExceptionInfo, DebugError> PausedGuest::exception(BorrowedException const& borrowed)
{
    auto const& store = settledStore();
    // Within its loan no collection ended, so what it names is there still, and is the same.
    if (borrowed._loan != currentLoan())
        return std::unexpected { DebugError::Expired };
    auto const& exception = store.exception(borrowed._address);
    return present(exception.payload).transform([&](std::vector<DebugValue> payload) {
        return ExceptionInfo { .tag = exception.tag, .payload = std::move(payload) };
    });
}

std::expected<DebugValue, DebugError> PausedGuest::structField(api::Ref const& object, uint32_t field)
{
    // The loan of an exception read begins once a paused collection is complete.
    std::ignore = settledStore();
    return _store->structGet(object, field)
        .transform([&](api::Value const& value) { return lent(value); })
        .transform_error(debugErrorOf);
}

std::expected<uint32_t, DebugError> PausedGuest::arrayLength(api::Ref const& array)
{
    return _store->arrayLength(array).transform_error(debugErrorOf);
}

std::expected<DebugValue, DebugError> PausedGuest::arrayElement(api::Ref const& array, uint32_t at)
{
    std::ignore = settledStore();
    return _store->arrayGet(array, at)
        .transform([&](api::Value const& value) { return lent(value); })
        .transform_error(debugErrorOf);
}

std::expected<api::Function, DebugError> PausedGuest::function(uint32_t instance, uint32_t index)
{
    return addressOf(settledStore(), instance, &ModuleInstance::functions, index)
        .transform([&](uint32_t address) {
            return std::get<api::Function>(
                _store->entity({}, { .kind = ExternKind::Func, .address = address }));
        });
}

std::expected<FunctionDefinition, DebugError> PausedGuest::definitionOf(api::Ref const& function)
{
    if (function.kind != runtime::RefKind::Func)
        return std::unexpected { DebugError::TypeMismatch };
    auto const& store = settledStore();
    if (function.address >= store.functionCount())
        return std::unexpected { DebugError::ForeignReference };
    auto const& found = store.function(function.address);
    if (found.isHost())
        return std::unexpected { DebugError::NoSuchEntity };
    auto const& module = *store.moduleInstance(found.moduleInstance).module;
    return FunctionDefinition { .instance = found.moduleInstance,
                                .function = static_cast<uint32_t>(module.importedCount(ExternKind::Func))
                                            + found.codeIndex };
}

std::expected<api::Tag, DebugError> PausedGuest::tag(uint32_t instance, uint32_t index)
{
    return addressOf(settledStore(), instance, &ModuleInstance::tags, index).transform([&](uint32_t address) {
        return std::get<api::Tag>(_store->entity({}, { .kind = ExternKind::Tag, .address = address }));
    });
}

std::expected<void, GuestCallError> PausedGuest::call(api::Function const& function,
                                                      std::span<api::Value const> args,
                                                      std::span<api::Value> results,
                                                      StepBudget budget)
{
    if (std::this_thread::get_id() != _runsOn)
        return std::unexpected { refusedCall(CallRefusal::OtherThread) };
    // A foreign function is the store's to refuse, below.
    if (auto const& store = _store->runtimeStore({});
        store.hasContextSlotFunctions() && store.contextSlots() == nullptr && function.isOf(_store->id())
        && mayReachContextSlots(store, function.address(), args))
        return std::unexpected { refusedCall(CallRefusal::NoThread) };
    // Every loan ends first, also where no debug code is entered, which the debugger would be told of.
    ++*_period;
    _given.clear();
    auto outcome = [&] {
        auto const steps = runtime::StepBudgetScope { _store->runtimeStore({}), budget.steps };
        return _store->callForDebugger({}, function, args, results);
    }();
    auto const lend = [&](std::span<api::Value const> values) {
        for (auto const& value: values)
            if (isException(value))
                _given.push_back(std::get<BorrowedException>(lent(value)));
    };
    if (outcome)
    {
        lend(results);
        return {};
    }
    auto& detail = outcome.error().detail;
    if (auto const* const thrown = std::get_if<api::UncaughtException>(&detail))
        lend(thrown->payload);
    auto const* const trap = std::get_if<runtime::Trap>(&detail);
    auto const refusal = trap != nullptr && trap->code == runtime::TrapCode::WaitNotAllowed
                             ? CallRefusal::WouldWait
                             : CallRefusal::None;
    return std::unexpected { GuestCallError { std::move(outcome.error()), refusal } };
}

std::expected<BorrowedException, DebugError> PausedGuest::borrow(api::Ref const& given) const
{
    // Only the last call's, so that a reference kept from an earlier one, whose exception may be gone, is not
    // taken for whatever has its address now.
    auto const asked = BorrowedException { currentLoan(), given.address };
    if (given.kind != runtime::RefKind::Exn || !std::ranges::contains(_given, asked))
        return std::unexpected { DebugError::Expired };
    return asked;
}

std::expected<DebugValue, DebugError> PausedGuest::present(runtime::Value const& value)
{
    return present(std::span { &value, 1 }).transform([](std::vector<DebugValue> const& values) {
        return values.front();
    });
}

std::expected<runtime::Value, DebugError> PausedGuest::storable(api::Value value,
                                                                binary::ValueType const& type)
{
    auto const& store = settledStore();
    if (auto* const reference = std::get_if<runtime::Ref>(&value))
    {
        auto const resolved = store.hostRoots().resolve(*reference);
        if (!resolved)
            return std::unexpected { debugErrorOf(resolved.error()) };
        *reference = *resolved;
    }
    auto const checked = runtime::checkValues(store, std::span { &value, 1 }, std::span { &type, 1 });
    if (!checked)
        return std::unexpected { checked.error().kind == runtime::MismatchKind::ForeignReference
                                     ? DebugError::ForeignReference
                                     : DebugError::TypeMismatch };
    if (isException(value))
        return std::unexpected { DebugError::ForeignReference };
    // A null as its hierarchy's bottom, as every engine stores it.
    return runtime::normalizedNull(value, runtime::StoreKinds { &store });
}

DebugError PausedGuest::refusalOf(api::Value const& value, binary::ValueType const& type)
{
    return storable(value, type).error_or(DebugError::TypeMismatch);
}

} // namespace isoline::debug
