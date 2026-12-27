// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/fiber/Fiber.hpp>

namespace isoline::api
{
class Module;
class Store;
} // namespace isoline::api

namespace isoline::runtime
{
class IDebugHook;
} // namespace isoline::runtime

/// Guest debugging: a debugger is attached to one store of an engine with debug code
/// (api::EngineConfig::debugCode), stops its guest at breakpoints, after steps and on request, and asks its
/// client, an IDebugHandler, how to go on.
namespace isoline::debug
{

/// How a paused guest goes on. In a component store, "the guest" is here the thread that stopped, and an
/// outermost call one made while no guest code runs on that thread's stack (Debugger). A step ends at the
/// latest with the outermost call it began in, and at any stop reported before its end, for whatever reason,
/// that is not answered by Proceed.
///
/// At a StopReason::Trap the frame the guest is in now ends whatever the answer, and every frame of its call
/// into the guest with it: what goes on is a host function that made that call and does not pass the trap on.
///
/// An outermost call is one made while no guest code runs in the store. Where the embedder calls a host
/// function directly, each call into the guest that function makes is an outermost call of its own.
enum class ResumeKind : uint8_t
{
    /// It runs until something else stops it. A step in progress ends.
    Continue,
    /// It goes on as if this stop had not been, for a client that finds that a breakpoint is not to stop the
    /// guest: a condition that is false, a hit count not reached, a log point. A step in progress goes on.
    /// Where the guest is at this instruction for another reason too (StopReason), the handler is called
    /// again with that one, so a step that ends here is still reported. Else, and without a step in
    /// progress, it is as Continue. A step reported as ended does not go on.
    Proceed,
    /// It stops at the next instruction it runs, in whatever frame, but goes on while the frame it is in now
    /// stays within Resume::within.
    StepIn,
    /// It stops at the next instruction of the frame it is in now that is not within Resume::within, or, once
    /// that frame returned, tail-called or was unwound, in the nearest caller that goes on. It does not stop
    /// in what the frame calls.
    StepOver,
    /// It stops in the nearest caller that goes on, after its call or where it catches an exception.
    StepOut,
    /// It ends the whole outermost call with Trap{Interrupted}, and the store stays usable. A host function
    /// between two calls into the guest sees the inner one trap; should it go on, the guest is ended again at
    /// its next instruction. A host function the embedder called directly is not ended: what it calls next is
    /// another outermost call. At a StopReason::Trap, too, the outermost call ends with Trap{Interrupted},
    /// not with the trap reported. A component store is locked down by it, as by every trap.
    Terminate,
};

/// How a paused guest goes on.
struct Resume
{
    ResumeKind kind = ResumeKind::Continue; ///< How.

    /// For StepIn and StepOver, the module offsets the step goes on within, such as those of a source line;
    /// empty for a step of one instruction. The other kinds ignore it.
    std::vector<OffsetRange> within {};
};

/// The client of a debugger.
///
/// To skip code the client has no interest in (a library without debug information), its handler answers a
/// stop there with a StepIn within the whole function: the guest then stops when the function calls another,
/// a callback of the client's own code among them, and when it returns.
class IDebugHandler
{
  public:
    virtual ~IDebugHandler() = default;

    /// The guest stopped before an instruction, or trapped, and stays paused until this returns.
    ///
    /// It is called on the thread that runs the guest, from within the call into the store that runs it. A
    /// client that talks to its user on another thread waits here for the answer. Meanwhile:
    /// - this thread, and any other while this one waits for it, may read and write @p guest, set and clear
    ///   breakpoints, and request a pause;
    /// - this thread alone may call the guest (PausedGuest::call()), which has a step budget of its own, and
    ///   use the store itself (PausedGuest::store()), as a host function may. An api::RootScope around some
    ///   of the reading is part of the reading: whichever thread reads may open and end one.
    ///
    /// Guest code that runs meanwhile, however the client started it, stops nowhere and is not reported,
    /// whatever breakpoints, throws and traps it meets, and leaves a step in progress and a pause requested
    /// as they are. A call through the store itself rather than PausedGuest::call() is charged to the paused
    /// call's steps, and so may end it.
    ///
    /// The object handles and exceptions @p guest gave end as this returns (DebugValue).
    ///
    /// It runs on the stack of the thread that stopped. In a core module's store that
    /// is the calling thread's. In a component store it is as a rule a fiber's, whose room for host code is
    /// component::ComponentLimits::fiberHostReserveBytes, 1 MiB unless set. At a breakpoint of a plain
    /// program all but some 11 KB of it is left, but a guest that nests calls through the host deeply takes
    /// nearly all, and past the end the process ends. So this neither recurses deeply nor keeps large arrays
    /// there: a client that reads debug information does so on a thread of its own, for which this waits.
    ///
    /// It must not throw: an exception that leaves it terminates the process. It must not destroy the store
    /// or the debugger, and must not keep @p guest or anything it gave but copies.
    ///
    /// An interrupt raised meanwhile ends the guest only after this returned, at its next poll. A host whose
    /// watchdog interrupts a guest that runs too long must stop the clock for as long as this runs.
    /// @param guest The paused guest.
    /// @return How it goes on; at a StopReason::Trap, once the trap ended the call it arose in.
    [[nodiscard]] virtual Resume onStop(PausedGuest& guest) = 0;
};

/// Whether an outermost call into the guest stops at its first instruction.
enum class StopAtEntry : uint8_t
{
    No, ///< It does not.
    /// It does (StopReason::Entry): a start function too, and each call into the guest made by a host
    /// function the embedder called directly (ResumeKind). In a component store only a call that begins while
    /// no guest code is in progress on any stack does, so not the start of a second thread.
    Yes,
};

/// Whether a trap stops the guest before its frames are gone.
enum class StopOnTrap : uint8_t
{
    No,  ///< It does not.
    Yes, ///< It does (StopReason::Trap).
};

/// Whether the guest stops as it throws an exception.
enum class StopOnThrow : uint8_t
{
    No,  ///< It does not.
    Yes, ///< It does (StopReason::Throw), at every throw and throw_ref; no other instruction pays for it.
};

/// What a debugger does beside what its client asks of it, fixed at its construction.
struct DebuggerOptions
{
    StopAtEntry entry = StopAtEntry::No;  ///< Whether outermost calls stop at their first instruction.
    StopOnTrap traps = StopOnTrap::No;    ///< Whether traps stop.
    StopOnThrow throws = StopOnThrow::No; ///< Whether throws stop.
};

/// A debugger, attached to a store by api::StoreOptions::debugger for as long as the store lives, and free
/// for another after it, which finds the breakpoints as they are.
///
/// It is used by one thread at a time, which the client sees to, as nothing here locks: the thread that uses
/// its store, or any other while there is no store, or it is idle, or its thread waits in
/// IDebugHandler::onStop(). A store is idle while no call into it runs, no module is being instantiated, and
/// it is neither being made nor destroyed. That no guest code runs is not enough: instantiating a module and
/// destroying the store write what setBreakpoint() writes. A component store is idle, too, between two turns
/// of its loop (component::api::ComponentStore::tick()): calls that wait for the host are in progress then,
/// but none runs. requestPause() alone may be called on any thread at any time, as long as the debugger
/// lives.
///
/// The threads of a component store run on stacks of their own, and all of them stop. PausedGuest::frames()
/// is the stack of the one that stopped, which component::api::ComponentStore::threads() names. A step is
/// that thread's: what others run meanwhile does not end it, but a stop there for a breakpoint, a throw, a
/// trap or a requested pause does, unless it is answered by ResumeKind::Proceed. A step ends unreported with
/// the outermost call of its thread's stack, which for a function lifted with a callback is each call of the
/// callback. A termination ends the thread that stopped, and the component store with it.
class Debugger
{
  public:
    /// A debugger attached to no store.
    /// @param handler Its client; must outlive it.
    /// @param options What it does beside what the client asks.
    explicit Debugger(IDebugHandler& handler, DebuggerOptions const& options = {});

    Debugger(Debugger const&) = delete;
    Debugger(Debugger&&) = delete;
    Debugger& operator=(Debugger const&) = delete;
    Debugger& operator=(Debugger&&) = delete;

    /// Precondition (checked): no live store has it attached.
    ~Debugger();

    /// Sets a breakpoint in a module, which stops every instance of it, later ones included: set before the
    /// module is instantiated, it stops its start function too. Several may be set at one instruction. It
    /// holds until it is cleared, also in a later store, and keeps the module alive.
    ///
    /// On another thread than the store's, the store must be idle or its thread wait in the handler, as the
    /// class says: a client sets what it has before it lets the store's thread instantiate, and after that
    /// calls requestPause() first, and sets it once its handler is called.
    ///
    /// Conditions, hit counts and log messages are the client's: its handler tests them, and returns
    /// ResumeKind::Proceed where the guest is not to stop, which keeps a step in progress.
    /// @param module The module.
    /// @param where The instruction to stop before.
    /// @return The breakpoint. Or why it was refused: NoDebugCode, NoSuchFunction, ImportedFunction, or
    ///         NotAStop with the function's next instruction that can be stopped at.
    /// @throws std::bad_alloc Out of memory; no breakpoint is set.
    [[nodiscard]] std::expected<BreakpointId, BreakpointError> setBreakpoint(api::Module const& module,
                                                                             CodeLocation const& where);

    /// Clears a breakpoint, when setBreakpoint() may be called.
    /// @param breakpoint The breakpoint.
    /// @return Nothing; NoSuchBreakpoint where it is not set.
    [[nodiscard]] std::expected<void, BreakpointError> clearBreakpoint(BreakpointId breakpoint) noexcept;

    /// Asks the guest to pause before the next instruction it runs, whichever thread of it runs next, from
    /// any thread. The next stop, for whatever reason, answers every request made before it. Only where a
    /// stop for another reason than StopReason::Pause is answered by ResumeKind::Proceed does the request go
    /// on, to be reported next; a stop for StopReason::Pause answers it whatever the handler returns.
    ///
    /// Without a guest running, the next call into it stops at once; while one is paused, it pauses again
    /// right after it goes on. It does not wait, and does not end a wait or a host function the guest is in.
    ///
    /// A request nobody answered ends with the store, if that has begun to instantiate a module. Else it is
    /// kept for the next store, as where api::Store::create() refused one.
    void requestPause() noexcept;

    /// The stacks of the guest's threads between two turns of a component store's loop, for a client to show
    /// where a guest that waits for the host stands. component::api::ComponentStore::threads() says which is
    /// whose (GuestThread::stack), and what it waits for; a thread that has no stack then is not here.
    ///
    /// Called when setBreakpoint() may be, but not within IDebugHandler::onStop(), where
    /// PausedGuest::suspended() is (checked): no guest code runs then. An object read is a handle in the
    /// innermost api::RootScope of SuspendedStack::store(), which the client opens; an exception cannot be
    /// looked into until the next stop. Running out of memory terminates.
    /// @return Them, in the order their code began, good until guest code goes on; none for a core module's
    ///         store, and without one.
    [[nodiscard]] std::vector<SuspendedStack> suspended() const noexcept;

  private:
    /// A store attaches its debugger as it is made, and detaches it once it is gone.
    friend class api::Store;
    friend struct testing::DebuggerAccess;

    class Hook;

    /// Whether a live store has it attached.
    [[nodiscard]] bool isAttached() const noexcept;

    /// Attaches it to a store, from any thread.
    /// @return What the store's engine tells it, valid until detach(); null where a live store has it.
    [[nodiscard]] runtime::IDebugHook* attach() noexcept;

    /// Tells it of a module its store is about to instantiate, of the store's engine.
    /// @param store The store.
    /// @param module The module.
    void prepare(api::Store& store, api::Module const& module);

    /// Tells it that its store resumes a suspended stack, on which guest code goes on without another word of
    /// the engine, or ends (SuspendedStack).
    /// @param signal Whether it goes on or is unwound.
    void stackResumed(fiber::ResumeSignal signal) noexcept;

    /// Detaches it from its store, whose instances are gone.
    void detach() noexcept;

    std::unique_ptr<Hook> _hook; ///< Its side of the engine's interface; never null.
};

} // namespace isoline::debug
