// SPDX-License-Identifier: Apache-2.0
#pragma once
// Asynchronous host functions and the explicit event loop (P12 D11, D12): a host function that completes
// later, from any thread, and the calls an embedder starts, drives and cancels itself.

#include <cstdint>
#include <expected>
#include <memory>

#include <isoline/api/Types.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/HostCalls.hpp>
#include <isoline/component/runtime/Scheduler.hpp>

namespace isoline::component::api
{

class ComponentStore;
class HostComponentContext;
struct StoreState;

/// Builds an asynchronous host function's results, on the store's thread, once (IHostCompletion::resolve()).
using runtime::ResultProducer;

/// The host's end of one call of an asynchronous host function: what settles it, from any thread.
using runtime::IHostCompletion;

/// A component function the host implements that may complete later, from any thread (P12 D11): one of an
/// async type (Linker::defineAsyncFunction()). A guest's sync lower of it blocks the guest's thread until it
/// completes; an async lower returns a subtask. The host sees no difference.
class IAsyncHostComponentFunction
{
  public:
    virtual ~IAsyncHostComponentFunction() = default;

    /// Starts the function. The host settles @p completion during the call or later, from any thread; results
    /// settled by the time it returns are delivered at once. It may call back into the store, as a
    /// synchronous host function may, and start calls of its own (ComponentStore::callAsync()), but not run
    /// the store's loop (LoopReentered).
    /// @param context The store the call runs in. Not for another thread, nor for after the return: work that
    ///        needs the store later is deferred to its loop (HostComponentContext::deferToNextTurn()).
    /// @param args The arguments, one root per parameter, the function's to keep; it may end them on any
    ///        thread. The owns among them are the host's, however the call ends.
    /// @param completion The host's end of the call; never null. Ended unsettled, it abandons the call.
    /// @return Nothing once it started; or the host's failure, which ends the call, whatever becomes of
    ///         @p completion, and locks the store down.
    [[nodiscard]] virtual std::expected<void, isoline::api::HostFailure> start(
        HostComponentContext& context,
        canonical::Values args,
        std::shared_ptr<IHostCompletion> completion) noexcept = 0;

  protected:
    IAsyncHostComponentFunction() = default;
    IAsyncHostComponentFunction(IAsyncHostComponentFunction const&) = default;
    IAsyncHostComponentFunction& operator=(IAsyncHostComponentFunction const&) = default;
    IAsyncHostComponentFunction(IAsyncHostComponentFunction&&) = default;
    IAsyncHostComponentFunction& operator=(IAsyncHostComponentFunction&&) = default;
};

/// What one turn of the store's loop did (ComponentStore::tick()): definitions.py's Store.tick.
using TickResult = runtime::TickOutcome;

/// How ComponentStore::runUntil() ended: the call resolved (Done), or nothing can change without the host
/// (Idle): no thread is ready and no host completion outstanding, as Wasmtime's run_concurrent returns
/// pending.
using RunOutcome = runtime::RunOutcome;

/// Where a call the embedder started (ComponentStore::callAsync()) stands.
enum class PendingState : uint8_t
{
    Running,   ///< It has not resolved: the store's loop runs it on.
    Returned,  ///< It returned: its results are there to take.
    Cancelled, ///< It resolved cancelled, as its caller asked (PendingCall::cancel()).
    Failed,    ///< It never will: its store locked down, or is gone.
};

/// A call the embedder started and has not taken the outcome of (ComponentStore::callAsync()): its results,
/// or its cancellation. Move-only, and weak to its store as a ComponentInstance is: the store keeps what the
/// call holds (its arguments until the callee takes them, its results until they are taken), so that both
/// end with the store, wherever the handle is then. Its end lets go of the call, which runs on, what it
/// resolves with discarded (Wasmtime drops a call_concurrent future the same way).
class PendingCall
{
  public:
    PendingCall(PendingCall const&) = delete;
    PendingCall& operator=(PendingCall const&) = delete;
    /// Takes over @p other's call; @p other names none from then on.
    PendingCall(PendingCall&& other) noexcept;
    /// Lets go of the call this names (as the destructor), then takes over @p other's.
    PendingCall& operator=(PendingCall&& other) noexcept;
    /// Lets go of the call: it runs on, and nobody takes what it resolves with. A lifted callee's task still
    /// starts, with the arguments the store keeps, and its results are discarded as it returns, the owns
    /// among them orphaned to the store, which destroys them at its end or lockdown; an asynchronous host
    /// function's call never builds its results, and still counts as outstanding until the host settles it.
    /// The stream and future ends among results nobody takes (returned already, or once the call returns)
    /// are dropped, their writers and readers told DROPPED, as the ends of a host function's arguments the
    /// host never adopted are: none is held by nobody, beside ComponentLimits::maxHostOwns.
    ~PendingCall();

    /// Where the call stands. A handle moved from names no call: Failed.
    /// @return Its state.
    [[nodiscard]] PendingState state() const noexcept;

    /// The call's results, handed over once: the owns among them are the host's
    /// (ComponentStore::hostHolds()), and so are the stream and future ends among them, held by the store
    /// for no handle until HostStream::adopt() or HostFuture::adopt() claims one. Both count against
    /// ComponentLimits::maxHostOwns; past that cap the store locks down and the call fails ResourceExhausted.
    /// @return Them; or NotResolved while it runs and once they were taken, Cancelled when it was cancelled,
    ///         LockedDown when its store locked down before it resolved, StoreDeleted once the store is gone,
    ///         ResourceExhausted past maxHostOwns.
    [[nodiscard]] std::expected<canonical::Values, ComponentCallError> takeResults() noexcept;

    /// Asks for the call's cancellation (definitions.py's Store.invoke on_cancel, D13): a callee that has not
    /// started is cancelled at once; a started one learns of it as the reference says (an asynchronous host
    /// function through its IHostCompletion::onCancel() callback, which runs now), and resolves cancelled or
    /// returns anyway, in this call or a later turn of the loop. Nothing for a call that resolved, or one
    /// cancelled before. From inside a host function too.
    /// @return Nothing; or LockedDown, StoreDeleted, or the failure of what the request ran, which locks the
    ///         store down.
    [[nodiscard]] std::expected<void, ComponentCallError> cancel() noexcept;

  private:
    friend class ComponentStore;

    /// The call @p id of @p state.
    PendingCall(StoreState& state, uint64_t id) noexcept;

    /// Its store's state; null once the store is gone.
    [[nodiscard]] StoreState* live() const noexcept;

    /// Lets go of the call it names, if its store lives, and names none.
    void reset() noexcept;

    std::weak_ptr<void const> _alive; ///< The store's alive-token; expired once the store is gone.
    StoreState* _state;               ///< The store's state, read only while _alive holds.
    uint64_t _id;                     ///< The call's id in its store (StoreState::pendingCalls); 0 for none.
};

} // namespace isoline::component::api
