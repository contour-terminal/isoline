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

#include <isoline/debug/BreakpointTable.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/Stepper.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/DebugHook.hpp>

namespace isoline::debug
{

namespace
{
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
    Hook(IDebugHandler& handler, DebuggerOptions const& options): _handler { &handler }, _options { options }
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

    /// Frees the debugger, whose store's instances are gone.
    void detach() noexcept
    {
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
        ISOLINE_PRECONDITION(ended != _running.end());
        auto const firstDepth = ended->firstDepth;
        _running.erase(ended);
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
            if (auto const verdict = report(stop, StopReason::Breakpoint, breakpoint))
                return *verdict;
        }
        if (reached)
            if (auto const verdict = report(stop, *reached))
                return *verdict;
        if (((stop.requests | _attention.load(std::memory_order_relaxed)) & PauseRequested) != 0)
            if (auto const verdict = report(stop, StopReason::Pause))
                return *verdict;
        return runtime::DebugVerdict::Continue;
    }

  private:
    /// An invocation in progress.
    struct Running
    {
        runtime::IDebuggedInvocation* invocation = nullptr; ///< The engine's, valid until left().
        uint32_t firstDepth = 0;                            ///< The depth of its first frame.
    };

    /// Where the guest stopped, while its reasons are reported.
    struct Stop
    {
        runtime::IDebuggedInvocation const* invocation = nullptr;
        StepPoint point {};
        uint32_t requests = 0; ///< PauseRequested where a request was taken from the attention word.
    };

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
    [[nodiscard]] std::vector<runtime::IDebuggedInvocation const*> const& stackFrom(
        runtime::IDebuggedInvocation const& stopped)
    {
        _stack.assign({ &stopped });
        for (auto const& running: _running | std::views::reverse)
            if (running.invocation != &stopped)
                _stack.push_back(running.invocation);
        return _stack;
    }

    /// Asks the handler how the guest goes on from @p stop, which it is at for @p reason. Any answer but
    /// ResumeKind::Proceed replaces a step in progress, and answers the pause requests made before.
    /// @return How it goes on; nothing for ResumeKind::Proceed.
    [[nodiscard]] std::optional<runtime::DebugVerdict> report(
        Stop& stop, StopReason reason, std::optional<BreakpointId> breakpoint = std::nullopt)
    {
        // Taken before the handler is asked: a request made while it runs is for after it.
        stop.requests |= _attention.fetch_and(~PauseRequested, std::memory_order_acquire) & PauseRequested;
        auto guest = PausedGuest { reason, breakpoint, stackFrom(*stop.invocation), _table };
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
    detail::BreakpointTable _table { _attention };
    /// The invocations in progress, in the order they were entered. They are taken for one stack, for the
    /// frames, the depths of a step, and what is an outermost call. That does not hold for a store whose
    /// invocations run on several fibers, where suspended ones are on stacks of their own: only a component's
    /// store has them, to which nothing attaches a debugger yet.
    std::vector<Running> _running;
    std::vector<runtime::IDebuggedInvocation const*> _stack; ///< stackFrom()'s, kept for its capacity.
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

void Debugger::prepare(api::Module const& module)
{
    auto const added = _hook->table().addModule(module);
    // The store attaches a debugger only with debug code, and instantiates only its own engine's modules.
    Require(added.has_value());
}

void Debugger::detach() noexcept
{
    _hook->detach();
}

} // namespace isoline::debug
