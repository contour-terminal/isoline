// SPDX-License-Identifier: Apache-2.0
#pragma once
// How a fiber switches (P12 D3): one IFiberBackend seam, a backend per row of FiberBackendTable. Which
// backend a target's fibers take by default is the configure's decision (cmake/IsolineFiberBackend.cmake),
// written into FiberBackendChoice.hpp as hostFiberBackend() and compiledFiberBackends(); a caller that wants
// another compiled backend injects backendOf() it.

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::fiber
{

/// How a fiber's execution is switched.
enum class FiberBackend : uint8_t
{
    None,         ///< None: a fiber is refused (FiberError::Unsupported).
    Switch,       ///< Isoline's own assembly (SwitchX86_64.S, SwitchArm64.S), System V and AAPCS64.
    WindowsFiber, ///< The OS's fibers, CreateFiberEx and SwitchToFiber (FiberWindows.cpp).
    UContext,     ///< makecontext and swapcontext (FiberUContext.cpp).
};

/// The last FiberBackend enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFiberBackend = FiberBackend::UContext;

/// Whether a backend runs fibers while the process runs on a shadow stack (Intel CET, the arm64 GCS), and who
/// keeps the fibers' shadow stacks when it does.
enum class UnderShadowStack : uint8_t
{
    /// It does not: its prepare() refuses, with Unsupported, every stack while the process runs on a shadow
    /// stack and a stack that carries one; Fiber::create refuses the latter before preparing.
    Refused,
    /// It does, switching the fiber's shadow stack itself: the stack carries the region Isoline mapped for it
    /// (FiberStack::shadowStack()), on which the fiber runs.
    SwitchedByBackend,
    /// It does, the OS switching the fibers' shadow stacks: the stack carries no region of Isoline's, the OS
    /// keeping the fiber's shadow stack where Isoline cannot see it.
    SwitchedByOs,
};

/// One backend: D3's table as data.
struct FiberBackendRow
{
    FiberBackend backend = FiberBackend::None; ///< The backend; equal to the row's index.
    std::string_view name;                     ///< Its name, for messages and the benchmark.
    /// Who places the stacks it runs fibers on: what a SystemFiberStackAllocator for it is configured with.
    StackPlacement stackPlacement = StackPlacement::Isoline;
    /// Whether it runs fibers while the process runs on a shadow stack, and who keeps their shadow stacks.
    UnderShadowStack underShadowStack = UnderShadowStack::Refused;
    std::string_view notes; ///< Where it is the default, and what it keeps.
};

/// Every FiberBackend, at its enumerator's index.
inline constexpr auto FiberBackendTable = std::to_array<FiberBackendRow>({
    { .backend = FiberBackend::None,
      .name = "none",
      .stackPlacement = StackPlacement::Isoline,
      // Vacuous: it runs no fiber, its prepare() refusing every one; not Refused, so that a fiber on it is
      // refused by that prepare() alike, whatever its stack carries.
      .underShadowStack = UnderShadowStack::SwitchedByBackend,
      .notes = "a target without a backend: every fiber is refused with Unsupported" },
    { .backend = FiberBackend::Switch,
      .name = "switch",
      .stackPlacement = StackPlacement::Isoline,
      .underShadowStack = UnderShadowStack::SwitchedByBackend,
      .notes = "Linux, macOS, FreeBSD on x86-64 (System V: rbx, rbp, r12-r15, rsp; the CET shadow stack) and "
               "arm64 (AAPCS64: x19-x30, d8-d15, sp; the GCS; BTI-clean); no FP control state" },
    { .backend = FiberBackend::WindowsFiber,
      .name = "windows-fiber",
      .stackPlacement = StackPlacement::System,
      .underShadowStack = UnderShadowStack::SwitchedByOs,
      .notes =
          "Windows on x86-64 and arm64: CreateFiberEx and SwitchToFiber keep the TIB's stack bounds, the "
          "SEH chain, DeallocationStack and CET consistent; FIBER_FLAG_FLOAT_SWITCH; a thread that is no "
          "fiber is converted for the switch and back; the FP environment carried across it" },
    { .backend = FiberBackend::UContext,
      .name = "ucontext",
      .stackPlacement = StackPlacement::Isoline,
      .underShadowStack = UnderShadowStack::Refused,
      .notes = "Linux and FreeBSD on any other architecture (s390x, ...; the interpreters only): "
               "makecontext and swapcontext, a signal-mask system call per switch; "
               "the FP environment carried across it; "
               "no uc_link, the fiber's last switch being its own; "
               "refused while the process runs on a shadow stack, "
               "whose switch the C library's contexts do not keep" },
});

static_assert(meta::firstMisplacedRow<LastFiberBackend>(FiberBackendTable, &FiberBackendRow::backend)
                  == meta::NoMisplacedRow,
              "FiberBackendTable has one row per enumerator, at its index");

/// The row of @p backend.
/// @param backend The backend.
/// @return Its row of FiberBackendTable.
[[nodiscard]] constexpr FiberBackendRow const& fiberBackendRow(FiberBackend backend) noexcept
{
    return FiberBackendTable[std::to_underlying(backend)];
}

/// Whether @p backend runs a fiber on @p stack: false where its row refuses the shadow stack @p stack
/// carries. The stack alone answers it, as Fiber::create asks before preparing; the process is asked by the
/// refusing backend's own prepare(), since an allocator that attaches no shadow stack leaves a stack
/// without one on a process that runs on one.
/// @param backend The backend.
/// @param stack The fiber's stack.
/// @return Whether it does.
[[nodiscard]] inline bool runsUnderItsShadowStack(FiberBackend backend, FiberStack const& stack) noexcept
{
    return !stack.shadowStack().has_value()
           || fiberBackendRow(backend).underShadowStack != UnderShadowStack::Refused;
}

/// One fiber's saved execution, as its backend keeps it. Each call is a switch: nothing thread-affine may be
/// live across it (D7).
class IFiberSwitcher
{
  public:
    virtual ~IFiberSwitcher() = default;

    /// Switches from the resumer into the fiber; returns when the fiber switches out or finishes.
    virtual void switchIn() noexcept = 0;

    /// Switches from the fiber out to its resumer; returns when the fiber is switched in again.
    virtual void switchOut() noexcept = 0;

    /// Whether the caller runs on the fiber: on its stack, where the backend placed it there; as the OS's
    /// current fiber, where the OS did. What Fiber::suspend() checks, since a switch out from any other
    /// execution would save that execution's registers in this fiber's place.
    /// @return Whether it does.
    [[nodiscard]] virtual bool runsTheCaller() const noexcept = 0;
};

/// The entry of a fiber a backend prepares: it runs on the fiber's stack.
using FiberMain = void (*)(void* argument) noexcept;

/// A way to switch fibers: one row of FiberBackendTable.
class IFiberBackend
{
  public:
    virtual ~IFiberBackend() = default;

    /// Which backend it is.
    /// @return Its enumerator.
    [[nodiscard]] virtual FiberBackend kind() const noexcept = 0;

    /// A switcher whose first switchIn() runs main(argument) on @p stack. main's last act is a final
    /// switchOut() (Fiber::run's switchOutForGood()), after which the switcher is never switched in again: it
    /// does not return.
    /// @param stack The fiber's stack; must outlive the switcher.
    /// @param main What the fiber runs.
    /// @param argument Its argument.
    /// @return The switcher; or why the backend cannot run a fiber on @p stack.
    /// @throws std::bad_alloc When the switcher cannot be allocated.
    [[nodiscard]] virtual std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> prepare(
        FiberStack& stack, FiberMain main, void* argument) = 0;
};

/// Names one backend as a type, for the backend files' instances below.
template <FiberBackend Backend>
struct FiberBackendTag
{
};

namespace detail
{
    /// The None backend's instance (FiberBackendNone.cpp, compiled into every build).
    /// @return It.
    [[nodiscard]] IFiberBackend& fiberBackendInstance(FiberBackendTag<FiberBackend::None> tag) noexcept;

    /// The Switch backend's instance (SwitchFiber.cpp, compiled where cmake/IsolineFiberBackend.cmake selects
    /// it).
    /// @return It.
    [[nodiscard]] IFiberBackend& fiberBackendInstance(FiberBackendTag<FiberBackend::Switch> tag) noexcept;

    /// The WindowsFiber backend's instance (FiberWindows.cpp, compiled where cmake/IsolineFiberBackend.cmake
    /// selects it).
    /// @return It.
    [[nodiscard]] IFiberBackend& fiberBackendInstance(
        FiberBackendTag<FiberBackend::WindowsFiber> tag) noexcept;

    /// The UContext backend's instance (FiberUContext.cpp, compiled where cmake/IsolineFiberBackend.cmake
    /// selects it, or adds it beside Switch).
    /// @return It.
    [[nodiscard]] IFiberBackend& fiberBackendInstance(FiberBackendTag<FiberBackend::UContext> tag) noexcept;
} // namespace detail

/// The backend of @p backend. Pre (checked): compiled into this build (compiledFiberBackends()).
/// @param backend The backend.
/// @return It.
[[nodiscard]] IFiberBackend& backendOf(FiberBackend backend) noexcept;

} // namespace isoline::fiber
