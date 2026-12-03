// SPDX-License-Identifier: Apache-2.0
#pragma once

// What Isoline's POSIX fault handler does with a fault that is not a guest's: whatever would have happened
// without Isoline, decided by the disposition it found when it installed and by who raised the fault.

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <isoline/platform/FaultContext.hpp>

namespace isoline::platform
{

/// The disposition a signal had before Isoline's handler replaced it.
enum class PreviousDisposition : uint8_t
{
    Default,        ///< SIG_DFL.
    Ignore,         ///< SIG_IGN.
    PlainHandler,   ///< A sa_handler(int).
    SigInfoHandler, ///< A sa_sigaction(int, siginfo_t*, void*) (SA_SIGINFO).
};

/// The last PreviousDisposition enumerator.
inline constexpr auto LastPreviousDisposition = PreviousDisposition::SigInfoHandler;

/// What chaining a fault does.
enum class ChainAction : uint8_t
{
    /// Applies the previous handler's sa_mask, calls it with the same signal, info and context, restores the
    /// mask.
    CallSigInfoHandler,
    CallPlainHandler, ///< The same, calling it with the signal alone.
    /// Restores SIG_DFL and raises the signal again on the thread, so that the process dies of the signal it
    /// would have died of without Isoline. It never relies on the faulting instruction faulting again: a
    /// signal the system reports with a fault's code may have been sent (macOS fills SIGSEGV's and SIGBUS's
    /// code in by signal; Linux's SI_KERNEL also marks force_sig and rseq), and returning would lose it. A
    /// real fault dies of the raised signal, or, should it be blocked, of the instruction run again.
    RestoreDefaultAndReraise,
    ReturnIgnored, ///< Returns: an ignored signal someone sent stays ignored.
};

/// One (disposition, origin) and its action.
struct ChainActionRow
{
    PreviousDisposition previous; ///< The disposition found at install.
    FaultOrigin origin;           ///< Who raised the fault.
    ChainAction action;           ///< What chaining does.
};

/// Every (disposition, origin), in enumerator order, origins innermost.
inline constexpr auto ChainActionTable = std::to_array<ChainActionRow>({
    { PreviousDisposition::Default, FaultOrigin::Kernel, ChainAction::RestoreDefaultAndReraise },
    { PreviousDisposition::Default, FaultOrigin::Sent, ChainAction::RestoreDefaultAndReraise },
    // The kernel's rule for a synchronous fault: it cannot be ignored, and takes the default action (ignoring
    // it would run the faulting instruction forever). Known limitation: on macOS a sent SIGSEGV or SIGBUS
    // carries a fault's code (FaultCodes.hpp), so under SIG_IGN it is taken for a fault and is fatal, where
    // without Isoline it would have been ignored. Rare, and the conservative way to be wrong.
    { PreviousDisposition::Ignore, FaultOrigin::Kernel, ChainAction::RestoreDefaultAndReraise },
    { PreviousDisposition::Ignore, FaultOrigin::Sent, ChainAction::ReturnIgnored },
    { PreviousDisposition::PlainHandler, FaultOrigin::Kernel, ChainAction::CallPlainHandler },
    { PreviousDisposition::PlainHandler, FaultOrigin::Sent, ChainAction::CallPlainHandler },
    { PreviousDisposition::SigInfoHandler, FaultOrigin::Kernel, ChainAction::CallSigInfoHandler },
    { PreviousDisposition::SigInfoHandler, FaultOrigin::Sent, ChainAction::CallSigInfoHandler },
});

/// The number of FaultOrigin enumerators.
inline constexpr auto FaultOriginCount = std::size_t { std::to_underlying(FaultOrigin::Sent) } + 1;

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ChainActionTable)
        {
            if ((std::size_t { std::to_underlying(row.previous) } * FaultOriginCount)
                    + std::to_underlying(row.origin)
                != index)
                return false;
            ++index;
        }
        return index == (std::size_t { std::to_underlying(LastPreviousDisposition) } + 1) * FaultOriginCount;
    }(),
    "ChainActionTable holds one row per (PreviousDisposition, FaultOrigin), in enumerator order");

/// What chaining a fault from @p origin does under @p previous.
[[nodiscard]] constexpr ChainAction chainActionFor(PreviousDisposition previous, FaultOrigin origin) noexcept
{
    return ChainActionTable[(std::size_t { std::to_underlying(previous) } * FaultOriginCount)
                            + std::to_underlying(origin)]
        .action;
}

} // namespace isoline::platform
