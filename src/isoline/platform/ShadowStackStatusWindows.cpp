// SPDX-License-Identifier: Apache-2.0
// Windows x64's row of the shadow-stack status, each observation probed once: the processor's CET_SS bit
// (CPUID); the process's user shadow-stack mitigation policy (GetProcessMitigationPolicy(
// ProcessUserShadowStackPolicy), Windows 10 2004 and later), whose query answering is the kernel's interface
// and whose EnableUserShadowStack is this process's enforcement; and IsUserCetAvailableInEnvironment(
// USER_CET_ENVIRONMENT_WIN32_PROCESS), whether the system turned user-mode CET on at all, since the policy
// query answers on a system that never did (a processor or a VM without it, or the feature off). Windows
// turns it on for an image linked /CETCOMPAT, in compatibility mode, where the hardware and the system's
// policy allow it; there is no library step.
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include <intrin.h>

#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/ThisPlatform.hpp>

// windows.h defines min and max as macros, which break std::numeric_limits<…>::max() and std::min
// wherever they follow it; NOMINMAX leaves them out.
#define NOMINMAX
#include <windows.h>

namespace isoline::platform
{

static_assert(ThisPlatform.system == OperatingSystem::Windows
                  && ThisPlatform.architecture == Architecture::X64,
              "ShadowStackStatusWindows.cpp is Windows x64's shadow-stack row");

namespace
{
    /// CPUID leaf 7, subleaf 0's ECX bit of CET's shadow stack (CET_SS).
    constexpr auto CetShadowStackBit = 1 << 7;

    /// Whether the processor implements CET's shadow stack.
    [[nodiscard]] CapabilityState processorSupport() noexcept
    {
        auto registers = std::array<int, 4> {};
        __cpuidex(registers.data(), 7, 0);
        return (registers[2] & CetShadowStackBit) != 0 ? CapabilityState::Supported
                                                       : CapabilityState::Unsupported;
    }

    /// The process's user shadow-stack policy; none where the system has no such query.
    [[nodiscard]] std::optional<PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY> userShadowStackPolicy() noexcept
    {
        auto policy = PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY {};
        if (GetProcessMitigationPolicy(
                GetCurrentProcess(), ProcessUserShadowStackPolicy, &policy, sizeof(policy))
            == 0)
            return std::nullopt;
        return policy;
    }

    /// IsUserCetAvailableInEnvironment's environment of a Win32 process (USER_CET_ENVIRONMENT_WIN32_PROCESS),
    /// spelled here because older SDKs lack it.
    constexpr auto UserCetEnvironmentWin32Process = DWORD { 0 };

    /// IsUserCetAvailableInEnvironment's signature (sysinfoapi.h; Windows 10 2004 and later).
    using IsUserCetAvailableFunction = BOOL(WINAPI*)(DWORD);

    /// Whether the system turned user-mode CET on for Win32 processes: IsUserCetAvailableInEnvironment,
    /// resolved at run time, since an older system or wine lacks it (an import would keep the binary from
    /// loading there), which counts as off.
    [[nodiscard]] CapabilityState kernelFeature() noexcept
    {
        auto* const module = GetModuleHandleW(L"kernel32.dll");
        auto const procedure =
            module != nullptr ? GetProcAddress(module, "IsUserCetAvailableInEnvironment") : nullptr;
        if (procedure == nullptr)
            return CapabilityState::Unsupported;
        auto const isAvailable =
            reinterpret_cast<IsUserCetAvailableFunction>(reinterpret_cast<void (*)()>(procedure));
        return isAvailable(UserCetEnvironmentWin32Process) != FALSE ? CapabilityState::Supported
                                                                    : CapabilityState::Unsupported;
    }

    /// Windows x64's observations, and this process's enforcement.
    [[nodiscard]] std::unique_ptr<IShadowStackStatus> probe()
    {
        auto const policy = userShadowStackPolicy();
        auto const observations = observeEach([&policy](ShadowStackEvidence evidence) {
            switch (evidence)
            {
                case ShadowStackEvidence::ProcessorFeature: return processorSupport();
                case ShadowStackEvidence::KernelInterface:
                    return policy.has_value() ? CapabilityState::Supported : CapabilityState::Unsupported;
                case ShadowStackEvidence::KernelFeature: return kernelFeature();
                case ShadowStackEvidence::LibraryVersion: // Windows has no library step.
                case ShadowStackEvidence::LibraryMarked: return CapabilityState::Supported;
            }
            return CapabilityState::Unsupported;
        });
        return std::make_unique<ObservedShadowStackStatus>(
            observations,
            policy.has_value() && policy->EnableUserShadowStack != 0 ? ShadowStackEnforcement::Enforced
                                                                     : ShadowStackEnforcement::Off);
    }
} // namespace

std::unique_ptr<IShadowStackStatus> makeSystemShadowStackStatus()
{
    return probe();
}

} // namespace isoline::platform
