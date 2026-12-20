// SPDX-License-Identifier: Apache-2.0
#pragma once
// A fiber (P12 D1, D3): an entry that runs on a stack of its own, suspends back to whoever resumed it, and is
// resumed again, possibly by another OS thread (D7: nothing thread-affine may be live across suspend()).

#include <core/Assert.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>

#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberSanitizer.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>

namespace isoline::fiber
{

/// What a resume asks of the fiber: suspend() returns it.
enum class ResumeSignal : uint8_t
{
    Continue, ///< Go on.
    Unwind,   ///< Unwind: the fiber's owner is going away (D13).
};

/// Where a fiber stands after resume() returns.
enum class FiberState : uint8_t
{
    Suspended, ///< It suspended: resume() continues it.
    Finished,  ///< Its entry returned: it never runs again.
};

/// A fiber: an entry on a stack of its own. Neither copied nor moved, since its backend holds its address.
class Fiber
{
  public:
    /// A fiber on the host's backend (backendOf(hostFiberBackend())).
    /// @param stack Its stack.
    /// @param entry What it runs on its first resume; an exception escaping it terminates, as std::thread's.
    /// @return It, not started; or Unsupported where the build has no backend, or the backend's refusal.
    [[nodiscard]] static std::expected<std::unique_ptr<Fiber>, FiberError> create(
        FiberStack stack, std::function<void(Fiber&)> entry);

    /// A fiber on @p backend.
    /// @param backend How it switches; must outlive it.
    /// @param stack Its stack.
    /// @param entry What it runs on its first resume; an exception escaping it terminates, as std::thread's.
    /// @return It, not started; Unsupported where @p backend's row refuses the shadow stack @p stack carries
    ///         (runsUnderItsShadowStack()); ShadowStackUnavailable where a reused stack's shadow stack cannot
    ///         be renewed; or the backend's refusal.
    [[nodiscard]] static std::expected<std::unique_ptr<Fiber>, FiberError> create(
        IFiberBackend& backend, FiberStack stack, std::function<void(Fiber&)> entry);

    /// A fiber on @p backend whose stack, should the backend refuse it, goes back to @p stacks rather than
    /// being freed: what a pool's caller wants, as a refusal then keeps the pooled stack.
    /// @param backend How it switches; must outlive it.
    /// @param stack Its stack, from @p stacks.
    /// @param entry What it runs on its first resume; an exception escaping it terminates, as std::thread's.
    /// @param stacks Where a refused fiber's stack goes back to.
    /// @return It, not started; or the backend's refusal, or ShadowStackUnavailable where a reused stack's
    ///         shadow stack cannot be renewed, the stack released to @p stacks.
    /// @throws std::bad_alloc When the fiber or its switcher cannot be allocated; the stack is released to
    ///         @p stacks then too.
    [[nodiscard]] static std::expected<std::unique_ptr<Fiber>, FiberError> create(
        IFiberBackend& backend,
        FiberStack stack,
        std::function<void(Fiber&)> entry,
        IFiberStackAllocator& stacks);

    Fiber(Fiber const&) = delete;
    Fiber(Fiber&&) = delete;
    Fiber& operator=(Fiber const&) = delete;
    Fiber& operator=(Fiber&&) = delete;
    /// Pre (checked): never started, or finished (D13: no fiber is freed with live frames).
    ~Fiber();

    /// Switches into the fiber: starts it, or continues it where it suspended, with suspend() returning
    /// @p signal. Pre (checked): neither running nor finished. Inline, as suspend(), so that the caller's
    /// call of the switch site is the only call above the switch: a switch returns into the other stack's
    /// calls, and every return above it mispredicts once per switch (D20).
    /// @param signal What suspend() returns in the fiber.
    /// @return Whether it suspended again or finished.
    [[nodiscard]] FiberState resume(ResumeSignal signal)
    {
        Require(_phase != Phase::Running && _phase != Phase::Finished);
        _signal = signal;
        _phase = Phase::Running;
        switchIntoFiber();
        return state();
    }

    /// Switches out of the fiber, back to its resumer. Pre (checked): called on this fiber, while it runs.
    /// @return The signal of the resume that continues it.
    [[nodiscard]] ResumeSignal suspend()
    {
        Require(_phase == Phase::Running);
        // A fiber that resumed another is running too: only the innermost one, on whose stack the caller is,
        // may switch out.
        Require(_switcher->runsTheCaller());
        _phase = Phase::Suspended;
        switchOutOfFiber();
        return _signal;
    }

    /// Its stack.
    /// @return It.
    [[nodiscard]] FiberStack const& stack() const noexcept { return _stack; }

    /// Where it stands: Suspended until it finishes (a fiber not yet started is Suspended too).
    /// @return Its state.
    [[nodiscard]] FiberState state() const noexcept
    {
        return _phase == Phase::Finished ? FiberState::Finished : FiberState::Suspended;
    }

    /// The stack back, for a pool or for another fiber: create() renews the shadow stack a finished fiber's
    /// entry spent. Pre (checked): never started, or finished.
    /// @param fiber The fiber, destroyed.
    /// @return Its stack.
    [[nodiscard]] static FiberStack retire(std::unique_ptr<Fiber> fiber) noexcept;

  private:
    /// Where a fiber is in its life.
    enum class Phase : uint8_t
    {
        Fresh,     ///< Never resumed.
        Running,   ///< Switched in: its code, or code it called, runs.
        Suspended, ///< Switched out by suspend().
        Finished,  ///< Its entry returned.
    };

    /// @param stack Its stack.
    /// @param entry What it runs.
    Fiber(FiberStack stack, std::function<void(Fiber&)> entry) noexcept;

    /// The backend's main: runs the entry of the Fiber @p argument points to, on its stack.
    /// @param argument The fiber.
    static void run(void* argument) noexcept;

    /// On the resumer: switches into the fiber, telling the sanitizer around the switch. A switch site (D7).
    void switchIntoFiber() noexcept;

    /// On the fiber: switches out to its resumer, telling the sanitizer around the switch. A switch site
    /// (D7).
    void switchOutOfFiber() noexcept;

    /// On the fiber, once its entry returned: switches out to its resumer for the last time, never returning,
    /// so that no frame of the fiber runs after the sanitizer was told it left (D7's switch site, as the
    /// others).
    [[noreturn]] void switchOutForGood() noexcept;

    /// Whether it may be destroyed or retired: never started, or finished.
    /// @return Whether it has no live frames.
    [[nodiscard]] bool hasNoLiveFrames() const noexcept;

    FiberStack _stack;                             ///< The stack it runs on.
    std::function<void(Fiber&)> _entry;            ///< What it runs.
    std::unique_ptr<IFiberSwitcher> _switcher;     ///< Its saved execution, as its backend keeps it.
    FiberSanitizer _sanitizer;                     ///< The build's sanitizer hooks.
    Phase _phase = Phase::Fresh;                   ///< Where it is in its life.
    ResumeSignal _signal = ResumeSignal::Continue; ///< What the last resume asked.
};

} // namespace isoline::fiber
