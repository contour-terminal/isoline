// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/HostCall.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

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
            // A guest call the host made may have left a collection paused (D7): it completes before guest
            // code runs again, polling as a guest entry does.
            if (auto const completed = store.completePausedCollection(garbagecollection::PollMode::Polls);
                !completed)
                return std::unexpected { Abrupt { completed.error() } };
            if (auto const polled = store.poll(PollSite::HostReturn); !polled)
                return std::unexpected { Abrupt { polled.error() } };
        }
        return done;
    }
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
    // The host sees handles, never offsets (D9): every object among the arguments is rooted in the call's own
    // scope for as long as it runs, and every object among its results is its handle until they are resolved,
    // after the last collection before the guest reads them. Only a call with an object pays for a copy.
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
    auto const done = runHostFrame(store, hostFrameCost(type), function.host->origin(), [&] {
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
    if (!done)
        return done;
    // The host's return is a safepoint (D5): its results are still handles, rooted in the call's scope.
    if (auto const safe = store.hostReturnSafepoint(); !safe)
        return std::unexpected { Abrupt { safe.error() } };
    // Past the last collection before the guest reads them, they are resolved, then checked (checkValues()
    // reads an object's type through its offset). Only results that hold an object have one to resolve.
    if (std::ranges::any_of(results, holdsObject) && !resolveFromHost(roots, results))
        return std::unexpected { Abrupt {
            HostFailure { .kind = HostFailureKind::ResultMismatch, .code = 0, .mismatch = std::nullopt } } };
    if (auto const checked = checkHostOutcome(store, type, {}, results); !checked)
        return checked;
    // A host's null result enters as its hierarchy's bottom, as every engine stores it: checked first, so
    // its heap is one checkValues() accepts.
    normalizeNulls(results, StoreKinds { &store });
    return {};
}

std::expected<void, Abrupt> callTypedHost(Store& store,
                                          ICodeExecutor& executor,
                                          std::optional<uint32_t> caller,
                                          uint64_t cost,
                                          TypedHostBody body,
                                          void* data) noexcept
{
    return runHostFrame(store, cost, HostOrigin::Embedder, [&] {
        auto context = HostContext { store, executor, caller };
        // Its numbers need no check, their types being static; an exception it throws does
        // (checkHostAbrupt()), as checkHostOutcome() checks a generic host function's.
        return body(context, data).transform_error([&](Abrupt abrupt) {
            return checkHostAbrupt(std::as_const(store), abrupt);
        });
    });
}

} // namespace isoline::runtime
