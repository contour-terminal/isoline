// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/HostCall.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Inline.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::runtime
{

namespace
{
    /// One host frame of @p cost around @p call (callHostFunction()'s and callTypedHost()'s order): charged,
    /// @p call run under a HostCallScope of @p origin, released, then the HostReturn poll, whose trap
    /// replaces the outcome.
    template <typename Call>
    [[nodiscard]] std::expected<void, Abrupt> runHostFrame(Store& store,
                                                           uint64_t cost,
                                                           HostOrigin origin,
                                                           Call const& call) noexcept
    {
        if (auto const charged = store.chargeFrame(cost); !charged)
            return std::unexpected { Abrupt { charged.error() } };
        auto const& calledOn = std::as_const(store).executionContext();
        auto const done = [&] {
            auto const scope = HostCallScope { store, origin };
            return call();
        }();
        // A host function that switched the store's stack switched back before it returned (P12 D6): the
        // guest that called it goes on under its own stack's state, in every engine.
        auto const& returnedOn = std::as_const(store).executionContext();
        ISOLINE_PRECONDITION(&returnedOn == &calledOn);
        store.releaseFrame(cost);
        // An unwinding stack (P12 D13) returns its trap as it is: no observer sees the return, and no
        // interrupt replaces the trap. It is the rare case, so the poll stays on the common path's straight
        // line; and the stack is asked through the context just loaded for the check above, the one it was
        // called on, so that no other value lives across the host's call (D20).
        if (!returnedOn.isUnwinding()) [[likely]]
        {
            if (auto const polled = store.poll(PollSite::HostReturn); !polled) [[unlikely]]
            {
                // A guest call the host made may have left a collection paused (D7), which completes before
                // guest code runs again, polling as a guest entry does. A collection pauses only where a poll
                // meets the store's interrupt (CollectionStop: a collection's polls charge no steps), and an
                // interrupt is never cleared (InterruptState), so a paused collection is met only here, where
                // the poll ends the call: a call the poll lets through pays nothing for GC.
                if (auto const completed = store.completePausedCollection(garbagecollection::PollMode::Polls);
                    !completed)
                    return std::unexpected { Abrupt { completed.error() } };
                return std::unexpected { Abrupt { polled.error() } };
            }
        }
        return done;
    }

    /// A generic host function's call of @p hostArgs in one host frame: @p args escaped, @p results set to
    /// their types' defaults and handed to the host, an abrupt end checked (checkHostAbrupt()).
    [[nodiscard]] std::expected<void, Abrupt> runHostFunction(Store& store,
                                                              ICodeExecutor& executor,
                                                              FunctionInstance const& function,
                                                              binary::FuncType const& type,
                                                              std::optional<uint32_t> caller,
                                                              std::span<Value const> args,
                                                              std::span<Value const> hostArgs,
                                                              std::span<Value> results) noexcept
    {
        return runHostFrame(store, hostFrameCost(type), function.host->origin(), [&] {
            for (auto const& arg: args)
                store.markEscaped(arg);
            std::ranges::transform(type.results, results.begin(), [&store](binary::ValueType const& result) {
                return defaultValue(result, StoreKinds { &store });
            });
            auto context = HostContext { store, executor, caller };
            return function.host->call(context, hostArgs, results).transform_error([&](Abrupt abrupt) {
                return checkHostAbrupt(std::as_const(store), abrupt);
            });
        });
    }

    /// Takes a generic host function's @p results past its return, a safepoint (D5) at which they are still
    /// handles, rooted in the call's scope: resolved past it, then checked against @p type (checkValues()
    /// reads an object's type through its offset), a null as its hierarchy's bottom, as every engine stores
    /// it.
    [[nodiscard]] std::expected<void, Abrupt> takeHostResults(Store& store,
                                                              binary::FuncType const& type,
                                                              std::span<Value> results) noexcept
    {
        if (auto const safe = store.hostReturnSafepoint(); !safe)
            return std::unexpected { Abrupt { safe.error() } };
        // Only a result that holds an object has a handle to resolve.
        if (std::ranges::any_of(results, holdsObject) && !resolveFromHost(store.hostRoots(), results))
            return std::unexpected { Abrupt { HostFailure {
                .kind = HostFailureKind::ResultMismatch, .code = 0, .mismatch = std::nullopt } } };
        if (auto const checked = checkHostOutcome(store, type, {}, results); !checked)
            return checked;
        normalizeNulls(results, StoreKinds { &store });
        return {};
    }

    /// What every concrete type of a store without object types is (Store::hasObjectTypes()): a function
    /// type, so that the defaults and nulls of its host calls need no lookup.
    [[nodiscard]] constexpr binary::CompositeKind functionKind(uint32_t /*typeIndex*/) noexcept
    {
        return binary::CompositeKind::Func;
    }

    /// The results of a host function that interned its store's first object type while it ran
    /// (callWithoutObjects()): they may be handles, resolved here, in its frame, past which no collection
    /// runs before the guest reads them but where the HostReturn poll ends the call; then checked, and their
    /// nulls stored as their hierarchies' bottoms.
    [[nodiscard]] ISOLINE_COLD std::expected<void, Abrupt> takeFirstObjectResults(
        Store& store,
        binary::FuncType const& type,
        std::expected<void, Abrupt> const& outcome,
        std::span<Value> results) noexcept
    {
        if (!outcome)
            return std::unexpected { checkHostAbrupt(std::as_const(store), outcome.error()) };
        if (std::ranges::any_of(results, holdsObject) && !resolveFromHost(store.hostRoots(), results))
            return std::unexpected { Abrupt { HostFailure {
                .kind = HostFailureKind::ResultMismatch, .code = 0, .mismatch = std::nullopt } } };
        return checkHostOutcome(store, type, {}, results).transform([&] {
            normalizeNulls(results, StoreKinds { &store });
        });
    }

    /// callHostFunction() in a store without object types, where no value is a GC object: no handles, no
    /// root scope, no safepoint at the host's return (it would prove handles rooted, and there are none),
    /// the results checked in the frame, as before GC. Such a store has exceptions all the same: those the
    /// host borrows are pinned for the call alone (BorrowedRoots).
    [[nodiscard]] std::expected<void, Abrupt> callWithoutObjects(Store& store,
                                                                 ICodeExecutor& executor,
                                                                 FunctionInstance const& function,
                                                                 binary::FuncType const& type,
                                                                 std::optional<uint32_t> caller,
                                                                 std::span<Value const> args,
                                                                 std::span<Value> results) noexcept
    {
        auto const done = runHostFrame(store, hostFrameCost(type), function.host->origin(), [&] {
            for (auto const& arg: args)
                store.markEscaped(arg);
            std::ranges::transform(type.results, results.begin(), [](binary::ValueType const& result) {
                return defaultValue(result, functionKind);
            });
            auto borrowed = BorrowedRoots { store.innermostRootScope() };
            auto context = HostContext { store, executor, caller, &borrowed };
            auto const outcome = function.host->call(context, args, results);
            if (store.hasObjectTypes()) [[unlikely]]
                return takeFirstObjectResults(store, type, outcome, results);
            return checkHostOutcome(store, type, outcome, results);
        });
        // A host's null result enters as its hierarchy's bottom, as every engine stores it: checked first, so
        // its heap is one checkValues() accepts. (Those takeFirstObjectResults() stored are bottoms already.)
        if (done)
            normalizeNulls(results, functionKind);
        return done;
    }

    /// callHostFunction() in a store with object types (Store::hasObjectTypes()). Out of line and laid out
    /// apart, so that the call of a store without them, which never takes it, keeps the frame it had before
    /// GC.
    [[nodiscard]] ISOLINE_COLD std::expected<void, Abrupt> callWithObjects(Store& store,
                                                                           ICodeExecutor& executor,
                                                                           FunctionInstance const& function,
                                                                           binary::FuncType const& type,
                                                                           std::optional<uint32_t> caller,
                                                                           std::span<Value const> args,
                                                                           std::span<Value> results) noexcept
    {
        // The host sees handles, never offsets (D9): every object among the arguments is rooted in the call's
        // own scope for as long as it runs, and every object among its results is its handle until they are
        // resolved, after the last collection before the guest reads them. Only a call with an object pays
        // for a copy.
        auto& roots = store.hostRoots();
        auto scope = HostRootScope { roots, store.innermostRootScope() };
        auto handles = std::vector<Value> {};
        auto hostArgs = args;
        if (std::ranges::any_of(args, holdsObject))
        {
            handles.assign(args.begin(), args.end());
            if (!rootForHost(roots, &scope, handles))
                return std::unexpected { Abrupt { Trap { TrapCode::AllocationLimitExceeded } } };
            hostArgs = handles;
        }
        return runHostFunction(store, executor, function, type, caller, args, hostArgs, results)
            .and_then([&] { return takeHostResults(store, type, results); });
    }

    /// Makes @p access in @p slots, a component thread's: a get's value to @p results, a set's from @p args.
    void accessContextSlot(uint64_t* slots,
                           ContextSlotAccess access,
                           std::span<Value const> args,
                           std::span<Value> results) noexcept
    {
        ISOLINE_PRECONDITION(slots != nullptr);
        ISOLINE_PRECONDITION(access.slot < ContextSlotCount);
        auto& slot = std::span { slots, ContextSlotCount }[access.slot];
        auto const isWide = access.width == ContextSlotWidth::Bits64;
        switch (access.direction)
        {
            case ContextSlotDirection::Get:
                ISOLINE_PRECONDITION(args.empty() && results.size() == 1);
                results[0] = isWide ? Value { I64 { .bits = slot } }
                                    : Value { I32 { .bits = static_cast<uint32_t>(slot) } };
                return;
            case ContextSlotDirection::Set:
                ISOLINE_PRECONDITION(args.size() == 1 && results.empty());
                slot = isWide ? std::get<I64>(args[0]).bits : uint64_t { std::get<I32>(args[0]).bits };
                return;
        }
    }

    /// The function of `context.get` or `context.set` (makeContextSlotFunction()).
    class ContextSlotFunction final: public IHostFunction
    {
      public:
        explicit ContextSlotFunction(ContextSlotAccess access) noexcept: _access { access } {}

        /// The same access, for a caller that did not ask for contextSlot(): no engine is one.
        [[nodiscard]] std::expected<void, Abrupt> call(HostContext& context,
                                                       std::span<Value const> args,
                                                       std::span<Value> results) noexcept override
        {
            accessContextSlot(context.store().contextSlots(), _access, args, results);
            return {};
        }

        [[nodiscard]] std::optional<ContextSlotAccess> contextSlot() const noexcept override
        {
            return _access;
        }

      private:
        ContextSlotAccess _access; ///< What it reads or writes.
    };
} // namespace

std::expected<void, Abrupt> callHostFunction(Store& store,
                                             ICodeExecutor& executor,
                                             FunctionInstance const& function,
                                             std::optional<uint32_t> caller,
                                             std::span<Value const> args,
                                             std::span<Value> results) noexcept
{
    ISOLINE_PRECONDITION(function.host != nullptr);
    auto const& type = store.type(function.typeId);
    ISOLINE_INVARIANT(args.size() == type.params.size());
    ISOLINE_INVARIANT(results.size() == type.results.size());
    // A store that never interned a struct or array type holds no GC object (Store::hasObjectTypes()), so
    // no argument is one: the call hands no handle and opens no root scope, paying nothing for GC. A handle
    // the host takes after interning the store's first such type while it runs lives in the scope outside
    // the call, as one taken outside any call does.
    if (!store.hasObjectTypes()) [[likely]]
        return callWithoutObjects(store, executor, function, type, caller, args, results);
    return callWithObjects(store, executor, function, type, caller, args, results);
}

std::expected<void, Abrupt> callTypedHost(Store& store,
                                          ICodeExecutor& executor,
                                          std::optional<uint32_t> caller,
                                          uint64_t cost,
                                          TypedHostBody body,
                                          void* data) noexcept
{
    auto const frame = [&] {
        return runHostFrame(store, cost, HostOrigin::Embedder, [&] {
            // Its results are numbers, so of what it borrows only an exception it throws is needed past its
            // return, unpinned: no allocation, and no collection the call survives, comes before the executor
            // unwinds with it.
            auto borrowed = BorrowedRoots { store.innermostRootScope() };
            auto context = HostContext { store, executor, caller, &borrowed };
            // Its numbers need no check, their types being static; an exception it throws does
            // (checkHostAbrupt()), as checkHostOutcome() checks a generic host function's.
            return body(context, data).transform_error([&](Abrupt abrupt) {
                return checkHostAbrupt(std::as_const(store), abrupt);
            });
        });
    };
    // The exceptions it borrows are pinned for the call alone (BorrowedRoots), in every store. In a store
    // without object types it pays nothing more for GC, as callWithoutObjects() does not. In one with them it
    // opens the call's own root scope, as callWithObjects() does: the handle of an object a re-entry returned
    // is released when the call returns, not kept for the store's life (D9). And its return is a
    // safepoint (D5), as a generic host function's is (takeHostResults()); its numbers hold no handle.
    if (!store.hasObjectTypes()) [[likely]]
        return frame();
    auto const scope = HostRootScope { store.hostRoots(), store.innermostRootScope() };
    return frame().and_then([&]() -> std::expected<void, Abrupt> {
        if (auto const safe = store.hostReturnSafepoint(); !safe)
            return std::unexpected { Abrupt { safe.error() } }; // uncovered(typed-return-collection-stopped)
        return {};
    });
}

std::shared_ptr<IHostFunction> makeContextSlotFunction(ContextSlotAccess access)
{
    ISOLINE_PRECONDITION(access.slot < ContextSlotCount);
    return std::make_shared<ContextSlotFunction>(access);
}

void callContextSlot(Store& store,
                     ContextSlotAccess access,
                     std::span<Value const> args,
                     std::span<Value> results) noexcept
{
    accessContextSlot(store.contextSlots(), access, args, results);
}

} // namespace isoline::runtime
