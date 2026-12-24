// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/Session.hpp>

#include <core/Overloaded.hpp>

#include <atomic>
#include <condition_variable>
#include <exception>
#include <expected>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/dap/Framing.hpp>
#include <isoline/dap/detail/EngineHandlers.hpp>
#include <isoline/dap/detail/Events.hpp>
#include <isoline/dap/detail/Gate.hpp>
#include <isoline/dap/detail/Reading.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/dap/detail/StopFilter.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>

namespace isoline::dap
{

namespace
{
    /// What a person is told of a thread that is not debugged.
    constexpr auto UndebuggedThread =
        std::string_view { "a second thread of the program runs beside the one that is debugged: it "
                           "stops at a pause and at a trap alone, so breakpoints in what it calls are "
                           "missed\n" };

    /// What a person is told of an exception that says nothing.
    constexpr auto UnknownFailure = std::string_view { "it failed for a reason it does not name" };

    std::span<std::byte const> bytesOf(std::string_view text) noexcept
    {
        return std::as_bytes(std::span { text });
    }

    /// The end of the session, which its other threads wait for.
    class Ending
    {
      public:
        /// The session has ended. Only the first call counts.
        void set(SessionOutcome end) noexcept
        {
            {
                auto const lock = std::scoped_lock { _mutex };
                if (!_end.has_value())
                    _end = std::move(end);
            }
            _changed.notify_all();
        }

        /// Waits for it.
        [[nodiscard]] SessionOutcome wait()
        {
            auto lock = std::unique_lock { _mutex };
            _changed.wait(lock, [&] { return _end.has_value(); });
            return *_end;
        }

        /// Waits for it until @p deadline, by @p clock.
        void waitUntil(IWaitClock& clock, core::SteadyTimePoint deadline)
        {
            auto lock = std::unique_lock { _mutex };
            while (!_end.has_value() && clock.now() < deadline)
                clock.waitUntil(lock, _changed, deadline);
        }

      private:
        std::mutex _mutex;                     ///< Guards _end.
        std::condition_variable _changed;      ///< Notified when it is set.
        std::optional<SessionOutcome> _end {}; ///< Why; nothing before.
    };
} // namespace

/// What the three threads share.
class Session::Parts final:
    public debug::IDebugHandler,
    public detail::IGuestSignals,
    public detail::IGuestAccess,
    public detail::IRequestWatch,
    public detail::IProgramOpener
{
  public:
    Parts(IByteStream& client, ILauncher& launcher, IWaitClock& clock, SessionOptions const& options):
        _client { &client },
        _launcher { &launcher },
        _clock { &clock },
        _limits { options.limits },
        _embedderRules { options.embedderRules },
        _events { _limits, clock },
        _gate { _events, *this },
        _logic { *this, _limits },
        _writer { client }
    {
    }

    void read()
    {
        try
        {
            auto const end = detail::readRequests(*_client, _events, _limits);
            _events.streamEnded(end.error, end.reason);
        }
        catch (...)
        {
            _events.streamEnded(StreamError::Failed);
            _client->close();
            throw;
        }
        _ending.waitUntil(*_clock, _clock->now() + _limits.writingAfterEnd);
        _client->close();
    }

    void serve()
    {
        try
        {
            while (!_logic.ended().has_value())
                for (auto& action: _logic.handle(_events.next()))
                    std::visit([&](auto& each) { perform(each); }, action);
        }
        catch (...)
        {
            // Nobody serves any more: the guest ends without being told how, and no thread waits for the
            // other.
            _events.streamEnded(StreamError::Failed);
            _client->close();
            _gate.endGuest();
            _ending.set({ .end = SessionEnd::StreamFailed });
            throw;
        }
        _ending.set({ .end = *_logic.ended(), .reason = _logic.reason() });
    }

    SessionOutcome run()
    {
        // The debugger outlives the program, whose store uses it, and both outlive the last use the session's
        // thread makes of them, which is before the session's end.
        auto debugger = std::optional<debug::Debugger> {};
        auto loaded = Loaded {};
        try
        {
            if (auto const order = _gate.awaitLaunch(); order.has_value())
            {
                debugger.emplace(*this,
                                 debug::DebuggerOptions { .entry = order->entry == Stops::Yes
                                                                       ? debug::StopAtEntry::Yes
                                                                       : debug::StopAtEntry::No,
                                                          .traps = debug::StopOnTrap::Yes,
                                                          .throws = debug::StopOnThrow::Yes });
                _debugger = &*debugger;
                auto result = load(*order, *debugger);
                if (result.has_value())
                {
                    loaded = *std::move(result);
                    _debuggee = loaded.debuggee.get();
                    auto const program = order->arguments["program"].asString();
                    _events.programLoaded(
                        detail::LoadedProgram { .name = std::string { program.value_or("") },
                                                .usedKeys = std::move(loaded.usedKeys),
                                                .source = { .sourceMap = std::move(loaded.sourceMap),
                                                            .ruleFiles = std::move(loaded.ruleFiles) } });
                }
                else
                    _events.programLoaded(std::unexpected { std::move(result).error().message });
                if (_gate.awaitStart() == Turn::GoOn)
                    _gate.guestEnded(runGuest(*loaded.debuggee));
            }
        }
        catch (...)
        {
            // The session is told, ends, and is waited for: until then it may use the debugger and the
            // program.
            _events.streamEnded(StreamError::Failed);
            _gate.endGuest();
            static_cast<void>(_ending.wait());
            throw;
        }
        return _ending.wait();
    }

    // debug::IDebugHandler, on the guest's thread, and maybe on a fiber.

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        auto const thrown = guest.thrown();
        auto const again = thrown.has_value() && thrown->instruction == debug::ThrowInstruction::ThrowRef;
        if (_filter->passes(guest.reason(), again ? detail::Thrown::Again : detail::Thrown::Anew))
            return { .kind = debug::ResumeKind::Proceed };
        return _gate.stopped(guest.reason(), &guest);
    }

    void onUndebuggedContext() override
    {
        // Whether there is room does not matter: it is one line, and nothing waits for it.
        static_cast<void>(_events.write(OutputCategory::Console, bytesOf(UndebuggedThread)));
    }

    // detail::IGuestSignals.

    void requestPause() noexcept override
    {
        if (auto* const debugger = _debugger.load(); debugger != nullptr)
            debugger->requestPause();
    }

    void wake() noexcept override
    {
        if (auto* const program = _debuggee.load(); program != nullptr)
            program->wake();
    }

    void end() noexcept override
    {
        if (auto* const program = _debuggee.load(); program != nullptr)
            program->end();
    }

    // detail::IGuestAccess.

    [[nodiscard]] debug::PausedGuest* pausedGuest() override { return _gate.pausedGuest(); }

    // detail::IRequestWatch.

    [[nodiscard]] bool isCancelled(int64_t seq) override { return _events.isCancelled(seq); }

    // detail::IProgramOpener, on the session's thread.

    [[nodiscard]] detail::OpenedProgram open(ClientFeatures const& client,
                                             detail::SourceSettings const& settings) override
    {
        // The logic was told of a loaded program, so there is one, and run() keeps it until the session's
        // end.
        auto& handlers = _handlers.emplace(
            *_debuggee.load(), *_debugger.load(), *this, *this, _limits, client, settings, _embedderRules);
        return { .handlers = handlers, .events = handlers.introduction() };
    }

  private:
    [[nodiscard]] std::expected<Loaded, LaunchError> load(detail::LaunchOrder const& order,
                                                          debug::Debugger& debugger)
    {
        try
        {
            auto loaded = _launcher->load(order.arguments, debugger, _events);
            if (loaded.has_value() && loaded->debuggee == nullptr)
                return std::unexpected { LaunchError { .message = "the launcher gave no program" } };
            return loaded;
        }
        catch (std::exception const& failure)
        {
            return std::unexpected { LaunchError { .message = failure.what() } };
        }
        catch (...)
        {
            return std::unexpected { LaunchError { .message = std::string { UnknownFailure } } };
        }
    }

    [[nodiscard]] GuestEnd runGuest(IDebuggee& program)
    {
        try
        {
            return program.run(_gate);
        }
        catch (std::exception const& failure)
        {
            return { .exitCode = 1, .error = failure.what() };
        }
        catch (...)
        {
            return { .exitCode = 1, .error = std::string { UnknownFailure } };
        }
    }

    // One function per action of the logic, on the session's thread.

    void perform(detail::Send& send)
    {
        if (auto const written = _writer.write(std::move(send.message)); !written.has_value())
        {
            // The client is gone. The reader is woken by the close, and the guest ends as for a client that
            // hangs up.
            _events.streamEnded(written.error());
            _client->close();
        }
    }
    void perform(detail::LoadProgram& load)
    {
        // Before the guest's thread sees the launch, and so before anything stops: the gate's lock is
        // between.
        _filter.emplace(load.entry, load.debugging);
        _gate.launch({ .arguments = std::move(load.arguments), .entry = load.entry });
    }
    void perform(detail::SetFilter const& set) { _filter->set(set.filter, set.stops); }
    void perform(detail::UseUpEntry const& /*entry*/) { _filter->useUpEntry(); }
    void perform(detail::StartGuest const& /*start*/) { _gate.start(); }
    void perform(detail::AskForPark const& /*ask*/) { _gate.askForPark(); }
    void perform(detail::ReleaseGuest& release) { _gate.release(std::move(release.how)); }
    void perform(detail::EndGuest const& /*end*/) { _gate.endGuest(); }
    void perform(detail::SetTimer const& timer) { _events.setTimer(timer.wait); }
    void perform(detail::CloseStream const& /*close*/) { _client->close(); }

    IByteStream* _client;                                ///< The client.
    ILauncher* _launcher;                                ///< What loads the program.
    IWaitClock* _clock;                                  ///< The time.
    Limits _limits;                                      ///< What the client may cost.
    std::vector<symbols::FormatterRules> _embedderRules; ///< SessionOptions::embedderRules.
    detail::Events _events;                              ///< What the session's thread waits for.
    detail::Gate _gate;                                  ///< Between it and the guest's.

    /// Made by the session's thread with the launch, before it hands that to the guest's.
    std::optional<detail::StopFilter> _filter {};
    std::atomic<debug::Debugger*> _debugger { nullptr }; ///< On the stack of run(), once there is one.
    std::atomic<IDebuggee*> _debuggee { nullptr };       ///< Likewise.

    std::optional<detail::EngineHandlers> _handlers {}; ///< The session's thread's alone, as what follows.
    detail::SessionLogic _logic;
    MessageWriter _writer;

    Ending _ending; ///< Set by the session's thread as the last thing it does.
};

Session::Session(IByteStream& client, ILauncher& launcher, IWaitClock& clock, SessionOptions const& options):
    _parts { std::make_unique<Parts>(client, launcher, clock, options) }
{
}

Session::~Session() = default;

void Session::read()
{
    _parts->read();
}

void Session::serve()
{
    _parts->serve();
}

SessionOutcome Session::run()
{
    return _parts->run();
}

} // namespace isoline::dap
