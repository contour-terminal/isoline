// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/HostFunction.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheck.hpp>

namespace isoline::runtime
{

namespace
{
    /// The host failure of @p kind for @p mismatch.
    /// @param kind Whose values they were.
    /// @param mismatch The first value not of its type; nullopt for an address the store does not hold.
    /// @return The failure, as an Abrupt.
    [[nodiscard]] Abrupt mismatchFailure(HostFailureKind kind, std::optional<ValueMismatch> mismatch) noexcept
    {
        return HostFailure { .kind = kind, .code = 0, .mismatch = mismatch };
    }

    /// Whether @p values are of @p types, as a host failure of @p kind when they are not.
    [[nodiscard]] std::expected<void, Abrupt> checkHostValues(
        Store const& store,
        HostFailureKind kind,
        std::span<Value const> values,
        std::span<binary::ValueType const> types) noexcept
    {
        return checkValues(store, values, types).transform_error([kind](ValueMismatch mismatch) {
            return mismatchFailure(kind, mismatch);
        });
    }

    /// Whether a call of @p function with @p args and room for @p resultCount results may enter it.
    /// @return Nothing, or the HostFailure{ArgumentMismatch} it is refused with.
    [[nodiscard]] std::expected<void, Abrupt> checkCall(Store const& store,
                                                        FuncAddr function,
                                                        std::span<Value const> args,
                                                        std::size_t resultCount) noexcept
    {
        if (function >= store.functionCount())
            return std::unexpected { mismatchFailure(HostFailureKind::ArgumentMismatch, std::nullopt) };
        auto const& type = store.functionType(function);
        // Numbers of their params' kinds, the common call, need no reference check: answered here, apart
        // from checkHostValues()'s small std::expected, which GCC builds in memory narrow and reads back
        // whole, a load no store forwards to, a stall of every call.
        if (resultCount == type.results.size() && haveKinds(args, type.params)
            && std::ranges::none_of(args,
                                    [](Value const& value) { return std::holds_alternative<Ref>(value); }))
            return {};
        return checkHostValues(store, HostFailureKind::ArgumentMismatch, args, type.params)
            .and_then([&]() -> std::expected<void, Abrupt> {
                if (resultCount == type.results.size())
                    return {};
                return std::unexpected { mismatchFailure(
                    HostFailureKind::ArgumentMismatch,
                    ValueMismatch {
                        .kind = MismatchKind::Count,
                        .index = static_cast<uint32_t>(std::min(resultCount, type.results.size())) }) };
            });
    }
} // namespace

HostContext::HostContext(Store& store,
                         ICodeExecutor& executor,
                         std::optional<uint32_t> callerInstance) noexcept:
    _store { &store }, _executor { &executor }, _callerInstance { callerInstance }
{
}

Store const& HostContext::store() const noexcept
{
    return *_store;
}

std::optional<uint32_t> HostContext::callerInstance() const noexcept
{
    return _callerInstance;
}

std::expected<void, Abrupt> HostContext::invoke(FuncAddr function,
                                                std::span<Value const> args,
                                                std::span<Value> results) noexcept
{
    return invokeChecked(*_store, *_executor, function, args, results).outcome;
}

std::expected<ExnAddr, Abrupt> HostContext::addException(TagAddr tag, std::vector<Value> payload) noexcept
{
    if (tag >= _store->tagCount())
        return std::unexpected { mismatchFailure(HostFailureKind::ArgumentMismatch, std::nullopt) };
    // A host accessor completes a paused collection without polling (D7), which never stops: one is paused
    // here once a guest the host invoked was interrupted within a collection.
    auto const completed = _store->completePausedCollection(garbagecollection::PollMode::None);
    ISOLINE_INVARIANT(completed.has_value());
    auto const& params = _store->type(_store->tag(tag).typeId).params;
    return checkHostValues(*_store, HostFailureKind::ArgumentMismatch, payload, params)
        .and_then([&]() -> std::expected<ExnAddr, Abrupt> {
            return _store->addException(tag, std::move(payload)).transform_error([](Trap trap) {
                return Abrupt { trap };
            });
        });
}

void HostContext::markEscaped(Value const& value) noexcept
{
    _store->markEscaped(value);
}

std::optional<std::span<std::byte>> HostContext::callerMemory(uint32_t index) noexcept
{
    if (!_callerInstance)
        return std::nullopt;
    auto const& memories = _store->moduleInstance(*_callerInstance).memories;
    if (index >= memories.size())
        return std::nullopt;
    return _store->memory(memories[index]).bytes();
}

InvocationResult invokeChecked(Store& store,
                               ICodeExecutor& executor,
                               FuncAddr function,
                               std::span<Value const> const& args,
                               std::span<Value> const& results) noexcept
{
    if (auto const checked = checkCall(store, function, args, results.size()); !checked)
        return InvocationResult { .entry = Entry::Refused, .outcome = checked, .refusedGrowth = {} };
    // Past the nesting limit the invocation counts as entered and traps, as a call too deep does.
    if (auto const nesting = store.checkInvocationNesting(); !nesting)
        return InvocationResult { .entry = Entry::Entered,
                                  .outcome = std::unexpected { Abrupt { nesting.error() } },
                                  .refusedGrowth = {} };
    // A call made at the depth a SharedInvocationScope holds a record at records into that record.
    auto const isHeldDirectly = store.heldInvocationDepth() == store.invocationDepth();
    auto const invocation = InvocationScope { store };
    auto scope = std::optional<RefusalScope> {};
    if (!isHeldDirectly)
        scope.emplace(store);
    // A paused collection is completed before guest code runs (D7): it may pause again, the call trapping.
    if (auto const completed = store.completePausedCollection(garbagecollection::PollMode::Polls); !completed)
        return InvocationResult { .entry = Entry::Entered,
                                  .outcome = std::unexpected { Abrupt { completed.error() } },
                                  .refusedGrowth = store.growthRecord() };
    // A host's null enters as its hierarchy's bottom, as every engine stores it: here, the one checked entry
    // into a guest or a host function, for every engine. Only a null that is not yet stored so is copied.
    auto stored = std::vector<Value> {};
    auto entryArgs = args;
    if (!std::ranges::all_of(args, [](Value const& value) { return isStoredForm(value); }))
    {
        stored.assign(args.begin(), args.end());
        normalizeNulls(stored, StoreKinds { &store });
        entryArgs = stored;
    }
    // Initializers run in order, so the record is read after the invocation, while the scope holds it.
    return InvocationResult { .entry = Entry::Entered,
                              .outcome = executor.invoke(store, function, entryArgs, results),
                              .refusedGrowth = store.growthRecord() };
}

std::expected<void, Abrupt> checkHostOutcome(Store const& store,
                                             binary::FuncType const& type,
                                             std::expected<void, Abrupt> outcome,
                                             std::span<Value const> results) noexcept
{
    if (!outcome)
    {
        // An exception it throws must be one the store holds, or a handler would read a forged one.
        auto const* thrown = std::get_if<Thrown>(&outcome.error());
        if (thrown && !store.isLiveException(thrown->exception))
            return std::unexpected { mismatchFailure(HostFailureKind::ResultMismatch, std::nullopt) };
        return outcome;
    }
    return checkHostValues(store, HostFailureKind::ResultMismatch, results, type.results);
}

} // namespace isoline::runtime
