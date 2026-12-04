// SPDX-License-Identifier: Apache-2.0
#pragma once

// isoline_fault_probe's scenarios: each one sets up dispositions and Isoline's fault handler, then faults or
// sends itself a signal, so that tests/faults/expect_fault.py can assert how the process ends. Every outcome
// that ends a process lives here rather than in a unit test. The scenarios common to every platform are in
// FaultProbeMain.cpp; the platform's own (FaultProbePosix.cpp, FaultProbeWindows.cpp) come from
// platformScenarios(), the file CMake selects.

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string_view>

namespace isoline::execution
{
class FaultHandler;
} // namespace isoline::execution

namespace isoline::faults
{

/// One scenario: its name on the command line, and what it does. Returning ends the probe with the
/// returned status, which a scenario expected to die never reaches.
struct ProbeScenario
{
    std::string_view name;  ///< Its name, as tests/faults/CMakeLists.txt spells it.
    int (*run)() = nullptr; ///< Sets up and faults.
};

/// The platform's own scenarios.
[[nodiscard]] std::span<ProbeScenario const> platformScenarios() noexcept;

enum class ProbeExit : uint8_t;

/// Installs Isoline's fault handler on the system's interception, kept for the process's lifetime, with the
/// host target's pinned registers (or, on a host no backend generates code for, the ones FaultingCode's
/// PinnedRegistersTable names), and checks that it took over every fault signal (interceptsFaults()).
/// @return Nothing; or InstallFailed, or NotIntercepting when the dispositions are still the previous ones.
[[nodiscard]] std::expected<void, ProbeExit> installFaultHandler();

/// The positive control of every scenario: whether Isoline's handler is now the disposition of every
/// signal the platform intercepts, rather than the one the scenario set before. Where it cannot be read back
/// (a vectored exception handler, Windows), true.
[[nodiscard]] bool interceptsFaults();

/// The handler installFaultHandler() installed; null before.
[[nodiscard]] std::shared_ptr<execution::FaultHandler> installedFaultHandler();

/// Destroys the handler installFaultHandler() installed: it uninstalls (or passes through).
void destroyFaultHandler();

/// Reads an address that is not mapped: a host fault, at no fault site.
void hostFault();

/// The probe's own exit statuses, apart from those a scenario's handlers choose.
enum class ProbeExit : uint8_t
{
    Survived = 0,        ///< The scenario returned: its fault or signal did not end it.
    Usage = 2,           ///< No or an unknown scenario.
    InstallFailed = 3,   ///< The handler or a disposition could not be installed.
    NotIntercepting = 4, ///< The handler installed, but a fault signal's disposition is not Isoline's.
    NotPrepared = 5,     ///< Engine::prepareThread() refused, or left the thread without its stack.
    /// The positive control of a scenario running guard-page code failed: its code has no fault site, or a
    /// guest's fault at one did not become the site's trap, so the handler could not have told the host's
    /// fault from a guest's.
    GuestFaultNotTrapped = 6,
    /// The positive control of a scenario writing to sealed code failed: the system refused to seal it, or
    /// the sealed code did not hold or run what was sealed.
    CodeNotSealed = 7,
    /// Control Flow Guard is not enforced in a build that must enforce it (ISOLINE_CONTROL_FLOW_GUARD).
    ControlFlowGuardNotEnforced = 8,
    /// The positive control of the Control Flow Guard scenario failed: compiled code did not run through its
    /// trampoline, the one valid call target.
    TrampolineNotCalled = 9,
    /// The scenario needs guard-page code, which this host's backend withholds
    /// (execution::hostRunsGuardPageCode()): it could not run here, which the test counts as skipped.
    GuardPageCodeWithheld = 10,
};

} // namespace isoline::faults
