// SPDX-License-Identifier: Apache-2.0
// The POSIX scenarios: chaining to every kind of previous disposition, a pass-through uninstall, signals the
// thread sends itself, and a SIGBUS of a truncated file mapping, which Linux never intercepts.

#include <sys/mman.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <pthread.h>
#include <unistd.h>

#include "FaultProbe.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/FaultCodes.hpp>
#include <isoline/platform/ThisPlatform.hpp>

namespace isoline::faults
{

namespace
{
    // The exit statuses the previous handlers choose, which expect_fault.py asserts.
    constexpr auto SigInfoHandlerRan = 42;
    constexpr auto PlainHandlerRan = 43;
    constexpr auto MaskApplied = 44;
    constexpr auto MaskNotApplied = 45;
    constexpr auto SigBusIntercepted = 46;
    constexpr auto OverflowChained = 47;

    /// The host fault's signal (hostFault() reads an unmapped page) and the ones that may arrive for it.
    constexpr auto FaultSignals = std::to_array<int>({ SIGSEGV, SIGBUS });

    /// Sets @p action for every fault signal.
    [[nodiscard]] bool setForFaults(struct sigaction const& action)
    {
        for (auto const signal: FaultSignals)
            if (sigaction(signal, &action, nullptr) != 0)
                return false;
        return true;
    }

    /// @p handler as a SA_SIGINFO disposition blocking @p masked while it runs.
    struct sigaction sigInfoAction(void (*handler)(int, siginfo_t*, void*), int masked = 0)
    {
        struct sigaction action {};
        action.sa_sigaction = handler;
        action.sa_flags = SA_SIGINFO;
        sigemptyset(&action.sa_mask);
        if (masked != 0)
            sigaddset(&action.sa_mask, masked);
        return action;
    }

    /// @p handler as a plain or system disposition.
    struct sigaction plainAction(void (*handler)(int))
    {
        struct sigaction action {};
        action.sa_handler = handler;
        sigemptyset(&action.sa_mask);
        return action;
    }

    void exitFromSigInfo(int /*signal*/, siginfo_t* /*info*/, void* /*context*/)
    {
        _exit(SigInfoHandlerRan);
    }

    /// The previous handler of the stack overflow: it runs on the alternate signal stack too (SA_ONSTACK)
    /// and ends the process with a status of its own, which only a clean chain from Isoline's handler, itself
    /// on that stack, reaches; a signal the kernel could not deliver forces SIGSEGV instead.
    void exitFromOverflow(int /*signal*/, siginfo_t* /*info*/, void* /*context*/)
    {
        _exit(OverflowChained);
    }

    void exitFromPlain(int /*signal*/)
    {
        _exit(PlainHandlerRan);
    }

    void exitWithTheMask(int /*signal*/, siginfo_t* /*info*/, void* /*context*/)
    {
        auto blocked = sigset_t {};
        std::ignore = pthread_sigmask(SIG_BLOCK, nullptr, &blocked);
        _exit(sigismember(&blocked, SIGUSR1) == 1 ? MaskApplied : MaskNotApplied);
    }

    /// What the handler installed over Isoline's chains to.
    struct sigaction underOther {};

    /// The handler installed over Isoline's: says so, then chains to it.
    void otherOverIsoline(int signal, siginfo_t* info, void* context)
    {
        constexpr auto Message = std::string_view { "the handler over Isoline's ran\n" };
        std::ignore = write(STDERR_FILENO, Message.data(), Message.size());
        underOther.sa_sigaction(signal, info, context);
    }

    /// A host fault under a previous @p action.
    int hostFaultUnder(struct sigaction const& action)
    {
        if (!setForFaults(action))
            return std::to_underlying(ProbeExit::InstallFailed);
        if (auto const installed = installFaultHandler(); !installed)
            return std::to_underlying(installed.error());
        hostFault();
        return std::to_underlying(ProbeExit::Survived);
    }

    int chainToSigInfo()
    {
        return hostFaultUnder(sigInfoAction(&exitFromSigInfo));
    }

    int chainToSigInfoWithMask()
    {
        return hostFaultUnder(sigInfoAction(&exitWithTheMask, SIGUSR1));
    }

    int chainToPlain()
    {
        return hostFaultUnder(plainAction(&exitFromPlain));
    }

    int previousIgnore()
    {
        return hostFaultUnder(plainAction(SIG_IGN));
    }

    /// Isoline's handler under another that chains to it, then destroyed: it passes the fault through to
    /// SIG_DFL, after the other handler ran.
    int uninstallUnderAnother()
    {
        if (auto const installed = installFaultHandler(); !installed)
            return std::to_underlying(installed.error());
        auto const other = sigInfoAction(&otherOverIsoline);
        if (sigaction(SIGSEGV, &other, &underOther) != 0)
            return std::to_underlying(ProbeExit::InstallFailed);
        destroyFaultHandler();
        hostFault();
        return std::to_underlying(ProbeExit::Survived);
    }

    /// The thread sends itself SIGSEGV under a previous @p action.
    int sentSegvUnder(struct sigaction const& action)
    {
        if (!setForFaults(action))
            return std::to_underlying(ProbeExit::InstallFailed);
        if (auto const installed = installFaultHandler(); !installed)
            return std::to_underlying(installed.error());
        std::ignore = pthread_kill(pthread_self(), SIGSEGV);
        return std::to_underlying(ProbeExit::Survived);
    }

    int sentSegv()
    {
        return sentSegvUnder(plainAction(SIG_DFL));
    }

    int sentSegvPreviousIgnore()
    {
        return sentSegvUnder(plainAction(SIG_IGN));
    }

    /// Reads the second page of a file mapping whose file holds one: SIGBUS (BUS_ADRERR), a truncated
    /// mapping, which Linux's handler leaves alone. SIGBUS's disposition stays SIG_DFL with the handler
    /// installed, and the process dies of it.
    int truncatedMappingBus()
    {
        if (auto const installed = installFaultHandler(); !installed)
            return std::to_underlying(installed.error());
        struct sigaction current {};
        if (sigaction(SIGBUS, nullptr, &current) != 0 || current.sa_handler != SIG_DFL)
            return SigBusIntercepted;
        auto const pageSize = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
        auto path = (std::filesystem::temp_directory_path() / "isoline-fault-probe-XXXXXX").string();
        auto const file = mkstemp(path.data());
        if (file < 0)
            return std::to_underlying(ProbeExit::InstallFailed);
        std::ignore = unlink(path.c_str());
        if (ftruncate(file, static_cast<off_t>(pageSize)) != 0)
            return std::to_underlying(ProbeExit::InstallFailed);
        auto* const mapping = mmap(nullptr, 2 * pageSize, PROT_READ, MAP_SHARED, file, 0);
        if (mapping == MAP_FAILED)
            return std::to_underlying(ProbeExit::InstallFailed);
        [[maybe_unused]] char const value = *(static_cast<char const volatile*>(mapping) + pageSize);
        return std::to_underlying(ProbeExit::Survived);
    }

    /// Recurses without end, each frame a KiB of stack written to: a host stack overflow. Through a volatile
    /// pointer, so that the compiler neither sees the recursion nor turns it into a loop.
    int overflowTheStack(int depth);
    int (*volatile overflowAgain)(int) = &overflowTheStack;

    int overflowTheStack(int depth)
    {
        auto frame = std::array<char, 1'024> {};
        *static_cast<char volatile*>(frame.data()) = static_cast<char>(depth);
        return overflowAgain(depth + 1) + *static_cast<char volatile*>(frame.data());
    }

    /// A host stack overflow on a thread a guard-mode engine prepared: Isoline's handler runs on the
    /// alternate signal stack the token owns (whatever stack a sanitizer installed is taken down first, so
    /// that Isoline's is the one used), chains to the previous SA_SIGINFO | SA_ONSTACK handler, and that
    /// handler's status ends the process within the timeout, rather than a hang, a silent double fault or the
    /// kernel's forced SIGSEGV.
    int hostStackOverflowPrepared()
    {
        auto action = sigInfoAction(&exitFromOverflow);
        action.sa_flags |= SA_ONSTACK;
        if (!setForFaults(action))
            return std::to_underlying(ProbeExit::InstallFailed);
        if (auto const installed = installFaultHandler(); !installed)
            return std::to_underlying(installed.error());
        auto const system = platform::makeSystemAlternateStack();
        if (!system->disable())
            return std::to_underlying(ProbeExit::NotPrepared);
        auto const engine = api::Engine { api::EngineConfig {
            .features = api::compiledFeatures(),
            .engine = api::ExecutionEngine::Compiled,
            .guardPages = api::GuardPageMode {
                .layout = { .reservationBytes = uint64_t { 1 } << 20, .guardBytes = uint64_t { 1 } << 16 },
                .faultHandler = installedFaultHandler() } } };
        auto const token = engine.prepareThread();
        if (!token || token->empty() || system->query() != platform::AlternateStackState::Installed)
            return std::to_underlying(ProbeExit::NotPrepared);
        std::ignore = overflowTheStack(0);
        return std::to_underlying(ProbeExit::Survived);
    }

    /// Whether @p action is one the probe set itself: a system disposition or one of its handlers.
    [[nodiscard]] bool isTheProbesOwn(struct sigaction const& action)
    {
        if (action.sa_handler == SIG_DFL || action.sa_handler == SIG_IGN
            || action.sa_handler == &exitFromPlain)
            return true;
        return std::ranges::any_of(
            std::to_array({ &exitFromSigInfo, &exitWithTheMask, &otherOverIsoline, &exitFromOverflow }),
            [&](auto const handler) { return action.sa_sigaction == handler; });
    }

    constexpr auto PosixScenarios = std::to_array<ProbeScenario>({
        { .name = "chain-to-siginfo", .run = &chainToSigInfo },
        { .name = "chain-to-siginfo-with-mask", .run = &chainToSigInfoWithMask },
        { .name = "chain-to-plain", .run = &chainToPlain },
        { .name = "previous-ignore", .run = &previousIgnore },
        { .name = "uninstall-under-another", .run = &uninstallUnderAnother },
        { .name = "sent-segv", .run = &sentSegv },
        { .name = "sent-segv-previous-ignore", .run = &sentSegvPreviousIgnore },
        { .name = "truncated-mapping-bus", .run = &truncatedMappingBus },
        { .name = "host-stack-overflow-prepared", .run = &hostStackOverflowPrepared },
    });
} // namespace

bool interceptsFaults()
{
    return std::ranges::all_of(platform::faultSignalsOf(platform::ThisPlatform.system).intercepted(),
                               [](int signal) {
                                   struct sigaction current {};
                                   return sigaction(signal, nullptr, &current) == 0
                                          && (current.sa_flags & SA_SIGINFO) != 0 && !isTheProbesOwn(current);
                               });
}

std::span<ProbeScenario const> platformScenarios() noexcept
{
    return PosixScenarios;
}

} // namespace isoline::faults
