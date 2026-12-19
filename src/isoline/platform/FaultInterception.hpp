// SPDX-License-Identifier: Apache-2.0
#pragma once

// Where faults reach Isoline: the process-wide hook its fault handler (execution::FaultHandler, Task 14)
// installs. POSIX installs the platform's FaultSignalTable row with sigaction and chains every fault the
// entry does not resume to the disposition it replaced (ChainActionTable); Windows adds a first vectored
// exception handler, whose chaining is native.

#include <cstdint>
#include <expected>

#include <isoline/platform/FaultContext.hpp>

namespace isoline::platform
{

/// What the entry decided of a fault.
enum class FaultVerdict : uint8_t
{
    Chain,  ///< Not a guest's: what would have happened without Isoline happens.
    Resume, ///< Handled: the thread resumes where the context now points.
};

/// The function a fault reaches, on the faulting thread, in a signal handler or a vectored handler: it must
/// be async-signal-safe.
using FaultEntry = FaultVerdict (*)(IFaultContext& context) noexcept;

/// Why install() refused.
enum class InterceptionError : uint8_t
{
    InstallRefused,      ///< The system refused the disposition (or a sanitizer kept its own in place).
    AlreadyIntercepting, ///< An entry is installed already: there is one per process.
};

/// What uninstall() left behind.
enum class InterceptionState : uint8_t
{
    /// Every previous disposition is back: Isoline's handler is gone.
    Removed,
    /// Another handler was installed over Isoline's on some signal, and may chain to it: Isoline's stays
    /// there, passing every fault to the disposition it replaced, so that no chain is cut.
    PassThrough,
};

/// The process's fault hook. Dispositions are process-wide, so there is one (systemFaultInterception()).
class IFaultInterception
{
  public:
    virtual ~IFaultInterception() = default;

    /// Installs @p entry for every fault of this platform, keeping each previous disposition (its sa_mask
    /// included) for chaining.
    /// @param entry What every fault reaches first (not null).
    /// @return Nothing; or AlreadyIntercepting, or InstallRefused when the system kept another disposition.
    [[nodiscard]] virtual std::expected<void, InterceptionError> install(FaultEntry entry) noexcept = 0;

    /// Restores the previous dispositions where Isoline's is still the installed one; elsewhere it stays
    /// installed and passes every fault through. Without an install, nothing.
    /// @return Removed, or PassThrough when any signal keeps Isoline's handler.
    [[nodiscard]] virtual InterceptionState uninstall() noexcept = 0;
};

/// The process's fault interception, the platform's (FaultInterceptionPosix.cpp,
/// FaultInterceptionWindows.cpp).
/// @return It; it lives as long as the process, since a chained handler may still reach it.
[[nodiscard]] IFaultInterception& systemFaultInterception() noexcept;

} // namespace isoline::platform
