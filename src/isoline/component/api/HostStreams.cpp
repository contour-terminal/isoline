// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/api/HostStreams.hpp>

#include <core/Assert.hpp>

#include <expected>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include <isoline/component/api/StoreDetail.hpp>
#include <isoline/component/canonical/Trap.hpp>

namespace isoline::component::api
{

namespace
{
    /// The state of @p store, when it may take a host end's operation: not gone, not locked down.
    [[nodiscard]] std::expected<StoreState*, ComponentCallError> usableState(ComponentStore& store)
    {
        auto* const state = HostEndAccess::stateOf(store);
        if (state == nullptr)
            return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
        if (store.isLockedDown())
            return std::unexpected { callError(ComponentCallFailure::LockedDown) };
        return state;
    }

    /// The idle readable end of @p readable kind the store holds as @p hold names it (0: for no handle);
    /// else null.
    [[nodiscard]] runtime::End* heldEnd(StoreState& state,
                                        canonical::EndValue end,
                                        uint64_t hold,
                                        runtime::WaitableKind readable) noexcept
    {
        auto* const found = state.runtime.ends().find(end);
        if (found == nullptr || found->hostHold() != hold || found->kind() != readable
            || found->state() != runtime::EndState::Idle)
            return nullptr;
        return found;
    }
} // namespace

std::expected<void, canonical::Trap> detail::releaseHostOwns(StoreState& state,
                                                             std::span<canonical::ResourceValue const> owns)
{
    if (!release(state, owns))
        return std::unexpected { canonical::trapOf(canonical::TrapCode::HostEndFailed) };
    return {};
}

void detail::returnHostOwns(StoreState& state, std::span<canonical::ResourceValue const> owns) noexcept
{
    state.returned(owns);
}

std::expected<void, canonical::Trap> detail::holdHostOwns(StoreState& state,
                                                          std::span<canonical::ResourceValue const> owns)
{
    auto held = hold(state, owns);
    if (!held)
        // In no table, and the host cannot hold them: the store destroys them as it locks down (D13).
        state.runtime.resources().adoptOrphans(owns);
    return held;
}

std::expected<HostEndClaim, ComponentCallError> HostEndAccess::create(
    ComponentStore& store, runtime::WaitableKind readable, std::shared_ptr<runtime::IHostEndpoint> endpoint)
{
    auto usable = usableState(store);
    if (!usable)
        return std::unexpected { std::move(usable.error()) };
    auto& state = **usable;
    auto& ends = state.runtime.ends();
    if (state.hostOwnCount + ends.hostHeld() + 1 > state.limits.maxHostOwns)
        return std::unexpected { callError(
            ComponentCallFailure::ResourceExhausted,
            canonical::trapOf(canonical::TrapCode::HostOwns, state.limits.maxHostOwns)) };
    // No instance holds either end: the elements are the host's, identified once a guest takes the readable
    // end (ResourceOperations::lowerEnd() asks the endpoint).
    auto made = ends.newPair(readable, runtime::ElementType {}, std::nullopt);
    if (!made)
        return std::unexpected { callError(ComponentCallFailure::ResourceExhausted,
                                           std::move(made.error())) };
    auto const [readableEnd, writableEnd] = *made;
    auto const dropPair = [&] noexcept {
        ends.find(writableEnd)->dropUnchecked();
        ends.find(readableEnd)->dropUnchecked();
    };
    auto attached = std::expected<void, canonical::Trap> {};
    try
    {
        attached = ends.attachHost(writableEnd, std::move(endpoint), state.runtime.completions());
    }
    catch (...)
    {
        // The heap had no room for the host's peer: the pair goes again, nothing made.
        dropPair();
        throw;
    }
    if (!attached)
    {
        dropPair();
        return std::unexpected { callError(ComponentCallFailure::ResourceExhausted,
                                           std::move(attached.error())) };
    }
    auto const hold = state.nextHostEndHold++;
    ends.find(readableEnd)->holdForHost(hold);
    return HostEndClaim { .end = readableEnd, .hold = hold };
}

std::expected<HostEndClaim, ComponentCallError> HostEndAccess::adopt(ComponentStore& store,
                                                                     canonical::EndValue end,
                                                                     runtime::WaitableKind readable)
{
    auto usable = usableState(store);
    if (!usable)
        return std::unexpected { std::move(usable.error()) };
    auto& state = **usable;
    auto* const found = heldEnd(state, end, 0, readable);
    if (found == nullptr)
        return std::unexpected { detail::notHeldEnd(
            "not an idle end of this kind the store holds for no handle") };
    auto const hold = state.nextHostEndHold++;
    found->holdForHost(hold);
    return HostEndClaim { .end = end, .hold = hold };
}

std::expected<void, ComponentCallError> HostEndAccess::pipe(ComponentStore& store,
                                                            HostEndClaim const& claim,
                                                            runtime::WaitableKind readable,
                                                            std::shared_ptr<runtime::IHostEndpoint> endpoint)
{
    auto usable = usableState(store);
    if (!usable)
        return std::unexpected { std::move(usable.error()) };
    auto& state = **usable;
    auto* const found = heldEnd(state, claim.end, claim.hold, readable);
    // Its writer must be a guest's (a host's own stream is not piped to the host), of the consumer's
    // elements.
    if (found == nullptr || found->otherHostPeer() != nullptr || found->elementType().arena == nullptr
        || !endpoint->accepts(*found->elementType().arena, found->elementType().element))
        return std::unexpected { detail::notHeldEnd(
            "not an idle end the handle holds, written by a guest, of its elements") };
    if (!found->isLinked())
    {
        // Its writer dropped already: no copy will ever reach the consumer. The end drops now, and the
        // endpoint, the consumer's last owner, goes with this call, as both do once a writer drops after the
        // pipe (End::dropUnchecked()); else they would wait for the store's end.
        found->dropUnchecked();
        return {};
    }
    if (auto attached =
            state.runtime.ends().attachHost(claim.end, std::move(endpoint), state.runtime.completions());
        !attached)
        return std::unexpected { callError(ComponentCallFailure::ResourceExhausted,
                                           std::move(attached.error())) };
    found->endHostHold();
    return {};
}

std::expected<void, ComponentCallError> HostEndAccess::close(ComponentStore& store,
                                                             HostEndClaim const& claim,
                                                             runtime::WaitableKind readable)
{
    auto usable = usableState(store);
    if (!usable)
        return std::unexpected { std::move(usable.error()) };
    auto& state = **usable;
    auto* const found = heldEnd(state, claim.end, claim.hold, readable);
    if (found == nullptr)
        return std::unexpected { detail::notHeldEnd("not an idle end the handle holds") };
    found->dropUnchecked();
    return {};
}

void HostEndAccess::abandon(StoreState& state, HostEndClaim const& claim) noexcept
{
    // A locked-down store ends what is left itself; an end handed on or taken holds this claim no more.
    if (state.owner == nullptr || state.owner->isLockedDown())
        return;
    auto* const found = state.runtime.ends().find(claim.end);
    if (found == nullptr || found->hostHold() != claim.hold)
        return;
    if (found->state() == runtime::EndState::Idle)
        found->dropUnchecked();
    // uncovered-begin(defence)
    else
        found->endHostHold();
    // uncovered-end(defence)
}

canonical::EndValue HostEndAccess::handOver(StoreState& state, HostEndClaim const& claim) noexcept
{
    if (auto* const found = state.runtime.ends().find(claim.end);
        found != nullptr && found->hostHold() == claim.hold)
        found->holdForHost(0);
    return claim.end;
}

std::expected<Progress, isoline::runtime::HostFailure> HostEndAccess::settle(
    StoreState& state,
    std::expected<Progress, isoline::runtime::HostFailure> answer,
    std::optional<canonical::Trap> const& failure,
    Finish finish,
    runtime::IElementBuffer const& buffer) noexcept
{
    // Wasmtime 51 refuses both: a cancellation nobody asked for, and a completion of a copy that moved
    // nothing, over all its asks, when asked for something (futures_and_streams.rs:2779-2792, :2926-2939; its
    // guest would ask again and spin). The runtime traps them either way.
    auto const mismatched =
        answer
        && ((*answer == Progress::Cancelled && finish == Finish::No)
            || (*answer == Progress::Completed && buffer.progress() == 0 && buffer.remain() > 0));
    auto recorded = std::optional<ComponentCallError> {};
    if (failure)
        recorded = callError(ComponentCallFailure::Trap, *failure);
    else if (!answer)
        recorded = callError(ComponentCallFailure::HostFailure, answer.error());
    else if (mismatched)
        recorded = callError(
            ComponentCallFailure::HostFailure,
            isoline::runtime::HostFailure { .kind = isoline::runtime::HostFailureKind::ResultMismatch,
                                            .code = 0,
                                            .mismatch = std::nullopt });
    if (!recorded)
        return answer;
    // The first failure of a call is the one it reports.
    if (!state.pendingFailure)
        state.pendingFailure = std::move(*recorded);
    return std::unexpected { detail::pendingMarker() };
}

} // namespace isoline::component::api
