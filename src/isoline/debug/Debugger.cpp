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
#include <isoline/api/Store.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/detail/BreakpointTable.hpp>
#include <isoline/debug/detail/Stepper.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Store.hpp>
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
    constexpr auto Terminating = uint32_t { 0b0100 };    ///< An outermost call is being ended.
    constexpr auto TrapReported = uint32_t { 0b1000 };   ///< A host function may pass a reported trap on.

    /// The next stop is an outermost call's first.
    struct EntryStop
    {
    };

    /// What the guest's stops are watched for, beside breakpoints and requests: nothing, or one of these.
    using Goal = std::variant<std::monostate, EntryStop, Stepper>;

    /// What @p resume at @p from has the guest's stops watched for: the step it asks for, or none; nothing
    /// for ResumeKind::Proceed, which keeps the goal there is.
    [[nodiscard]] std::optional<Goal> goalOf(Resume const& resume, StepPoint const& from)
    {
        switch (resume.kind)
        {
            case ResumeKind::StepIn: return Stepper { StepKind::In, from, resume.within };
            case ResumeKind::StepOver: return Stepper { StepKind::Over, from, resume.within };
            case ResumeKind::StepOut: return Stepper { StepKind::Out, from, {} };
            case ResumeKind::Proceed: return std::nullopt;
            case ResumeKind::Continue:
            case ResumeKind::Terminate: break;
        }
        return Goal {};
    }
} // namespace

/// What the engine of a debugger's store tells it, and what it answers.
class Debugger::Hook final: public runtime::IDebugHook, public detail::ISuspendedStacks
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
        _rest.reset();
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
        guestGoesOn();
        auto const& context = currentContext();
        if (_running.empty() && _options.entry == StopAtEntry::Yes)
            pursue(EntryStop {}, context);
        auto const below = depthOf(context);
        _running.push_back(
            Running { .invocation = &invocation, .context = &context, .firstDepth = below + 1 });
    }

    [[nodiscard]] runtime::DebugVerdict left(runtime::IDebuggedInvocation& invocation) noexcept override
    {
        auto const& ended = runningOf(invocation);
        auto const firstDepth = ended.firstDepth;
        auto const* const context = ended.context;
        auto const isWatched = _watched == context;
        auto const isEnding = isTerminating(*context);
        std::erase_if(_running,
                      [&invocation](Running const& each) { return each.invocation == &invocation; });
        if ((_attention.load(std::memory_order_relaxed) & TrapReported) != 0)
            noteReportedTraps();
        if (auto* const step = std::get_if<Stepper>(&_goal); step != nullptr && isWatched)
            step->invocationEnded(firstDepth);
        // A step ends with the outermost call; so does a termination, whose record that call's is.
        auto const isOutermost = !std::ranges::contains(_running, context, &Running::context);
        if (isWatched && isOutermost)
            pursue(std::monostate {}, *context);
        if (!isEnding)
            return runtime::DebugVerdict::Continue;
        // An invocation may end without another stop after its host function swallowed the termination: where
        // that was tail-called and no frame is left, or throws. So this ends it too.
        if (isOutermost)
            expectPassedOn();
        if (!std::ranges::contains(_running, Termination::Asked, &Running::termination))
            _attention.fetch_and(~Terminating, std::memory_order_relaxed);
        return runtime::DebugVerdict::Terminate;
    }

    [[nodiscard]] runtime::DebugVerdict onStop(runtime::IDebuggedInvocation& invocation,
                                               uint32_t /*depth*/) noexcept override
    {
        // The handler calls the guest.
        if (_handling == Handling::InProgress)
            return runtime::DebugVerdict::Continue;
        auto& running = runningOf(invocation);
        auto const attention = _attention.load(std::memory_order_relaxed);
        if ((attention & Terminating) != 0 && isTerminating(*running.context))
            return runtime::DebugVerdict::Terminate;
        // The invocation goes on past the host function that a reported trap ended in: one it meets now is
        // another. What such a host function calls before it returns is an invocation of its own.
        if (running.reportedTrap == ReportedTrap::MayArrive)
        {
            running.reportedTrap = ReportedTrap::None;
            noteReportedTraps();
        }
        auto const position = invocation.position(0);
        auto const isOther = (attention & PauseRequested) != 0 || _table.isSetAt(position);
        // During a step every instruction of the other threads comes here as well.
        auto const isWatched = _watched == running.context;
        if (!isWatched && !isOther)
            return runtime::DebugVerdict::Continue;
        auto const depth = depthOf(*running.context);
        // A step over a call comes here at every instruction of the callee: told by the depth, before the
        // instruction's location is looked up.
        if (auto const* const step = std::get_if<Stepper>(&_goal);
            step != nullptr && isWatched && step->passesOver(depth) && !isOther)
            return runtime::DebugVerdict::Continue;
        auto stop = Stop { .invocation = &invocation,
                           .point = { .depth = depth,
                                      .offset = _table.locationOf(position).offset,
                                      .frameEnd = _table.frameEndAt(position) } };
        // The goal is told of the stop once, at a breakpoint too, after which it may go on.
        auto const reached = isWatched ? reachedGoal(stop.point) : std::nullopt;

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
        if (_options.traps == StopOnTrap::No || _handling == Handling::InProgress)
            return;
        auto const& running = runningOf(invocation);
        // Or it only takes the frames off a component thread's stack, whose store ends or was locked down: a
        // trap of the host's making, which the guest did not run into.
        if (isTerminating(*running.context) || running.context->isUnwinding())
            return;
        // A reported trap that a host function passed on: the invocation that called it did not go on since
        // (onStop()).
        if (running.reportedTrap == ReportedTrap::None)
            reportTrap(running, trap);
        // The host function below may pass it on in turn. Looked up anew: the handler's calls may have moved
        // it.
        if (auto* const below = belowOf(runningOf(invocation)))
            below->reportedTrap = ReportedTrap::MayArrive;
        else
            expectPassedOn();
        noteReportedTraps();
    }

    [[nodiscard]] std::vector<SuspendedStack> suspendedBeside(
        std::optional<api::StackId> stopped) const override
    {
        auto stacks = std::vector<SuspendedStack> {};
        if (!_rest)
            _rest = std::make_shared<Rest>();
        for (auto const& running: _running)
        {
            auto const id = api::StackId { *running.context };
            if (id != stopped && !std::ranges::contains(stacks, id, &SuspendedStack::id))
                stacks.push_back(
                    SuspendedStack { id, _rest, invocationsOn(*running.context), _table, *_store, _period });
        }
        return stacks;
    }

    /// Guest code goes on, on whichever stack: what was given of the threads that waited is no longer good.
    /// Not where the handler calls the guest, as those threads wait on.
    void guestGoesOn() noexcept
    {
        if (_handling == Handling::No)
            _rest.reset();
    }

    /// Debugger::stackResumed().
    void stackResumed(fiber::ResumeSignal signal) noexcept
    {
        // A call of the handler's that fails takes the threads it made with it, which a list made meanwhile,
        // by a host function it called, may name.
        if (signal == fiber::ResumeSignal::Unwind)
            _rest.reset();
        else
            guestGoesOn();
    }

    /// Debugger::suspended().
    [[nodiscard]] std::vector<SuspendedStack> suspended() const noexcept
    {
        // Every stack's guest code waits in a host function then, or in an atomic wait.
        ISOLINE_PRECONDITION(_handling == Handling::No
                             && (_running.empty() || (!hostStack() && isOnThreadsOwnStack())));
        return suspendedBeside(std::nullopt);
    }

  private:
    /// Whether a trap that was reported in a guest call an invocation's host function made may yet end the
    /// invocation too, passed on by that function.
    enum class ReportedTrap : uint8_t
    {
        None,      ///< None: a trap that ends the invocation is another.
        MayArrive, ///< One may, until the invocation goes on.
    };

    /// Whether the outermost call of a stack is being ended.
    enum class Termination : uint8_t
    {
        None,  ///< It is not.
        Asked, ///< The handler asked for it (ResumeKind::Terminate).
    };

    /// An invocation in progress.
    struct Running
    {
        runtime::IDebuggedInvocation* invocation = nullptr; ///< The engine's, valid until left().
        runtime::ExecutionContext const* context = nullptr; ///< The stack it runs on, which outlives it.
        uint32_t firstDepth = 0;                            ///< The depth of its first frame, on its stack.
        ReportedTrap reportedTrap = ReportedTrap::None;     ///< Whether one may arrive.
        Termination termination = Termination::None;        ///< Of its stack: noted at the stack's first.
    };

    /// The store's stop, as the layer above it is told, for as long as this lives.
    class HeldStore
    {
      public:
        HeldStore(api::Store& store, std::optional<api::StackId> hostStack) noexcept: _store { &store }
        {
            store.beginDebuggerStop({}, hostStack);
        }
        HeldStore(HeldStore const&) = delete;
        HeldStore(HeldStore&&) = delete;
        HeldStore& operator=(HeldStore const&) = delete;
        HeldStore& operator=(HeldStore&&) = delete;
        ~HeldStore() { _store->endDebuggerStop({}); }

      private:
        api::Store* _store;
    };

    /// A time in which no thread of the guest goes on, but for the handler's calls.
    struct Rest
    {
    };

    /// Where the guest stopped, while its reasons are reported.
    struct Stop
    {
        runtime::IDebuggedInvocation* invocation = nullptr;
        StepPoint point {};
        uint32_t requests = 0; ///< PauseRequested where a request was taken from the attention word.
    };

    /// The stack the store runs on now.
    [[nodiscard]] runtime::ExecutionContext const& currentContext() const noexcept
    {
        return _store->runtimeStore({}).executionContext();
    }

    /// Whether the store runs on the stack of the thread that uses it, and on no fiber's.
    [[nodiscard]] bool isOnThreadsOwnStack() const noexcept
    {
        return &currentContext() == &_store->runtimeStore({}).threadExecutionContext();
    }

    /// The stack of the thread that uses the store, where an invocation is in progress on it.
    [[nodiscard]] std::optional<api::StackId> hostStack() const noexcept
    {
        auto const& own = _store->runtimeStore({}).threadExecutionContext();
        if (!std::ranges::contains(_running, &own, &Running::context))
            return std::nullopt;
        return api::StackId { own };
    }

    /// The first of @p records whose @p member is @p wanted (checked: there is one).
    template <typename Records, typename Wanted, typename Member>
    [[nodiscard]] static Running& firstOf(Records& records,
                                          Wanted const& wanted,
                                          Member Running::* member) noexcept
    {
        auto const found = std::ranges::find(records, wanted, member);
        auto const notFound = std::ranges::end(records);
        ISOLINE_PRECONDITION(found != notFound);
        return *found;
    }

    /// The first invocation of the stack @p context (checked: it has one).
    [[nodiscard]] Running& outermostOf(runtime::ExecutionContext const& context) noexcept
    {
        return firstOf(_running, &context, &Running::context);
    }

    /// Whether the outermost call of the stack @p context is being ended.
    [[nodiscard]] bool isTerminating(runtime::ExecutionContext const& context) noexcept
    {
        return outermostOf(context).termination == Termination::Asked;
    }

    /// The invocations in progress on the stack @p context, the newest first.
    [[nodiscard]] std::vector<runtime::IDebuggedInvocation*> invocationsOn(
        runtime::ExecutionContext const& context) const
    {
        auto invocations = std::vector<runtime::IDebuggedInvocation*> {};
        for (auto const& running: _running | std::views::reverse)
            if (running.context == &context)
                invocations.push_back(running.invocation);
        return invocations;
    }

    /// The record of @p invocation, which is in progress (checked). The one that runs is the newest, or was
    /// entered before others that are suspended on stacks of their own.
    [[nodiscard]] Running& runningOf(runtime::IDebuggedInvocation const& invocation) noexcept
    {
        auto newestFirst = _running | std::views::reverse;
        return firstOf(newestFirst, &invocation, &Running::invocation);
    }

    /// The invocation below @p running on its stack; null where that is the stack's first.
    [[nodiscard]] Running* belowOf(Running const& running) noexcept
    {
        auto* below = static_cast<Running*>(nullptr);
        for (auto& other:
             _running | std::views::take_while([&running](Running const& each) { return &each != &running; }))
            if (other.context == running.context)
                below = &other;
        return below;
    }

    /// The frames of the stack @p context, those between its invocations left out, which are the host's.
    [[nodiscard]] uint32_t depthOf(runtime::ExecutionContext const& context) const noexcept
    {
        auto frames = uint32_t { 0 };
        for (auto const& running: _running)
            if (running.context == &context)
                frames += running.invocation->frameCount();
        return frames;
    }

    /// Asks the handler how the guest goes on after @p trap ended @p running, the newest of its stack.
    void reportTrap(Running const& running, runtime::Trap const& trap)
    {
        // The invocation ends whatever the answer: left(), told next, takes a step on to the frames below it,
        // and carries out a termination. So a step begins at the invocation's first frame, whichever of its
        // frames are left, if any.
        auto stop = Stop { .invocation = running.invocation, .point = { .depth = running.firstDepth } };
        auto const verdict = report(stop, { .reason = StopReason::Trap, .trap = trap });
        // Answered by Proceed, the stop leaves the requests it took to the next.
        if (!verdict)
            _attention.fetch_or(stop.requests, std::memory_order_relaxed);
    }

    /// Tells the goal, which there is, of a stop at @p point.
    /// @return What to report where that reaches it, which leaves none; nothing where it goes on.
    [[nodiscard]] std::optional<StopReason> reachedGoal(StepPoint const& point) noexcept
    {
        auto reached = std::optional<StopReason> {};
        if (std::holds_alternative<EntryStop>(_goal))
            reached = StopReason::Entry;
        else if (std::get_if<Stepper>(&_goal)->at(point) == StepDecision::Stop)
            reached = StopReason::Step;
        if (reached)
            pursue(std::monostate {}, *_watched);
        return reached;
    }

    /// Lists the invocations in progress on the current stack, which stopped, the stopped one first.
    /// @return The list, valid until the next stop.
    [[nodiscard]] std::vector<runtime::IDebuggedInvocation*> const& stackFrom(
        runtime::IDebuggedInvocation& stopped)
    {
        _stack.assign({ &stopped });
        auto const& context = currentContext();
        for (auto const& running: _running | std::views::reverse)
            if (running.invocation != &stopped && running.context == &context)
                _stack.push_back(running.invocation);
        return _stack;
    }

    /// A trap that is no news ends the outermost call of a stack, and with it a call another thread may wait
    /// for: any of them, as which one does is the component store's to know. Nothing checks it: it holds as
    /// every such end locks a component store down before other guest code runs, and a core store has no
    /// other stack.
    void expectPassedOn() noexcept
    {
        for (auto& running: _running)
            running.reportedTrap = ReportedTrap::MayArrive;
        noteReportedTraps();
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
        auto const held = HeldStore { *_store, hostStack() };
        stop.requests |= _attention.fetch_and(~PauseRequested, std::memory_order_acquire) & PauseRequested;
        ++_period;
        // The handles the client takes end with the stop.
        auto const scope = api::RootScope { *_store };
        auto told = cause;
        if (stop.requests != 0)
            told.pauseRequest = PausedGuest::PauseRequest::Answered;
        auto guest = PausedGuest { told,   api::StackId { currentContext() },
                                   *this,  stackFrom(*stop.invocation),
                                   _table, *_store,
                                   _period };
        _handling = Handling::InProgress;
        auto const resume = _handler->onStop(guest);
        _handling = Handling::No;
        guestGoesOn();
        auto goal = goalOf(resume, stop.point);
        if (!goal)
            return std::nullopt;
        pursue(*std::move(goal), currentContext());
        if (resume.kind != ResumeKind::Terminate)
            return runtime::DebugVerdict::Continue;
        outermostOf(currentContext()).termination = Termination::Asked;
        _attention.fetch_or(Terminating, std::memory_order_relaxed);
        return runtime::DebugVerdict::Terminate;
    }

    /// Watches the stops of the stack @p context for @p goal from now on, in place of any other goal.
    void pursue(Goal goal, runtime::ExecutionContext const& context) noexcept
    {
        _goal = std::move(goal);
        _watched = std::holds_alternative<std::monostate>(_goal) ? nullptr : &context;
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
    /// The invocations in progress, in the order they were entered, those of a component store's threads
    /// among them, which run on stacks of their own and are suspended where they wait.
    std::vector<Running> _running;
    std::vector<runtime::IDebuggedInvocation*> _stack; ///< stackFrom()'s, kept for its capacity.
    api::Store* _store = nullptr; ///< The store that has the debugger, once it told of a module.
    uint64_t _period = 0; ///< The stops reported and the calls into the guest so far (BorrowedException).
    /// Lives while the guest rests, once a SuspendedStack was made meanwhile, for that to know.
    mutable std::shared_ptr<Rest> _rest;
    Goal _goal;
    /// The stack the goal is for, which has an invocation in progress; null without a goal. The stops of the
    /// others neither reach the goal nor end it, unless one is reported and answered.
    runtime::ExecutionContext const* _watched = nullptr;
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

std::vector<SuspendedStack> Debugger::suspended() const noexcept
{
    return _hook->suspended();
}

void Debugger::requestPause() noexcept
{
    _hook->requestPause();
}

bool Debugger::isAttached() const noexcept
{
    return _hook->attachment() == Attachment::Attached;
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

void Debugger::stackResumed(fiber::ResumeSignal signal) noexcept
{
    _hook->stackResumed(signal);
}

void Debugger::detach() noexcept
{
    _hook->detach();
}

} // namespace isoline::debug
