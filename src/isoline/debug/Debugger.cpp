// SPDX-License-Identifier: Apache-2.0
#include <isoline/debug/Debugger.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Roots.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/detail/BreakpointTable.hpp>
#include <isoline/debug/detail/Stepper.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::debug
{

namespace
{
    using detail::StepDecision;
    using detail::StepKind;
    using detail::Stepper;
    using detail::StepPoint;

    /// Whether a live store has a debugger.
    enum class Attachment : uint8_t
    {
        Free,     ///< None has.
        Attached, ///< One has.
    };

    /// Whether a debugger's handler is being asked how to go on.
    enum class Handling : uint8_t
    {
        No,
        InProgress,
    };

    // Why every stop goes to the hook: the bits of the attention word
    // (runtime::InstanceDebugState::attention).
    constexpr auto NoAttention = uint32_t { 0 };
    constexpr auto Stepping = uint32_t { 0b0001 };       ///< The hook has a goal (Goal).
    constexpr auto PauseRequested = uint32_t { 0b0010 }; ///< requestPause(), not answered yet.
    constexpr auto Terminating = uint32_t { 0b0100 };    ///< The outermost call is being ended.
    constexpr auto TrapReported = uint32_t { 0b1000 };   ///< A host function may pass a reported trap on.

    /// The next stop is an outermost call's first.
    struct EntryStop
    {
    };

    /// What the guest's stops are watched for, beside breakpoints and requests: nothing, or one of these.
    using Goal = std::variant<std::monostate, EntryStop, Stepper>;

    /// The step a client asked for by @p resume at @p from; nothing where it asked for none.
    [[nodiscard]] Goal goalOf(Resume const& resume, StepPoint const& from)
    {
        switch (resume.kind)
        {
            case ResumeKind::StepIn: return Stepper { StepKind::In, from, resume.within };
            case ResumeKind::StepOver: return Stepper { StepKind::Over, from, resume.within };
            case ResumeKind::StepOut: return Stepper { StepKind::Out, from, {} };
            case ResumeKind::Continue:
            case ResumeKind::Proceed:
            case ResumeKind::Terminate: break;
        }
        return std::monostate {};
    }
} // namespace

/// What the engine of a debugger's store tells it, and what it answers.
class Debugger::Hook final: public runtime::IDebugHook
{
  public:
    /// @param handler The client; must outlive it.
    /// @param options What it does beside what the client asks.
    Hook(IDebugHandler& handler, DebuggerOptions const& options):
        _handler { &handler }, _options { options }, _table { _attention, options.throws }
    {
    }

    /// Takes the debugger for a store.
    /// @return What it was before: Free where it is the store's now.
    [[nodiscard]] Attachment attach() noexcept
    {
        return _attachment.exchange(Attachment::Attached, std::memory_order_acquire);
    }

    /// Whether a live store has the debugger.
    /// @return Attached while one has.
    [[nodiscard]] Attachment attachment() const noexcept
    {
        return _attachment.load(std::memory_order_acquire);
    }

    /// Names the store that has the debugger, before any of its guest code runs.
    void serve(api::Store& store) noexcept { _store = &store; }

    /// Frees the debugger, whose store's instances are gone. A pause nobody answered goes with them: it was
    /// asked of their guest, not of the next store's. A store that never had a module, one that could not be
    /// made among them, leaves it.
    void detach() noexcept
    {
        if (std::exchange(_store, nullptr) != nullptr)
            _attention.fetch_and(~PauseRequested, std::memory_order_relaxed);
        _table.forgetInstances();
        _attachment.store(Attachment::Free, std::memory_order_release);
    }

    /// The breakpoints, and the store's modules.
    /// @return The table.
    [[nodiscard]] detail::BreakpointTable& table() noexcept { return _table; }

    /// Asks for a pause, from any thread. What the thread wrote before is seen by the handler it leads to.
    void requestPause() noexcept { _attention.fetch_or(PauseRequested, std::memory_order_release); }

    [[nodiscard]] runtime::InstanceDebugState const* stateOf(runtime::ModuleInstance const& instance,
                                                             uint32_t address) override
    {
        return _table.addInstance(instance, address);
    }

    void entered(runtime::IDebuggedInvocation& invocation) noexcept override
    {
        ++_period;
        if (_running.empty() && _options.entry == StopAtEntry::Yes)
            pursue(EntryStop {});
        auto below = uint32_t { 0 };
        for (auto const& running: _running)
            below += running.invocation->frameCount();
        _running.push_back(Running { .invocation = &invocation, .firstDepth = below + 1 });
    }

    [[nodiscard]] runtime::DebugVerdict left(runtime::IDebuggedInvocation& invocation) noexcept override
    {
        auto const ended = std::ranges::find(_running, &invocation, &Running::invocation);
        ISOLINE_PRECONDITION(ended != _running.cend());
        auto const firstDepth = ended->firstDepth;
        _running.erase(ended);
        if ((_attention.load(std::memory_order_relaxed) & TrapReported) != 0)
            noteReportedTraps();
        if (auto* const step = std::get_if<Stepper>(&_goal))
            step->invocationEnded(firstDepth);
        // An invocation may end without another stop after its host function swallowed the termination: where
        // that was tail-called and no frame is left, or throws. So this ends it too.
        auto const verdict = (_attention.load(std::memory_order_relaxed) & Terminating) != 0
                                 ? runtime::DebugVerdict::Terminate
                                 : runtime::DebugVerdict::Continue;
        if (_running.empty())
        {
            // A step and a termination end with the outermost call.
            pursue(std::monostate {});
            _attention.fetch_and(~Terminating, std::memory_order_relaxed);
        }
        return verdict;
    }

    [[nodiscard]] runtime::DebugVerdict onStop(runtime::IDebuggedInvocation& invocation,
                                               uint32_t depth) noexcept override
    {
        // The handler calls the guest.
        if (_handling == Handling::InProgress)
            return runtime::DebugVerdict::Continue;
        auto const attention = _attention.load(std::memory_order_relaxed);
        if ((attention & Terminating) != 0)
            return runtime::DebugVerdict::Terminate;
        // The invocation goes on past the host function that a reported trap ended in: one it meets now is
        // another. What such a host function calls before it returns is an invocation of its own.
        if (_running.back().reportedTrap == ReportedTrap::MayArrive)
        {
            _running.back().reportedTrap = ReportedTrap::None;
            noteReportedTraps();
        }
        auto const position = invocation.position(0);
        // A step over a call comes here at every instruction of the callee: told by the depth, before the
        // instruction's location is looked up.
        if (auto const* const step = std::get_if<Stepper>(&_goal); step != nullptr && step->passesOver(depth)
                                                                   && (attention & PauseRequested) == 0
                                                                   && !_table.isSetAt(position))
            return runtime::DebugVerdict::Continue;
        auto stop = Stop { .invocation = &invocation,
                           .point = { .depth = depth,
                                      .offset = _table.locationOf(position).offset,
                                      .frameEnd = _table.frameEndAt(position) } };
        // The goal is told of the stop once, at a breakpoint too, after which it may go on.
        auto const reached = reachedGoal(stop.point);

        // Each reason is reported in turn, until one is answered by anything but ResumeKind::Proceed. A
        // breakpoint the handler sets here meanwhile is for the next time the guest comes here.
        auto const newest = _table.newest();
        auto last = BreakpointId {};
        while (auto const breakpoint = _table.nextAt(position, last, newest))
        {
            last = *breakpoint;
            if (auto const verdict =
                    report(stop, { .reason = StopReason::Breakpoint, .breakpoint = breakpoint }))
                return *verdict;
        }
        if (auto const instruction = _table.throwAt(position))
            if (auto const tag = invocation.thrownTag())
                if (auto const verdict =
                        report(stop,
                               { .reason = StopReason::Throw,
                                 .thrown = ThrownException { .instruction = *instruction, .tag = *tag } }))
                    return *verdict;
        if (reached)
            if (auto const verdict = report(stop, { .reason = *reached }))
                return *verdict;
        if (((stop.requests | _attention.load(std::memory_order_relaxed)) & PauseRequested) != 0)
            if (auto const verdict = report(stop, { .reason = StopReason::Pause }))
                return *verdict;
        return runtime::DebugVerdict::Continue;
    }

    void onTrap(runtime::IDebuggedInvocation& invocation, runtime::Trap const& trap) noexcept override
    {
        // The handler calls the guest, or the trap is a termination's.
        if (_options.traps == StopOnTrap::No || _handling == Handling::InProgress
            || (_attention.load(std::memory_order_relaxed) & Terminating) != 0)
            return;
        // A reported trap that a host function passed on: the invocation that called it did not go on since
        // (onStop()).
        if (_running.back().reportedTrap == ReportedTrap::None)
            reportTrap(invocation, trap);
        // The host function below may pass it on in turn.
        if (_running.size() > 1)
        {
            _running[_running.size() - 2].reportedTrap = ReportedTrap::MayArrive;
            noteReportedTraps();
        }
    }

  private:
    /// Whether a trap that was reported in a guest call an invocation's host function made may yet end the
    /// invocation too, passed on by that function.
    enum class ReportedTrap : uint8_t
    {
        None,      ///< None: a trap that ends the invocation is another.
        MayArrive, ///< One may, until the invocation goes on.
    };

    /// An invocation in progress.
    struct Running
    {
        runtime::IDebuggedInvocation* invocation = nullptr; ///< The engine's, valid until left().
        uint32_t firstDepth = 0;                            ///< The depth of its first frame.
        ReportedTrap reportedTrap = ReportedTrap::None;     ///< Whether one may arrive.
    };

    /// Where the guest stopped, while its reasons are reported.
    struct Stop
    {
        runtime::IDebuggedInvocation* invocation = nullptr;
        StepPoint point {};
        uint32_t requests = 0; ///< PauseRequested where a request was taken from the attention word.
    };

    /// Asks the handler how the guest goes on after @p trap ended @p invocation, the newest.
    void reportTrap(runtime::IDebuggedInvocation& invocation, runtime::Trap const& trap)
    {
        // The invocation ends whatever the answer: left(), told next, takes a step on to the frames below it,
        // and carries out a termination. So a step begins at the invocation's first frame, whichever of its
        // frames are left, if any.
        auto stop = Stop { .invocation = &invocation, .point = { .depth = _running.back().firstDepth } };
        auto const verdict = report(stop, { .reason = StopReason::Trap, .trap = trap });
        // Answered by Proceed, the stop leaves the requests it took to the next.
        if (!verdict)
            _attention.fetch_or(stop.requests, std::memory_order_relaxed);
    }

    /// Tells the goal of a stop at @p point.
    /// @return What to report where that reaches it, which leaves none; nothing where it goes on.
    [[nodiscard]] std::optional<StopReason> reachedGoal(StepPoint const& point) noexcept
    {
        auto reached = std::optional<StopReason> {};
        if (std::holds_alternative<EntryStop>(_goal))
            reached = StopReason::Entry;
        else if (auto* const step = std::get_if<Stepper>(&_goal);
                 step != nullptr && step->at(point) == StepDecision::Stop)
            reached = StopReason::Step;
        if (reached)
            pursue(std::monostate {});
        return reached;
    }

    /// Lists the invocations in progress, the stopped one first.
    /// @return The list, valid until the next stop.
    [[nodiscard]] std::vector<runtime::IDebuggedInvocation*> const& stackFrom(
        runtime::IDebuggedInvocation& stopped)
    {
        _stack.assign({ &stopped });
        for (auto const& running: _running | std::views::reverse)
            if (running.invocation != &stopped)
                _stack.push_back(running.invocation);
        return _stack;
    }

    /// Has the attention word say whether a reported trap may reach an invocation in progress.
    void noteReportedTraps() noexcept
    {
        if (std::ranges::contains(_running, ReportedTrap::MayArrive, &Running::reportedTrap))
            _attention.fetch_or(TrapReported, std::memory_order_relaxed);
        else
            _attention.fetch_and(~TrapReported, std::memory_order_relaxed);
    }

    /// Asks the handler how the guest goes on from @p stop, which it is at for @p cause. Any answer but
    /// ResumeKind::Proceed replaces a step in progress, and answers the pause requests made before.
    /// @return How it goes on; nothing for ResumeKind::Proceed.
    [[nodiscard]] std::optional<runtime::DebugVerdict> report(Stop& stop, PausedGuest::Cause const& cause)
    {
        // Taken before the handler is asked: a request made while it runs is for after it.
        stop.requests |= _attention.fetch_and(~PauseRequested, std::memory_order_acquire) & PauseRequested;
        ++_period;
        // The handles the client takes end with the stop.
        auto const scope = api::RootScope { *_store };
        auto told = cause;
        if (stop.requests != 0)
            told.pauseRequest = PausedGuest::PauseRequest::Answered;
        auto guest = PausedGuest { told, stackFrom(*stop.invocation), _table, *_store, _period };
        _handling = Handling::InProgress;
        auto const resume = _handler->onStop(guest);
        _handling = Handling::No;
        if (resume.kind == ResumeKind::Proceed)
            return std::nullopt;
        pursue(goalOf(resume, stop.point));
        if (resume.kind != ResumeKind::Terminate)
            return runtime::DebugVerdict::Continue;
        _attention.fetch_or(Terminating, std::memory_order_relaxed);
        return runtime::DebugVerdict::Terminate;
    }

    /// Watches the guest's stops for @p goal from now on.
    void pursue(Goal goal) noexcept
    {
        _goal = std::move(goal);
        if (std::holds_alternative<std::monostate>(_goal))
            _attention.fetch_and(~Stepping, std::memory_order_relaxed);
        else
            _attention.fetch_or(Stepping, std::memory_order_relaxed);
    }

    IDebugHandler* _handler;
    DebuggerOptions _options;
    std::atomic<Attachment> _attachment { Attachment::Free };
    std::atomic<uint32_t> _attention { NoAttention }; ///< What every instance's stops read.
    detail::BreakpointTable _table;
    /// The invocations in progress, in the order they were entered. They are taken for one stack, for the
    /// frames, the depths of a step, and what is an outermost call. That does not hold for a store whose
    /// invocations run on several fibers, where suspended ones are on stacks of their own: only a component's
    /// store has them, to which nothing attaches a debugger yet.
    std::vector<Running> _running;
    std::vector<runtime::IDebuggedInvocation*> _stack; ///< stackFrom()'s, kept for its capacity.
    api::Store* _store = nullptr; ///< The store that has the debugger, once it told of a module.
    uint64_t _period = 0; ///< The stops reported and the calls into the guest so far (BorrowedException).
    Goal _goal;
    Handling _handling = Handling::No;
};

Debugger::Debugger(IDebugHandler& handler, DebuggerOptions const& options):
    _hook { std::make_unique<Hook>(handler, options) }
{
}

Debugger::~Debugger()
{
    // The store's engine would tell a hook that is gone, and read its breakpoints.
    ISOLINE_PRECONDITION(_hook->attachment() == Attachment::Free);
}

std::expected<BreakpointId, BreakpointError> Debugger::setBreakpoint(api::Module const& module,
                                                                     CodeLocation const& where)
{
    return _hook->table().set(module, where);
}

std::expected<void, BreakpointError> Debugger::clearBreakpoint(BreakpointId breakpoint) noexcept
{
    return _hook->table().clear(breakpoint);
}

void Debugger::requestPause() noexcept
{
    _hook->requestPause();
}

runtime::IDebugHook* Debugger::attach() noexcept
{
    return _hook->attach() == Attachment::Free ? _hook.get() : nullptr;
}

void Debugger::prepare(api::Store& store, api::Module const& module)
{
    _hook->serve(store);
    auto const added = _hook->table().addModule(module);
    // The store attaches a debugger only with debug code, and instantiates only its own engine's modules.
    Require(added.has_value());
}

void Debugger::detach() noexcept
{
    _hook->detach();
}

} // namespace isoline::debug
