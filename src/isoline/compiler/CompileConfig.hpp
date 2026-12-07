// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <atomic>
#include <cstdint>

#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

namespace isoline::compiler
{

/// Whether a compile was cancelled (CompileCancellation).
enum class CancellationState : uint8_t
{
    Running,   ///< Not cancelled: the compile goes on.
    Cancelled, ///< Cancelled: the compile stops at its next poll and fails Cancelled.
};

/// A compile's cancellation flag: set from any thread, polled by the compiler between functions and by every
/// phase of a function's compile every 65'536 units of its work (CancellationPoll). Wait-free; a compile that
/// sees it set fails CompileErrorCode::Cancelled.
class CompileCancellation
{
  public:
    /// Cancels the compile: every later poll sees Cancelled. Idempotent.
    void cancel() noexcept
    {
        _state.store(static_cast<uint8_t>(CancellationState::Cancelled), std::memory_order_release);
    }

    /// Whether the compile was cancelled, as anything but a poll asks it (an arena deciding to keep a free).
    /// @return Cancelled once cancel() ran; Running before.
    [[nodiscard]] CancellationState state() const noexcept
    {
        return static_cast<CancellationState>(_state.load(std::memory_order_acquire));
    }

    /// Whether the compile was cancelled, as a poll of the compile asks it: once it answers Cancelled, the
    /// compile's work has stopped (hasStopped()).
    /// @return Cancelled once cancel() ran; Running before.
    [[nodiscard]] CancellationState poll() const noexcept
    {
        auto const answer = state();
        if (answer == CancellationState::Cancelled)
            _isStopped.store(true, std::memory_order_release);
        return answer;
    }

    /// Whether a poll has answered Cancelled: from when on the compile only unwinds, which tells a caller how
    /// long its work went on past cancel() (Hostile.cancelsALargeFunctionPromptly). Wait-free.
    [[nodiscard]] bool hasStopped() const noexcept { return _isStopped.load(std::memory_order_acquire); }

  private:
    std::atomic<uint8_t> _state { static_cast<uint8_t>(CancellationState::Running) };
    /// Set by the first poll() that answers Cancelled, from a const poll: what the compile observed, not
    /// what it is configured with.
    mutable std::atomic<bool> _isStopped { false };
};

/// Whether compiled code emits the poll sites a store polls only when it has a poll observer
/// (runtime::PollEmission::ObserverOnly: the Atomic poll before every atomic instruction but a wait, D10).
enum class ObserverPolls : uint8_t
{
    /// Not emitted: production code, which pays nothing for them. A store with a poll observer must refuse a
    /// module compiled so when the module has such a site (InstantiateError::ObserverPollsMissing, D10); one
    /// without is the same code either way.
    Omitted,
    /// Emitted, for a store with a poll observer (a deterministic scheduler). Every schedule-point poll then
    /// also reloads the shared memories' bounds, as an atomic does (D4), since another agent may run there.
    Emitted,
};

/// How a module is compiled: for which target, in which execution mode, with which guard, bounds mode and
/// layout, and within which caps. Fixed at the Compiler's construction; equal configurations give
/// byte-identical code, and every field is part of an artifact's key (P8). The target and the mode have no
/// default: every caller names both, so no compile silently targets a default host or picks a mode by
/// omission.
struct CompileConfig
{
    /// A configuration for @p target in @p mode.
    /// @param target What code is generated for.
    /// @param mode Production or Deterministic.
    /// @param spectre Whether checked addresses are also clamped; Enabled unless the caller opts out.
    /// @param limits The caps on the module's input; the published defaults unless the caller narrows them.
    /// @param boundsMode Explicit checks unless the caller opts into guard pages.
    /// @param layout The engine's memory layout in GuardPages mode, which the code relies on; {} in Explicit
    ///               mode (checked), and well-formed in GuardPages mode (checked: runtime::isWellFormed()).
    /// @param observerPolls Whether the observer-only poll sites are emitted; omitted unless the caller asks.
    CompileConfig(machine::TargetDescription target,
                  runtime::ExecutionMode mode,
                  SpectreGuard spectre = SpectreGuard::Enabled,
                  CompileLimits limits = {},
                  BoundsMode boundsMode = BoundsMode::Explicit,
                  runtime::MemoryLayout layout = {},
                  ObserverPolls observerPolls = ObserverPolls::Omitted) noexcept:
        target { target },
        mode { mode },
        spectre { spectre },
        limits { limits },
        boundsMode { boundsMode },
        layout { layout },
        observerPolls { observerPolls }
    {
        Require(boundsMode == BoundsMode::GuardPages ? runtime::isWellFormed(layout)
                                                     : layout == runtime::MemoryLayout {});
    }

    machine::TargetDescription target; ///< What code is generated for.
    /// Production or Deterministic: whether NaN results are canonicalized after every operation that
    /// may produce one.
    runtime::ExecutionMode mode;
    SpectreGuard spectre;         ///< Whether checked addresses are also clamped.
    CompileLimits limits;         ///< The caps on the module's input.
    BoundsMode boundsMode;        ///< Whether accesses rely on guard pages where the layout covers them.
    runtime::MemoryLayout layout; ///< The memory layout the code relies on; {} in Explicit mode.
    ObserverPolls observerPolls;  ///< Whether the observer-only poll sites are emitted.

    /// Whether both configure the same compile.
    [[nodiscard]] bool operator==(CompileConfig const&) const = default;
};

} // namespace isoline::compiler
