// SPDX-License-Identifier: Apache-2.0
// Windows x64's row of the shadow-stack status: the processor's CET_SS bit (CPUID), and the process's user
// shadow-stack mitigation policy (GetProcessMitigationPolicy(ProcessUserShadowStackPolicy), Windows 10 2004
// and later), whose query answering is the kernel's support and whose EnableUserShadowStack is this process's
// enforcement. Windows turns it on for an image linked /CETCOMPAT, in compatibility mode, where the hardware
// and the system's policy allow it; there is no library step. Each is probed once.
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

    /// Windows x64's answers, probed at construction.
    class WindowsShadowStackStatus final: public IShadowStackStatus
    {
      public:
        WindowsShadowStackStatus() noexcept:
            _policy { userShadowStackPolicy() },
            _supported { processorSupport(),
                         _policy.has_value() ? CapabilityState::Supported : CapabilityState::Unsupported,
                         CapabilityState::Supported }
        {
        }

        [[nodiscard]] CapabilityState supports(ShadowStackRequirement requirement) const noexcept override
        {
            return _supported[std::to_underlying(requirement)];
        }

        [[nodiscard]] ShadowStackEnforcement enforcement() const noexcept override
        {
            return _policy.has_value() && _policy->EnableUserShadowStack != 0
                       ? ShadowStackEnforcement::Enforced
                       : ShadowStackEnforcement::Off;
        }

      private:
        std::optional<PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY> _policy; ///< The policy; none unanswered.
        /// Each requirement's state, by ShadowStackRequirement: the processor's, the kernel's, the library's
        /// (Windows has no library step: met).
        std::array<CapabilityState, ShadowStackRequirementTable.size()> _supported;
    };
} // namespace

std::unique_ptr<IShadowStackStatus> makeSystemShadowStackStatus()
{
    return std::make_unique<WindowsShadowStackStatus>();
}

} // namespace isoline::platform
