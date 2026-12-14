// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/HostCall.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::runtime
{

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
    auto const cost = hostFrameCost(type);
    if (auto const charged = store.chargeFrame(cost); !charged)
        return std::unexpected { Abrupt { charged.error() } };
    for (auto const& arg: args)
        store.markEscaped(arg);
    std::ranges::transform(type.results, results.begin(), defaultValue);
    auto const& calledOn = std::as_const(store).executionContext();
    auto const done = [&] {
        auto const scope = HostCallScope { store, function.host->origin() };
        auto context = HostContext { store, executor, caller };
        return checkHostOutcome(store, type, function.host->call(context, args, results), results);
    }();
    // A host function that switched the store's stack switched back before it returned (P12 D6): the guest
    // that called it goes on under its own stack's state, in every engine.
    auto const& returnedOn = std::as_const(store).executionContext();
    ISOLINE_PRECONDITION(&returnedOn == &calledOn);
    store.releaseFrame(cost);
    // An unwinding stack (P12 D13) returns its trap as it is: no observer sees the return, and no interrupt
    // replaces the trap. It is the rare case, so the poll stays on the common path's straight line; and the
    // stack is asked through the context just loaded for the check above, the one it was called on, so that
    // no other value lives across the host's call (D20).
    if (!returnedOn.isUnwinding()) [[likely]]
        if (auto const polled = store.poll(PollSite::HostReturn); !polled)
            return std::unexpected { Abrupt { polled.error() } };
    // A host's null result enters as its hierarchy's bottom, as every engine stores it: checked first, so
    // its heap is one checkValues() accepts.
    if (done)
        normalizeNulls(results);
    return done;
}

} // namespace isoline::runtime
