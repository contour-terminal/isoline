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
    WindowsFiber, ///< The OS's fibers, CreateFiberEx and SwitchToFiber (Task 2).
    UContext,     ///< makecontext and swapcontext (Task 2).
};

/// The last FiberBackend enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFiberBackend = FiberBackend::UContext;

/// One backend: D3's table as data.
struct FiberBackendRow
{
    FiberBackend backend = FiberBackend::None; ///< The backend; equal to the row's index.
    std::string_view name;                     ///< Its name, for messages and the benchmark.
    std::string_view notes;                    ///< Where it is the default, and what it keeps.
};

/// Every FiberBackend, at its enumerator's index.
inline constexpr auto FiberBackendTable = std::to_array<FiberBackendRow>({
    { .backend = FiberBackend::None,
      .name = "none",
      .notes = "a target without a backend: every fiber is refused with Unsupported" },
    { .backend = FiberBackend::Switch,
      .name = "switch",
      .notes = "Linux, macOS, FreeBSD on x86-64 (System V: rbx, rbp, r12-r15, rsp; the CET shadow stack) and "
               "arm64 (AAPCS64: x19-x30, d8-d15, sp; the GCS; BTI-clean); no FP control state" },
    { .backend = FiberBackend::WindowsFiber,
      .name = "windows-fiber",
      .notes =
          "Windows on x86-64 and arm64: CreateFiberEx and SwitchToFiber keep the TIB's stack bounds, the "
          "SEH chain, DeallocationStack and CET consistent" },
    { .backend = FiberBackend::UContext,
      .name = "ucontext",
      .notes =
          "any other target (s390x, ...; the interpreters only): makecontext and swapcontext, a signal-mask "
          "system call per switch" },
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

    /// A switcher whose first switchIn() runs main(argument) on @p stack; when main returns, the backend
    /// switches out for the last time, never returning into the fiber.
    /// @param stack The fiber's stack; must outlive the switcher.
    /// @param main What the fiber runs.
    /// @param argument Its argument.
    /// @return The switcher; or why the backend cannot run a fiber on @p stack.
    [[nodiscard]] virtual std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> prepare(
        FiberStack& stack, FiberMain main, void* argument) noexcept = 0;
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
} // namespace detail

/// The backend of @p backend. Pre (checked): compiled into this build (compiledFiberBackends()).
/// @param backend The backend.
/// @return It.
[[nodiscard]] IFiberBackend& backendOf(FiberBackend backend) noexcept;

} // namespace isoline::fiber
