// SPDX-License-Identifier: Apache-2.0
// The POSIX fault interception: the platform's FaultSignalTable row installed with sigaction, each previous
// disposition kept for chaining. Its state is static storage that is never freed: a handler installed over
// Isoline's may chain to it after Isoline uninstalled, so the handler and what it reads outlive every user.

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <ranges>
#include <tuple>

#include <pthread.h>

#include <isoline/platform/ChainAction.hpp>
#include <isoline/platform/FaultCodes.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/Immortal.hpp>
#include <isoline/platform/NativeFaultContext.hpp>
#include <isoline/platform/ThisPlatform.hpp>

namespace isoline::platform
{

namespace
{
    constexpr auto& Signals = faultSignalsOf(ThisPlatform.system);

    // The table's numbers are this system's (FaultCodes.hpp): every row of it names SIGSEGV's map and access
    // errors or SIGBUS's address error, with the handler's flags.
    static_assert(Signals.signalCount >= 1 && Signals.signals[0] == SIGSEGV);
    static_assert(Signals.signalCount == 1 || Signals.signals[1] == SIGBUS);
    static_assert(Signals.actionFlags == (SA_SIGINFO | SA_ONSTACK | SA_NODEFER));
    /// Whether @p row names one of this system's SIGSEGV map or access errors, or a SIGBUS code: its
    /// alignment or address error, or FreeBSD's compatibility page fault (a kernel-internal number, no
    /// header's).
    consteval bool namesOwnCodes(FaultCodeRow const& row) noexcept
    {
        auto const segmentation = row.signal == SIGSEGV
                                  && (row.code == SEGV_MAPERR || row.code == SEGV_ACCERR)
                                  && row.kind == FaultKind::AccessViolation;
        auto const bus = row.signal == SIGBUS
                         && (row.code == BUS_ADRALN || row.code == BUS_ADRERR
                             || row.code == detail::FreeBsdCompatibilityPageFault)
                         && row.kind == FaultKind::BusError;
        return segmentation || bus;
    }

    static_assert(std::ranges::all_of(FaultCodeTable,
                                      [](FaultCodeRow const& row) {
                                          return row.system != ThisPlatform.system || namesOwnCodes(row);
                                      }),
                  "FaultCodeTable's rows of this system name its own SIGSEGV and SIGBUS codes");

    // SentCodeTable's rows of this system hold its POSIX sent codes, and none of its fault codes.
    static_assert(std::ranges::all_of(std::to_array({ SI_USER, SI_QUEUE, SI_TIMER, SI_ASYNCIO, SI_MESGQ }),
                                      [](int code) {
                                          return faultOriginOf(ThisPlatform.system, code)
                                                 == FaultOrigin::Sent;
                                      }),
                  "SentCodeTable holds this system's SI_USER, SI_QUEUE, SI_TIMER, SI_ASYNCIO and SI_MESGQ");
    static_assert(std::ranges::all_of(FaultCodeTable,
                                      [](FaultCodeRow const& row) {
                                          return row.system != ThisPlatform.system
                                                 || faultOriginOf(row.system, row.code)
                                                        == FaultOrigin::Kernel;
                                      }),
                  "no code of this system's FaultCodeTable is a sent one");

    // A signal handler may use only atomics that are always lock-free.
    static_assert(std::atomic<FaultEntry>::is_always_lock_free);

    /// Whether Isoline's handler is in a signal's chain: installed as its disposition, or under a handler
    /// installed over it that may chain to it.
    enum class SignalState : uint8_t
    {
        Absent,  ///< Not in the chain: the previous disposition is the system's again.
        InChain, ///< In the chain: its previous disposition is kept and every fault reaches the handler.
    };

    /// Whether a previous SA_RESETHAND handler has had its one call: the kernel resets such a disposition to
    /// SIG_DFL as it delivers the signal, so a chain calls it once and is SIG_DFL's from then on.
    enum class OneShot : uint8_t
    {
        Armed, ///< Not yet called (or not SA_RESETHAND).
        Spent, ///< Called: the disposition is SIG_DFL's.
    };

    static_assert(std::atomic<OneShot>::is_always_lock_free);

    /// The interception's state, in static storage that is never freed.
    struct Interception
    {
        std::atomic<FaultEntry> entry {
            nullptr
        }; ///< What a fault reaches first; null while passing through.
        std::array<struct sigaction, 2> previous {}; ///< Per intercepted signal, the disposition it replaced.
        std::array<std::atomic<OneShot>, 2> oneShots {}; ///< Per intercepted signal, its SA_RESETHAND call.
        std::array<SignalState, 2> signals {};           ///< Per intercepted signal; the writers' alone.
        std::mutex writers;                              ///< Serializes install() and uninstall().
    };

    Interception& interception() noexcept
    {
        // A signature we do not own: a signal handler receives no user pointer, so its state is a global.
        // Never destroyed, like the interception that reads it: a fault handler a static holds may
        // uninstall during exit, after a function-local static made later would be gone.
        static auto instance = Immortal<Interception> {};
        return instance.value;
    }

    /// The disposition @p action is. SIG_DFL and SIG_IGN first: either may carry SA_SIGINFO, and neither is a
    /// function to call.
    [[nodiscard]] PreviousDisposition dispositionOf(struct sigaction const& action) noexcept
    {
        if (action.sa_handler == SIG_DFL)
            return PreviousDisposition::Default; // uncovered(chain-to-default)
        if (action.sa_handler == SIG_IGN)
            return PreviousDisposition::Ignore;
        if ((action.sa_flags & SA_SIGINFO) != 0)
            return PreviousDisposition::SigInfoHandler;
        return PreviousDisposition::PlainHandler;
    }

    /// Whether @p action is SIG_DFL or SIG_IGN: a disposition no handler chains from.
    [[nodiscard]] bool isSystemDisposition(struct sigaction const& action) noexcept
    {
        return action.sa_handler == SIG_DFL || action.sa_handler == SIG_IGN;
    }

    /// The highest signal number any of the POSIX systems has (FreeBSD's _SIG_MAXSIG); sigismember refuses
    /// the ones beyond a system's own alike in either set.
    constexpr auto HighestSignal = 128;

    /// Whether @p first and @p second are the same disposition: handler, flags and mask. The mask is compared
    /// member by member, since a sigset_t's bytes beyond the kernel's are not written by every sigaction.
    [[nodiscard]] bool isSameDisposition(struct sigaction const& first,
                                         struct sigaction const& second) noexcept
    {
        return first.sa_handler == second.sa_handler && first.sa_flags == second.sa_flags
               && std::ranges::all_of(std::views::iota(1, HighestSignal + 1), [&](int signal) {
                      return sigismember(&first.sa_mask, signal) == sigismember(&second.sa_mask, signal);
                  });
    }

    /// Restores SIG_DFL for @p signal.
    void restoreDefault(int signal) noexcept
    {
        struct sigaction action {};
        action.sa_handler = SIG_DFL;
        sigemptyset(&action.sa_mask);
        std::ignore = sigaction(signal, &action, nullptr);
    }

    /// The disposition chaining treats @p previous as: SIG_DFL once a SA_RESETHAND handler had its call, and
    /// otherwise its own. Claims the call of an armed SA_RESETHAND handler. The kernel would have reset that
    /// handler's own registration to SIG_DFL on delivering the signal to it, and that registration is
    /// @p previous, never the live disposition (Isoline's, or a handler over it): the slot is only marked
    /// spent, which makes the next fault SIG_DFL's and makes uninstall restore SIG_DFL.
    [[nodiscard]] PreviousDisposition claimDisposition(struct sigaction const& previous,
                                                       std::atomic<OneShot>& oneShot) noexcept
    {
        auto const disposition = dispositionOf(previous);
        if ((previous.sa_flags & SA_RESETHAND) == 0 || disposition == PreviousDisposition::Default
            || disposition == PreviousDisposition::Ignore)
            return disposition;
        if (oneShot.exchange(OneShot::Spent, std::memory_order_acq_rel) == OneShot::Spent)
            return PreviousDisposition::Default; // uncovered(chain-to-default)
        return disposition;
    }

    /// Does what would have happened without Isoline (ChainActionTable): only async-signal-safe calls.
    void chain(int signal,
               siginfo_t* info,
               void* context,
               struct sigaction const& previous,
               std::atomic<OneShot>& oneShot,
               FaultOrigin origin) noexcept
    {
        // The kernel's mask for a handler: its sa_mask, and the signal itself unless SA_NODEFER. Isoline's
        // own handler runs with SA_NODEFER and an empty mask, so the previous handler's is applied here.
        auto const callWithItsMask = [&](auto const& call) {
            auto mask = previous.sa_mask;
            if ((previous.sa_flags & SA_NODEFER) == 0)
                std::ignore = sigaddset(&mask, signal);
            auto blocked = sigset_t {};
            std::ignore = pthread_sigmask(SIG_BLOCK, &mask, &blocked);
            call();
            std::ignore = pthread_sigmask(SIG_SETMASK, &blocked, nullptr);
        };
        switch (chainActionFor(claimDisposition(previous, oneShot), origin))
        {
            case ChainAction::CallSigInfoHandler:
                callWithItsMask([&] { previous.sa_sigaction(signal, info, context); });
                return;
            case ChainAction::CallPlainHandler: callWithItsMask([&] { previous.sa_handler(signal); }); return;
            // uncovered-begin(chain-to-default)
            case ChainAction::RestoreDefaultAndReraise:
                restoreDefault(signal);
                std::ignore = pthread_kill(pthread_self(), signal);
                return;
            // uncovered-end(chain-to-default)
            case ChainAction::ReturnIgnored: return;
        }
    }

    /// Hands a fault to the entry, and chains what it does not resume.
    void dispatchFault(int signal, siginfo_t* info, void* context) noexcept
    {
        auto& state = interception();
        // One of the row's signals: the only ones it is installed for.
        auto const index = static_cast<std::size_t>(std::ranges::find(Signals.intercepted(), signal)
                                                    - Signals.intercepted().begin());
        auto const origin = faultOriginOf(ThisPlatform.system, info->si_code);
        if (auto const entry = state.entry.load(std::memory_order_acquire); entry != nullptr)
        {
            auto native = NativeFaultContext { faultKindOf(ThisPlatform.system, signal, info->si_code),
                                               origin,
                                               reinterpret_cast<std::uintptr_t>(info->si_addr),
                                               context };
            if (entry(native) == FaultVerdict::Resume)
                return;
        }
        chain(signal, info, context, state.previous[index], state.oneShots[index], origin);
    }

    /// The installed handler. It leaves errno as it found it: the interrupted code may be between a call and
    /// its errno check, and a chained handler or the calls chaining makes may change it.
    void handleFault(int signal, siginfo_t* info, void* context) noexcept
    {
        auto const savedErrno = errno;
        dispatchFault(signal, info, context);
        errno = savedErrno;
    }

    /// Where Isoline's handler stands in @p signal's current disposition.
    enum class Standing : uint8_t
    {
        Replaced,  ///< SIG_DFL or SIG_IGN: in no chain, whatever it was before (a SA_RESETHAND reset, a
                   ///< caller).
        Covered,   ///< Under another handler, which may chain to it.
        Installed, ///< The disposition itself.
    };

    /// Where Isoline's handler stands in @p signal's current disposition.
    [[nodiscard]] Standing standingOf(int signal) noexcept
    {
        struct sigaction current {};
        if (sigaction(signal, nullptr, &current) != 0)
            return Standing::Covered; // uncovered(install-refused)
        if (isSystemDisposition(current))
            return Standing::Replaced;
        if ((current.sa_flags & SA_SIGINFO) != 0 && current.sa_sigaction == &handleFault)
            return Standing::Installed;
        return Standing::Covered;
    }

    class PosixFaultInterception final: public IFaultInterception
    {
      public:
        [[nodiscard]] std::expected<void, InterceptionError> install(FaultEntry entry) noexcept override
        {
            auto& state = interception();
            auto const lock = std::scoped_lock { state.writers };
            if (state.entry.load(std::memory_order_relaxed) != nullptr)
                return std::unexpected { InterceptionError::AlreadyIntercepting };
            struct sigaction action {};
            action.sa_sigaction = &handleFault;
            action.sa_flags = Signals.actionFlags;
            sigemptyset(&action.sa_mask);
            // The entry first: a fault between the dispositions and it would otherwise pass through.
            state.entry.store(entry, std::memory_order_release);
            for (auto const [index, signal]: core::views::enumerate(Signals.intercepted()))
            {
                auto const slot = static_cast<std::size_t>(index);
                // Still in the chain from a pass-through uninstall: under another handler that chains to it,
                // or the disposition again since that handler restored it. Either way the disposition it
                // replaced is still the one recorded, and reading the current one would record Isoline's
                // own handler, or one chaining to it, as its previous: a loop. Under SIG_DFL or SIG_IGN it
                // is in no chain any more, and installs over it as over any.
                if (state.signals[slot] == SignalState::InChain && standingOf(signal) != Standing::Replaced)
                    continue;
                // The previous disposition is read before Isoline's replaces it, so that no fault on another
                // thread finds the handler installed and its previous not yet recorded. A sigaction between
                // the read and the install is what the install swaps out, and is adopted in its place.
                state.oneShots[slot].store(OneShot::Armed, std::memory_order_relaxed);
                struct sigaction swapped {};
                if (sigaction(signal, nullptr, &state.previous[slot]) != 0
                    || sigaction(signal, &action, &swapped) != 0 || standingOf(signal) != Standing::Installed)
                // uncovered-begin(install-refused)
                {
                    state.entry.store(nullptr, std::memory_order_release);
                    std::ignore = restore();
                    return std::unexpected { InterceptionError::InstallRefused };
                }
                // uncovered-end(install-refused)
                if (!isSameDisposition(swapped, state.previous[slot]))
                    state.previous[slot] = swapped; // uncovered(concurrent-sigaction)
                state.signals[slot] = SignalState::InChain;
            }
            return {};
        }

        [[nodiscard]] InterceptionState uninstall() noexcept override
        {
            auto& state = interception();
            auto const lock = std::scoped_lock { state.writers };
            state.entry.store(nullptr, std::memory_order_release);
            return restore();
        }

      private:
        /// Restores every previous disposition where Isoline's is still the installed one, the writers' mutex
        /// held; where another handler sits over it, it stays in the chain, passing every fault through;
        /// where SIG_DFL or SIG_IGN replaced it, it is in no chain and leaves that disposition alone.
        [[nodiscard]] static InterceptionState restore() noexcept
        {
            auto& state = interception();
            auto passingThrough = false;
            for (auto const [index, signal]: core::views::enumerate(Signals.intercepted()))
            {
                auto const slot = static_cast<std::size_t>(index);
                if (state.signals[slot] == SignalState::Absent)
                    continue;
                switch (standingOf(signal))
                {
                    // A spent SA_RESETHAND previous: the kernel would have reset it to SIG_DFL at its call.
                    case Standing::Installed:
                        if (state.oneShots[slot].load(std::memory_order_acquire) == OneShot::Spent)
                            restoreDefault(signal);
                        else
                            std::ignore = sigaction(signal, &state.previous[slot], nullptr);
                        state.signals[slot] = SignalState::Absent;
                        break;
                    // SIG_DFL or SIG_IGN since: in no chain, and the disposition is left as it is.
                    case Standing::Replaced: state.signals[slot] = SignalState::Absent; break;
                    case Standing::Covered: passingThrough = true; break;
                }
            }
            return passingThrough ? InterceptionState::PassThrough : InterceptionState::Removed;
        }
    };
} // namespace

IFaultInterception& systemFaultInterception() noexcept
{
    // Never destroyed: a fault handler a static holds may uninstall through it during exit.
    static auto instance = Immortal<PosixFaultInterception> {};
    return instance.value;
}

} // namespace isoline::platform
