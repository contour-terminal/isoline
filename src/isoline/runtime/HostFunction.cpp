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

    /// Whether a call's arguments may hold a reference, as checkCall() found them: what decides whether a
    /// null among them has to be normalized on entry (invokeChecked()).
    enum class ReferenceArguments : uint8_t
    {
        None, ///< Numbers and vectors only: the function has no reference parameter.
        Some, ///< The function has a reference parameter, so a null may need its stored form.
    };

    /// Whether a call of @p function with @p args and room for @p resultCount results may enter it.
    /// @return Whether its arguments may hold a reference, or the HostFailure{ArgumentMismatch} it is refused
    ///         with.
    [[nodiscard]] std::expected<ReferenceArguments, Abrupt> checkCall(Store const& store,
                                                                      FuncAddr function,
                                                                      std::span<Value const> args,
                                                                      std::size_t resultCount) noexcept
    {
        if (function >= store.functionCount())
            return std::unexpected { mismatchFailure(HostFailureKind::ArgumentMismatch, std::nullopt) };
        auto const& type = store.functionType(function);
        // Numbers of their params' kinds, the common call, need no reference check: answered here, apart
        // from checkHostValues()'s small std::expected, which GCC builds in memory narrow and reads back
        // whole, a load no store forwards to, a stall of every call. Of their params' kinds and holding no
        // reference, they are the arguments of a function without a reference parameter.
        if (resultCount == type.results.size() && haveKinds(args, type.params)
            && std::ranges::none_of(args,
                                    [](Value const& value) { return std::holds_alternative<Ref>(value); }))
            return ReferenceArguments::None;
        return checkHostValues(store, HostFailureKind::ArgumentMismatch, args, type.params)
            .and_then([&]() -> std::expected<ReferenceArguments, Abrupt> {
                if (resultCount == type.results.size())
                    return ReferenceArguments::Some;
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
    auto& memory = _store->memory(memories[index]);
    if (memory.shared() != nullptr)
        return std::nullopt;
    return memory.bytes();
}

std::shared_ptr<SharedLinearMemory> HostContext::callerSharedLinearMemory(uint32_t index) const noexcept
{
    if (!_callerInstance)
        return nullptr;
    auto const& memories = _store->moduleInstance(*_callerInstance).memories;
    if (index >= memories.size())
        return nullptr;
    return _store->memory(memories[index]).shared();
}

InvocationResult invokeChecked(Store& store,
                               ICodeExecutor& executor,
                               FuncAddr function,
                               std::span<Value const> const& args,
                               std::span<Value> const& results) noexcept
{
    auto const checked = checkCall(store, function, args, results.size());
    if (!checked)
        return InvocationResult { .entry = Entry::Refused,
                                  .outcome = std::unexpected { checked.error() },
                                  .refusedGrowth = {} };
    // Past the nesting limit the invocation counts as entered and traps, as a call too deep does.
    if (auto const nesting = store.checkInvocationNesting(); !nesting)
        return InvocationResult { .entry = Entry::Entered,
                                  .outcome = std::unexpected { Abrupt { nesting.error() } },
                                  .refusedGrowth = {} };
    // A call made at the depth a SharedInvocationScope holds a record at records into that record.
    auto const isHeldDirectly = store.heldInvocationDepth() == store.invocationDepth();
    // The invocation holds the store's context, loaded once: what the refusal scope and the record read,
    // since no call below makes another current (checked at its end).
    auto const invocation = InvocationScope { store };
    auto scope = std::optional<RefusalScope> {};
    if (!isHeldDirectly)
        scope.emplace(invocation.context());
    // A paused collection is completed before guest code runs (D7): it may pause again, the call trapping.
    if (auto const completed = store.completePausedCollection(garbagecollection::PollMode::Polls); !completed)
        return InvocationResult { .entry = Entry::Entered,
                                  .outcome = std::unexpected { Abrupt { completed.error() } },
                                  .refusedGrowth = invocation.context().growthRecord() };
    // Initializers run in order, so the record is read after the invocation, while the scope holds it.
    auto const enter = [&](std::span<Value const> entryArgs) {
        return InvocationResult { .entry = Entry::Entered,
                                  .outcome = executor.invoke(store, function, entryArgs, results),
                                  .refusedGrowth = invocation.context().growthRecord() };
    };
    // A host's null enters as its hierarchy's bottom, as every engine stores it: here, the one checked entry
    // into a guest or a host function, for every engine. Only a function with a reference parameter can be
    // passed one, so only its arguments are scanned, and only a null that is not yet stored so is copied.
    if (*checked == ReferenceArguments::None
        || std::ranges::all_of(args, [](Value const& value) { return isStoredForm(value); }))
        return enter(args);
    auto stored = std::vector<Value>(args.begin(), args.end());
    normalizeNulls(stored, StoreKinds { &store });
    return enter(stored);
}

Abrupt checkHostAbrupt(Store const& store, Abrupt abrupt) noexcept
{
    auto const* thrown = std::get_if<Thrown>(&abrupt);
    if (thrown && !store.isLiveException(thrown->exception))
        return mismatchFailure(HostFailureKind::ResultMismatch, std::nullopt);
    return abrupt;
}

std::expected<void, Abrupt> checkHostOutcome(Store const& store,
                                             binary::FuncType const& type,
                                             std::expected<void, Abrupt> outcome,
                                             std::span<Value const> results) noexcept
{
    if (!outcome)
        return std::unexpected { checkHostAbrupt(store, outcome.error()) };
    return checkHostValues(store, HostFailureKind::ResultMismatch, results, type.results);
}

} // namespace isoline::runtime
