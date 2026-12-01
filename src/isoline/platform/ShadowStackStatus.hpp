// SPDX-License-Identifier: Apache-2.0
#pragma once

// Whether this process runs on a shadow stack (Intel CET's on x86-64), and whether the runner could make it:
// the probe behind the shadow-stack proof (tests/platform/ShadowStackEnforcement.cpp, the [shadow-stack]
// cases). Generated code is correct either way: the trampoline saves the shadow-stack pointer, which reads 0
// where there is none, and the trap exit unwinds only a non-zero one (compiler/machine/ShadowStack.hpp).

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>
#include <utility>

#include <isoline/platform/HardwareCapabilities.hpp>

namespace isoline::platform
{

/// What a runner needs before a process of it can run on a shadow stack, in the order a probe checks them.
enum class ShadowStackRequirement : uint8_t
{
    Processor, ///< The processor implements shadow stacks (x86-64: CET_SS, CPUID.(EAX=7,ECX=0):ECX[7]).
    Kernel,    ///< The kernel gives user space one: Linux answers arch_prctl(ARCH_SHSTK_STATUS); Windows
               ///< answers GetProcessMitigationPolicy(ProcessUserShadowStackPolicy).
    Library,   ///< The C library enables it at startup when asked (glibc 2.39 or later, the tunable
               ///< glibc.cpu.hwcaps=SHSTK); Windows has no such step.
};

/// The last ShadowStackRequirement enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastShadowStackRequirement = ShadowStackRequirement::Library;

/// One requirement, and what a runner that lacks it is told.
struct ShadowStackRequirementRow
{
    ShadowStackRequirement requirement; ///< The requirement; equal to the row's index.
    std::string_view missing;           ///< Why shadow stacks cannot be enforced without it.
};

/// The requirements, at their enumerators' indexes: a skip's exact reason is its row's text.
inline constexpr auto ShadowStackRequirementTable = std::to_array<ShadowStackRequirementRow>({
    { .requirement = ShadowStackRequirement::Processor,
      .missing = "the processor implements no shadow stack" },
    { .requirement = ShadowStackRequirement::Kernel,
      .missing =
          "the kernel gives user space no shadow stack (no ARCH_SHSTK_STATUS, no user shadow-stack policy)" },
    { .requirement = ShadowStackRequirement::Library,
      .missing = "the C library cannot enable a shadow stack at startup (glibc 2.39 or later is needed)" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ShadowStackRequirementTable)
            if (std::to_underlying(row.requirement) != index++)
                return false;
        return index == std::size_t { std::to_underlying(LastShadowStackRequirement) } + 1;
    }(),
    "ShadowStackRequirementTable holds one row per ShadowStackRequirement, at its enumerator's index");

/// Why a runner cannot enforce shadow stacks: the reason its row gives.
/// @param requirement The requirement it lacks.
/// @return The row's text.
[[nodiscard]] constexpr std::string_view describeMissing(ShadowStackRequirement requirement) noexcept
{
    return ShadowStackRequirementTable[std::to_underlying(requirement)].missing;
}

/// Whether this process runs on a shadow stack.
enum class ShadowStackEnforcement : uint8_t
{
    Off,      ///< It does not: every return is unchecked, and reading the shadow-stack pointer gives 0.
    Enforced, ///< It does: a return to an address other than the one its call pushed ends the process.
};

/// The last ShadowStackEnforcement enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastShadowStackEnforcement = ShadowStackEnforcement::Enforced;

/// The system's answers about shadow stacks, each probed once: what the runner supports, and whether this
/// process runs on one. Reached only through this interface, so that a test can lack any requirement.
class IShadowStackStatus
{
  public:
    virtual ~IShadowStackStatus() = default;

    /// Whether the runner meets @p requirement.
    /// @param requirement The requirement.
    /// @return Its state.
    [[nodiscard]] virtual CapabilityState supports(ShadowStackRequirement requirement) const noexcept = 0;

    /// Whether this process runs on a shadow stack (Linux: arch_prctl(ARCH_SHSTK_STATUS)'s ARCH_SHSTK_SHSTK;
    /// Windows: the user shadow-stack policy's EnableUserShadowStack).
    /// @return Its enforcement.
    [[nodiscard]] virtual ShadowStackEnforcement enforcement() const noexcept = 0;
};

/// Whether a process of the runner @p status describes can run on a shadow stack: every requirement met.
/// @param status The runner's answers.
/// @return Nothing; or the first requirement, in ShadowStackRequirementTable's order, it lacks.
[[nodiscard]] inline std::expected<void, ShadowStackRequirement> enforceability(
    IShadowStackStatus const& status) noexcept
{
    for (auto const& row: ShadowStackRequirementTable)
        if (status.supports(row.requirement) != CapabilityState::Supported)
            return std::unexpected { row.requirement };
    return {};
}

/// A platform without shadow stacks: no requirement met, enforcement Off.
class NoShadowStackStatus final: public IShadowStackStatus
{
  public:
    /// @copydoc IShadowStackStatus::supports
    [[nodiscard]] CapabilityState supports(ShadowStackRequirement /*requirement*/) const noexcept override
    {
        return CapabilityState::Unsupported;
    }

    /// @copydoc IShadowStackStatus::enforcement
    [[nodiscard]] ShadowStackEnforcement enforcement() const noexcept override
    {
        return ShadowStackEnforcement::Off;
    }
};

/// The runner's and this process's shadow-stack status, by this build's platform row (the CMake-selected
/// ShadowStackStatus{Linux,Windows,None}.cpp).
/// @return It, probed now.
[[nodiscard]] std::unique_ptr<IShadowStackStatus> makeSystemShadowStackStatus();

} // namespace isoline::platform
