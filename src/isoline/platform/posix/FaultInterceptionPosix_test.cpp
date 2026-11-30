// SPDX-License-Identifier: Apache-2.0
// The POSIX interception's chaining: in process, every action that leaves the process running; in a child,
// the chains that end it or would, were they wrong, loop or call no function. The chains to SIG_DFL proper
// (its own and SIG_IGN's for a kernel fault) are Task 14's subprocess probes.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <sys/resource.h>
#include <sys/wait.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <span>
#include <thread>
#include <tuple>

#include <pthread.h>
#include <unistd.h>

#include <isoline/platform/FaultCodes.hpp>
#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/NativeFaultContext.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/testing/GuardHit.hpp>
#include <isoline/platform/testing/SealedFaultingCode.hpp>

using isoline::platform::FaultOrigin;
using isoline::platform::faultSignalsOf;
using isoline::platform::FaultVerdict;
using isoline::platform::IFaultContext;
using isoline::platform::InterceptionState;
using isoline::platform::ResetHandReadback;
using isoline::platform::systemFaultInterception;
using isoline::platform::ThisPlatform;
using isoline::platform::testing::guardHitOf;
using isoline::platform::testing::SealedFaultingCode;

namespace
{

/// The signals this platform intercepts: every disposition a test sets, it sets for each of them, since a
/// guard hit arrives as SIGSEGV on one system and SIGBUS on another (GuardHitTable).
constexpr auto InterceptedSignals = faultSignalsOf(ThisPlatform.system).intercepted();

/// How this platform reports a guard hit and a sent SIGSEGV.
constexpr auto const& ThisGuardHit = guardHitOf(ThisPlatform.system, ThisPlatform.architecture);

/// What the handlers saw, in static storage: handlers receive no user pointer.
struct Chained
{
    std::size_t entryCalls = 0;                    ///< Faults that reached Isoline's entry.
    FaultOrigin entryOrigin = FaultOrigin::Kernel; ///< The last one's origin.
    std::size_t previousCalls = 0;                 ///< Faults that reached the previous handler.
    int previousSignal = 0;                        ///< The signal it was called with.
    bool maskApplied = false;    ///< Whether SIGUSR1 (its sa_mask) was blocked while it ran.
    bool signalBlocked = false;  ///< Whether the signal it was called with was blocked while it ran.
    std::size_t otherCalls = 0;  ///< Faults that reached the handler installed over Isoline's.
    std::uintptr_t resumeAt = 0; ///< Where the previous SA_SIGINFO handler redirects a fault.
    int reportDescriptor = -1;   ///< In a child: where the previous handler reports each call, a byte each.
    struct sigaction underOther {}; ///< What the handler over Isoline's chains to.
    std::uintptr_t trapPage = 0;    ///< The page whose faults trapAtThePage resumes, as a guest's trap would.
    std::uintptr_t trapResumeAt = 0; ///< Where it resumes them.
    std::size_t trapCalls = 0;       ///< The faults it resumed.
};

Chained chained {};

FaultVerdict chainEverything(IFaultContext& context) noexcept
{
    ++chained.entryCalls;
    chained.entryOrigin = context.origin();
    return FaultVerdict::Chain;
}

/// Resumes a fault on chained.trapPage at chained.trapResumeAt, as Isoline's handler turns a guest's fault
/// into a trap, and chains every other.
FaultVerdict trapAtThePage(IFaultContext& context) noexcept
{
    ++chained.entryCalls;
    if (context.faultAddress() != chained.trapPage)
        return FaultVerdict::Chain;
    ++chained.trapCalls;
    context.redirect(chained.trapResumeAt);
    return FaultVerdict::Resume;
}

void previousSigInfo(int signal, siginfo_t* /*info*/, void* context)
{
    ++chained.previousCalls;
    chained.previousSignal = signal;
    auto blocked = sigset_t {};
    std::ignore = pthread_sigmask(SIG_BLOCK, nullptr, &blocked);
    chained.maskApplied = sigismember(&blocked, SIGUSR1) == 1;
    chained.signalBlocked = sigismember(&blocked, signal) == 1;
    if (chained.reportDescriptor >= 0)
        std::ignore = write(chained.reportDescriptor, "c", 1);
    if (chained.resumeAt != 0)
        isoline::platform::setNativeProgramCounter(context, chained.resumeAt);
}

void previousPlain(int signal)
{
    ++chained.previousCalls;
    chained.previousSignal = signal;
}

void otherOverIsoline(int signal, siginfo_t* info, void* context)
{
    ++chained.otherCalls;
    chained.underOther.sa_sigaction(signal, info, context);
}

/// Every intercepted signal's disposition for a test: set on construction, the ones before restored on
/// destruction.
class Dispositions
{
  public:
    explicit Dispositions(struct sigaction const& action)
    {
        for (auto const [index, signal]: core::views::enumerate(InterceptedSignals))
            REQUIRE(sigaction(signal, &action, &_saved[static_cast<std::size_t>(index)]) == 0);
    }
    Dispositions(Dispositions const&) = delete;
    Dispositions(Dispositions&&) = delete;
    Dispositions& operator=(Dispositions const&) = delete;
    Dispositions& operator=(Dispositions&&) = delete;
    ~Dispositions()
    {
        for (auto const [index, signal]: core::views::enumerate(InterceptedSignals))
            std::ignore = sigaction(signal, &_saved[static_cast<std::size_t>(index)], nullptr);
    }

  private:
    std::array<struct sigaction, 2> _saved {};
};

/// A SA_SIGINFO disposition of @p handler with @p flags besides, blocking SIGUSR1 while it runs.
struct sigaction sigInfoAction(void (*handler)(int, siginfo_t*, void*), int flags = SA_NODEFER)
{
    struct sigaction action {};
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO | flags;
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, SIGUSR1);
    return action;
}

/// A system disposition (SIG_DFL or SIG_IGN) @p handler with @p flags.
struct sigaction systemAction(void (*handler)(int), int flags)
{
    struct sigaction action {};
    action.sa_handler = handler;
    action.sa_flags = flags;
    sigemptyset(&action.sa_mask);
    return action;
}

/// @p signal's current disposition.
struct sigaction currentOf(int signal)
{
    struct sigaction current {};
    REQUIRE(sigaction(signal, nullptr, &current) == 0);
    return current;
}

/// Whether every intercepted signal's current disposition is @p handler's.
bool everyDispositionIs(void (*handler)(int, siginfo_t*, void*))
{
    return std::ranges::all_of(InterceptedSignals,
                               [handler](int signal) { return currentOf(signal).sa_sigaction == handler; });
}

/// How a child process ended.
enum class ChildEnding : uint8_t
{
    TimedOut,  ///< Still running at the deadline, and killed.
    Exited,    ///< By _exit; value is its status.
    Signalled, ///< By a signal; value is the signal.
};

/// A child's end, and how many bytes it reported.
struct ChildEnd
{
    ChildEnding ending = ChildEnding::TimedOut; ///< How it ended.
    int value = 0;                              ///< Its status or its signal.
    std::size_t reported = 0;                   ///< The bytes it wrote to chained.reportDescriptor.
};

/// Runs @p body in a child process without core dumps, with chained.reportDescriptor the write end of a pipe,
/// and exits it with status 0 if @p body returns; kills it at a 20-second deadline.
template <typename Body>
ChildEnd inChild(Body const& body)
{
    auto descriptors = std::array<int, 2> {};
    REQUIRE(pipe(descriptors.data()) == 0);
    auto const child = fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        std::ignore = close(descriptors[0]);
        auto const noCore = rlimit { .rlim_cur = 0, .rlim_max = 0 };
        std::ignore = setrlimit(RLIMIT_CORE, &noCore);
        chained = Chained { .reportDescriptor = descriptors[1] };
        body();
        _exit(0);
    }
    std::ignore = close(descriptors[1]);
    auto end = ChildEnd {};
    auto status = 0;
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 20 };
    while (waitpid(child, &status, WNOHANG) == 0)
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            std::ignore = kill(child, SIGKILL);
            std::ignore = waitpid(child, &status, 0);
            std::ignore = close(descriptors[0]);
            return end;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
    }
    if (WIFEXITED(status))
        end = ChildEnd { .ending = ChildEnding::Exited, .value = WEXITSTATUS(status) };
    else if (WIFSIGNALED(status))
        end = ChildEnd { .ending = ChildEnding::Signalled, .value = WTERMSIG(status) };
    auto byte = char {};
    while (read(descriptors[0], &byte, 1) == 1)
        ++end.reported;
    std::ignore = close(descriptors[0]);
    return end;
}

/// Whether @p signal is one a guard hit of this platform may raise.
bool isGuardHitSignal(int signal)
{
    return std::ranges::any_of(ThisGuardHit.possible(),
                               [signal](auto const& outcome) { return outcome.signal == signal; });
}

} // namespace

TEST_CASE("FaultInterception.chainsAKernelFaultToAPreviousSigInfoHandler", "[guardpages]")
{
    // A fault the entry chains reaches the SA_SIGINFO handler Isoline replaced, with the same signal and
    // context, under that handler's own sa_mask, which is lifted again after; SA_NODEFER leaves the signal
    // itself unblocked.
    auto const code = SealedFaultingCode {};
    auto const previous = Dispositions { sigInfoAction(&previousSigInfo) };
    chained = Chained { .resumeAt = code.returnAddress() };
    auto& interception = systemFaultInterception();
    REQUIRE(interception.install(&chainEverything).has_value());
    std::ignore = code.load(code.page());
    CHECK(interception.uninstall() == InterceptionState::Removed);
    CHECK(chained.entryCalls == 1);
    CHECK(chained.entryOrigin == FaultOrigin::Kernel);
    CHECK(chained.previousCalls == 1);
    CHECK(isGuardHitSignal(chained.previousSignal));
    CHECK(chained.maskApplied);
    CHECK_FALSE(chained.signalBlocked);
    auto blocked = sigset_t {};
    REQUIRE(pthread_sigmask(SIG_BLOCK, nullptr, &blocked) == 0);
    CHECK(sigismember(&blocked, SIGUSR1) == 0);
    CHECK(everyDispositionIs(&previousSigInfo));
}

TEST_CASE("FaultInterception.chainingBlocksTheSignalWithoutNoDefer", "[guardpages]")
{
    // As the kernel would: a previous handler without SA_NODEFER runs with its own signal blocked, which is
    // unblocked again after, though Isoline's handler runs with SA_NODEFER.
    auto const code = SealedFaultingCode {};
    auto const previous = Dispositions { sigInfoAction(&previousSigInfo, 0) };
    chained = Chained { .resumeAt = code.returnAddress() };
    auto& interception = systemFaultInterception();
    REQUIRE(interception.install(&chainEverything).has_value());
    std::ignore = code.load(code.page());
    CHECK(interception.uninstall() == InterceptionState::Removed);
    CHECK(chained.previousCalls == 1);
    CHECK(chained.maskApplied);
    CHECK(chained.signalBlocked);
    auto blocked = sigset_t {};
    REQUIRE(pthread_sigmask(SIG_BLOCK, nullptr, &blocked) == 0);
    CHECK(sigismember(&blocked, chained.previousSignal) == 0);
}

TEST_CASE("FaultInterception.resetHandIsCalledOnceThenDefault", "[guardpages]")
{
    // A SA_RESETHAND handler: chaining calls it once, as the kernel would have. The kernel resets that
    // handler's own registration, which Isoline holds, never the live disposition: Isoline's stays installed,
    // and uninstall restores SIG_DFL in place of the spent handler. A second install takes SIG_DFL as the
    // disposition it replaces.
    if (faultSignalsOf(ThisPlatform.system).resetHandReadback != ResetHandReadback::Reported)
        SKIP("this system reads no SA_RESETHAND back (ResetHandReadback::Hidden)");
    auto const code = SealedFaultingCode {};
    auto const previous = Dispositions { sigInfoAction(&previousSigInfo, SA_NODEFER | SA_RESETHAND) };
    chained = Chained { .resumeAt = code.returnAddress() };
    auto& interception = systemFaultInterception();
    REQUIRE(interception.install(&chainEverything).has_value());
    std::ignore = code.load(code.page());
    CHECK(chained.previousCalls == 1);
    auto const installed = currentOf(chained.previousSignal);
    CHECK((installed.sa_flags & SA_SIGINFO) != 0);
    CHECK(installed.sa_sigaction != &previousSigInfo);
    CHECK(interception.uninstall() == InterceptionState::Removed);
    CHECK(currentOf(chained.previousSignal).sa_handler == SIG_DFL);
    REQUIRE(interception.install(&chainEverything).has_value());
    CHECK((currentOf(chained.previousSignal).sa_flags & SA_SIGINFO) != 0);
    CHECK(interception.uninstall() == InterceptionState::Removed);
    CHECK(currentOf(chained.previousSignal).sa_handler == SIG_DFL);
}

TEST_CASE("FaultInterception.resetHandLeavesIsolineIntercepting", "[guardpages]")
{
    // A SA_RESETHAND previous that a sent SIGSEGV fires leaves Isoline's handler installed: a guest's fault
    // after it still reaches the entry and resumes as a trap, rather than meeting SIG_DFL.
    auto const code = SealedFaultingCode {};
    auto const end = inChild([&code] {
        auto const reporter = sigInfoAction(&previousSigInfo, SA_NODEFER | SA_RESETHAND);
        for (auto const signal: InterceptedSignals)
            if (sigaction(signal, &reporter, nullptr) != 0)
                _exit(2);
        chained.trapPage = reinterpret_cast<std::uintptr_t>(code.page());
        chained.trapResumeAt = code.returnAddress();
        if (!systemFaultInterception().install(&trapAtThePage).has_value())
            _exit(3);
        std::ignore = pthread_kill(pthread_self(), SIGSEGV);
        if (chained.previousCalls != 1)
            _exit(4);
        struct sigaction current {};
        if (sigaction(SIGSEGV, nullptr, &current) != 0 || (current.sa_flags & SA_SIGINFO) == 0
            || current.sa_sigaction == &previousSigInfo)
            _exit(5);
        std::ignore = code.load(code.page());
        if (chained.trapCalls != 1)
            _exit(6);
    });
    CHECK(end.ending == ChildEnding::Exited);
    CHECK(end.value == 0);
}

TEST_CASE("FaultInterception.resetHandCrashReporterThenTheDefaultAction", "[guardpages]")
{
    // A crash reporter installed with SA_SIGINFO | SA_RESETHAND that returns: the fault runs again, and the
    // process dies of the guard hit's signal by its default action, the reporter called once, rather than
    // looping through Isoline into the reporter.
    if (faultSignalsOf(ThisPlatform.system).resetHandReadback != ResetHandReadback::Reported)
        SKIP("this system reads no SA_RESETHAND back (ResetHandReadback::Hidden)");
    auto const code = SealedFaultingCode {};
    auto const end = inChild([&code] {
        auto const reporter = sigInfoAction(&previousSigInfo, SA_RESETHAND);
        for (auto const signal: InterceptedSignals)
            if (sigaction(signal, &reporter, nullptr) != 0)
                _exit(2);
        if (!systemFaultInterception().install(&chainEverything).has_value())
            _exit(3);
        std::ignore = code.load(code.page());
    });
    CHECK(end.ending == ChildEnding::Signalled);
    CHECK(isGuardHitSignal(end.value));
    CHECK(end.reported == 1);
}

TEST_CASE("FaultInterception.sigInfoFlagOnASystemDispositionCallsNothing", "[guardpages]")
{
    // SIG_IGN with SA_SIGINFO: the flag makes no function of it. A sent SIGSEGV under it is ignored and the
    // process lives on, rather than calling address 1. Where the system cannot tell it sent (macOS,
    // GuardHitTable), it is chained as SIG_IGN's kernel fault, the default action (ChainActionTable's known
    // limitation): the process dies of SIGSEGV, never of a call to address 1.
    auto const end = inChild([] {
        auto const ignore = systemAction(SIG_IGN, SA_SIGINFO);
        for (auto const signal: InterceptedSignals)
            if (sigaction(signal, &ignore, nullptr) != 0)
                _exit(2);
        if (!systemFaultInterception().install(&chainEverything).has_value())
            _exit(3);
        std::ignore = pthread_kill(pthread_self(), SIGSEGV);
        if (chained.entryCalls != 1)
            _exit(4);
    });
    if (ThisGuardHit.sentOrigin != FaultOrigin::Sent)
    {
        CHECK(end.ending == ChildEnding::Signalled);
        CHECK(end.value == SIGSEGV);
        return;
    }
    CHECK(end.ending == ChildEnding::Exited);
    CHECK(end.value == 0);
}

TEST_CASE("FaultInterception.sentSignalReachesAPreviousPlainHandler", "[guardpages]")
{
    // A SIGSEGV the thread sends itself is Sent where the system says so (GuardHitTable: not macOS, whose
    // SIGSEGV code is filled in by signal); chained, it reaches the plain handler Isoline replaced either
    // way, with or without SA_NODEFER.
    for (auto const flags: std::to_array<int>({ 0, SA_NODEFER }))
    {
        INFO("sa_flags " << flags);
        auto const previous = Dispositions { systemAction(&previousPlain, flags) };
        chained = Chained {};
        auto& interception = systemFaultInterception();
        REQUIRE(interception.install(&chainEverything).has_value());
        REQUIRE(pthread_kill(pthread_self(), SIGSEGV) == 0);
        CHECK(interception.uninstall() == InterceptionState::Removed);
        CHECK(chained.entryCalls == 1);
        CHECK(chained.entryOrigin == ThisGuardHit.sentOrigin);
        CHECK(chained.previousCalls == 1);
        CHECK(chained.previousSignal == SIGSEGV);
    }
}

TEST_CASE("FaultInterception.ignoredSentSignalStaysIgnored", "[guardpages]")
{
    // Under SIG_IGN, a sent SIGSEGV is ignored as it would have been, and Isoline's handler stays; a
    // SA_RESETHAND on SIG_IGN resets nothing.
    if (ThisGuardHit.sentOrigin != FaultOrigin::Sent)
        SKIP("this system's sent SIGSEGV carries a fault's code (GuardHitTable)");
    for (auto const flags: std::to_array<int>({ 0, static_cast<int>(SA_RESETHAND) }))
    {
        INFO("sa_flags " << flags);
        auto const previous = Dispositions { systemAction(SIG_IGN, flags) };
        chained = Chained {};
        auto& interception = systemFaultInterception();
        REQUIRE(interception.install(&chainEverything).has_value());
        REQUIRE(pthread_kill(pthread_self(), SIGSEGV) == 0);
        CHECK(chained.entryCalls == 1);
        CHECK(chained.entryOrigin == FaultOrigin::Sent);
        CHECK((currentOf(SIGSEGV).sa_flags & SA_SIGINFO) != 0);
        CHECK(interception.uninstall() == InterceptionState::Removed);
        CHECK(currentOf(SIGSEGV).sa_handler == SIG_IGN);
    }
}

TEST_CASE("FaultInterception.uninstallUnderAnotherHandlerPassesThrough", "[guardpages]")
{
    // A handler installed over Isoline's that chains to it: uninstalling leaves Isoline's in the chain,
    // passing every fault through to the disposition it replaced, and installing again keeps the other on
    // top. Once Isoline's is on top again, uninstalling restores the original.
    auto const code = SealedFaultingCode {};
    auto const previous = Dispositions { sigInfoAction(&previousSigInfo) };
    chained = Chained { .resumeAt = code.returnAddress() };
    auto& interception = systemFaultInterception();
    REQUIRE(interception.install(&chainEverything).has_value());
    // Every intercepted signal has the same disposition, so one saved one restores each.
    auto const other = sigInfoAction(&otherOverIsoline);
    for (auto const signal: InterceptedSignals)
        REQUIRE(sigaction(signal, &other, &chained.underOther) == 0);
    CHECK(interception.uninstall() == InterceptionState::PassThrough);
    CHECK(everyDispositionIs(&otherOverIsoline));

    std::ignore = code.load(code.page());
    CHECK(chained.otherCalls == 1);
    CHECK(chained.entryCalls == 0);
    CHECK(chained.previousCalls == 1);

    REQUIRE(interception.install(&chainEverything).has_value());
    CHECK(everyDispositionIs(&otherOverIsoline));
    std::ignore = code.load(code.page());
    CHECK(chained.otherCalls == 2);
    CHECK(chained.entryCalls == 1);
    CHECK(chained.previousCalls == 2);
    CHECK(interception.uninstall() == InterceptionState::PassThrough);

    // The other handler restores Isoline's, which is still in the chain: installing again keeps the
    // disposition it replaced first, rather than recording its own handler as previous (a loop).
    for (auto const signal: InterceptedSignals)
        REQUIRE(sigaction(signal, &chained.underOther, nullptr) == 0);
    REQUIRE(interception.install(&chainEverything).has_value());
    std::ignore = code.load(code.page());
    CHECK(chained.otherCalls == 2);
    CHECK(chained.entryCalls == 2);
    CHECK(chained.previousCalls == 3);
    CHECK(interception.uninstall() == InterceptionState::Removed);
    CHECK(everyDispositionIs(&previousSigInfo));
}

TEST_CASE("FaultInterception.reinstallOverADefaultDispositionInstalls", "[guardpages]")
{
    // Left in the chain under another handler, which is then replaced by SIG_DFL or SIG_IGN: nothing chains
    // to Isoline any more, so installing again installs over it rather than waiting under a handler that is
    // gone, and uninstalling restores it.
    for (auto const fallbackHandler: std::to_array<void (*)(int)>({ SIG_DFL, SIG_IGN }))
    {
        auto const previous = Dispositions { sigInfoAction(&previousSigInfo) };
        auto& interception = systemFaultInterception();
        REQUIRE(interception.install(&chainEverything).has_value());
        auto const other = sigInfoAction(&otherOverIsoline);
        for (auto const signal: InterceptedSignals)
            REQUIRE(sigaction(signal, &other, nullptr) == 0);
        CHECK(interception.uninstall() == InterceptionState::PassThrough);
        auto const fallback = systemAction(fallbackHandler, 0);
        for (auto const signal: InterceptedSignals)
            REQUIRE(sigaction(signal, &fallback, nullptr) == 0);
        REQUIRE(interception.install(&chainEverything).has_value());
        for (auto const signal: InterceptedSignals)
        {
            auto const current = currentOf(signal);
            CHECK((current.sa_flags & SA_SIGINFO) != 0);
            CHECK(current.sa_handler != fallbackHandler);
            CHECK(current.sa_sigaction != &otherOverIsoline);
        }
        CHECK(interception.uninstall() == InterceptionState::Removed);
        CHECK(currentOf(SIGSEGV).sa_handler == fallbackHandler);
    }
}

TEST_CASE("FaultInterception.uninstallLeavesADispositionSetOverItAlone", "[guardpages]")
{
    // SIG_DFL or SIG_IGN set over Isoline's handler, with nothing left to chain to it: uninstall restores
    // nothing there and reports Removed.
    for (auto const fallbackHandler: std::to_array<void (*)(int)>({ SIG_DFL, SIG_IGN }))
    {
        auto const previous = Dispositions { sigInfoAction(&previousSigInfo) };
        auto& interception = systemFaultInterception();
        REQUIRE(interception.install(&chainEverything).has_value());
        auto const fallback = systemAction(fallbackHandler, 0);
        for (auto const signal: InterceptedSignals)
            REQUIRE(sigaction(signal, &fallback, nullptr) == 0);
        CHECK(interception.uninstall() == InterceptionState::Removed);
        for (auto const signal: InterceptedSignals)
            CHECK(currentOf(signal).sa_handler == fallbackHandler);
    }
}
