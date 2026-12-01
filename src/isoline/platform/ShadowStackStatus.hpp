// SPDX-License-Identifier: Apache-2.0
#pragma once

// Whether this process runs on a shadow stack (Intel CET's on x86-64), and whether the runner could make it:
// the probe behind the shadow-stack proof (tests/platform/ShadowStackEnforcement.cpp, the [shadow-stack]
// cases). Generated code is correct either way: the trampoline saves the shadow-stack pointer, which reads 0
// where there is none, and the trap exit unwinds only a non-zero one (compiler/machine/ShadowStack.hpp).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/platform/HardwareCapabilities.hpp>

namespace isoline::platform
{

/// What a runner needs before a process of it can run on a shadow stack, in the order a probe checks them.
enum class ShadowStackRequirement : uint8_t
{
    Processor, ///< The processor implements shadow stacks (x86-64: CET_SS, CPUID.(EAX=7,ECX=0):ECX[7]).
    Kernel,    ///< The kernel gives user space one: built for it, and turned on for this processor.
    Library,   ///< The C library enables it at startup when asked (glibc 2.39 or later, built with
               ///< --enable-cet; the tunable glibc.cpu.hwcaps=SHSTK); Windows has no such step.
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
      .missing = "the kernel gives user space no shadow stack (Linux: no ARCH_SHSTK_STATUS, or no user_shstk "
                 "in /proc/cpuinfo; Windows: no user shadow-stack policy, or user CET unavailable)" },
    { .requirement = ShadowStackRequirement::Library,
      .missing = "the C library cannot enable a shadow stack at startup (glibc 2.39 or later, with libc and "
                 "the dynamic loader marked for shadow stacks: built with --enable-cet)" },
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

/// One thing a probe observes of the runner. Each decides part of one requirement: the interface's answer
/// alone is not enough, since a kernel built for shadow stacks answers its query on a processor or a VM it
/// never turns them on for, and a glibc new enough but built without CET support never enables one.
enum class ShadowStackEvidence : uint8_t
{
    ProcessorFeature, ///< CPUID reports CET_SS.
    KernelInterface,  ///< The kernel's query answers. Linux: arch_prctl(ARCH_SHSTK_STATUS), a kernel built
                      ///< with CONFIG_X86_USER_SHADOW_STACK; Windows: GetProcessMitigationPolicy(
                      ///< ProcessUserShadowStackPolicy).
    KernelFeature,    ///< The kernel turned shadow stacks on for user space. Linux: /proc/cpuinfo lists
                      ///< user_shstk, which the kernel clears where XSAVES lacks CET_U (some VMs) or under
                      ///< nousershstk, though ARCH_SHSTK_STATUS still answers; Windows:
                      ///< IsUserCetAvailableInEnvironment(USER_CET_ENVIRONMENT_WIN32_PROCESS).
    LibraryVersion,   ///< The C library is glibc 2.39 or later. Windows has no library step: met.
    LibraryMarked,    ///< The C library and the dynamic loader are marked for shadow stacks
                      ///< (GNU_PROPERTY_X86_FEATURE_1_SHSTK in their property notes: a glibc built with
                      ///< --enable-cet), without which glibc never enables one. Windows: met.
};

/// The last ShadowStackEvidence enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastShadowStackEvidence = ShadowStackEvidence::LibraryMarked;

/// One observation, and the requirement it is part of.
struct ShadowStackEvidenceRow
{
    ShadowStackEvidence evidence;       ///< The observation; equal to the row's index.
    ShadowStackRequirement requirement; ///< The requirement it decides with the others of its rows.
};

/// The observations, at their enumerators' indexes, in their requirements' order.
inline constexpr auto ShadowStackEvidenceTable = std::to_array<ShadowStackEvidenceRow>({
    { .evidence = ShadowStackEvidence::ProcessorFeature, .requirement = ShadowStackRequirement::Processor },
    { .evidence = ShadowStackEvidence::KernelInterface, .requirement = ShadowStackRequirement::Kernel },
    { .evidence = ShadowStackEvidence::KernelFeature, .requirement = ShadowStackRequirement::Kernel },
    { .evidence = ShadowStackEvidence::LibraryVersion, .requirement = ShadowStackRequirement::Library },
    { .evidence = ShadowStackEvidence::LibraryMarked, .requirement = ShadowStackRequirement::Library },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        auto covered = std::array<bool, ShadowStackRequirementTable.size()> {};
        for (auto const& row: ShadowStackEvidenceTable)
        {
            if (std::to_underlying(row.evidence) != index++)
                return false;
            covered.at(std::to_underlying(row.requirement)) = true;
        }
        return index == std::size_t { std::to_underlying(LastShadowStackEvidence) } + 1
               && std::ranges::all_of(covered, [](bool isCovered) { return isCovered; });
    }(),
    "ShadowStackEvidenceTable holds one row per ShadowStackEvidence, at its enumerator's index, and every "
    "ShadowStackRequirement has one");

/// What a probe observed, by ShadowStackEvidence.
using ShadowStackObservations = std::array<CapabilityState, ShadowStackEvidenceTable.size()>;

/// The observations @p observe makes, one per ShadowStackEvidenceTable row: a probe's one place to fill them,
/// so that a row of its platform is answered by a switch over ShadowStackEvidence, which names a new
/// enumerator wherever it is unanswered.
/// @param observe The observation of one evidence: CapabilityState(ShadowStackEvidence).
/// @return Every row's observation.
template <typename Observe>
[[nodiscard]] ShadowStackObservations observeEach(Observe const& observe)
{
    auto observations = ShadowStackObservations {};
    for (auto const& row: ShadowStackEvidenceTable)
        observations.at(std::to_underlying(row.evidence)) = observe(row.evidence);
    return observations;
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

/// The status a probe's observations give: a requirement is met where every observation of it is, or where
/// this process runs on a shadow stack, which proves each one whatever an observation missed (a container's
/// masked /proc/cpuinfo).
class ObservedShadowStackStatus final: public IShadowStackStatus
{
  public:
    /// @param observations What the probe observed.
    /// @param enforcement Whether this process runs on a shadow stack.
    ObservedShadowStackStatus(ShadowStackObservations observations,
                              ShadowStackEnforcement enforcement) noexcept:
        _observations { observations }, _enforcement { enforcement }
    {
    }

    /// @copydoc IShadowStackStatus::supports
    [[nodiscard]] CapabilityState supports(ShadowStackRequirement requirement) const noexcept override
    {
        if (_enforcement == ShadowStackEnforcement::Enforced)
            return CapabilityState::Supported;
        for (auto const& row: ShadowStackEvidenceTable)
            if (row.requirement == requirement
                && _observations[std::to_underlying(row.evidence)] != CapabilityState::Supported)
                return CapabilityState::Unsupported;
        return CapabilityState::Supported;
    }

    /// @copydoc IShadowStackStatus::enforcement
    [[nodiscard]] ShadowStackEnforcement enforcement() const noexcept override { return _enforcement; }

  private:
    ShadowStackObservations _observations; ///< What the probe observed.
    ShadowStackEnforcement _enforcement;   ///< Whether this process runs on a shadow stack.
};

/// GNU_PROPERTY_X86_FEATURE_1_AND's bit of IBT (an object whose indirect branches land on endbr64).
inline constexpr auto GnuPropertyX86FeatureIbt = uint32_t { 1 } << 0;

/// GNU_PROPERTY_X86_FEATURE_1_AND's bit of SHSTK (an object that runs correctly on a shadow stack).
inline constexpr auto GnuPropertyX86FeatureShadowStack = uint32_t { 1 } << 1;

/// The x86 features an ELF object's notes mark it for: GNU_PROPERTY_X86_FEATURE_1_AND of its
/// NT_GNU_PROPERTY_TYPE_0 note, as a PT_GNU_PROPERTY or PT_NOTE segment holds it.
/// @param notes The segment's bytes.
/// @param alignment The segment's alignment (its p_align: 8 for a 64-bit property note, 4 for older notes).
/// @return The feature bits (GnuPropertyX86Feature*); 0 where no note carries the property, or a note is
/// malformed.
[[nodiscard]] uint32_t x86FeaturesOfNotes(std::span<std::byte const> notes, std::size_t alignment) noexcept;

/// The (major, minor) version of the glibc that @p version names, as confstr(_CS_GNU_LIBC_VERSION) gives it.
/// @param version The text: "glibc 2.43" reads as (2, 43).
/// @return The version; none for another C library's text, or a malformed one.
[[nodiscard]] std::optional<std::pair<int, int>> glibcVersionOf(std::string_view version) noexcept;

/// Whether @p path, a loaded object's name as dl_iterate_phdr reports it, is the C library's: its file name
/// is glibc's soname, libc.so.<version>. What finds libc's object by name, since the address of one of its
/// functions is, in a non-PIE executable, the executable's own PLT entry.
/// @param path The object's path (dl_phdr_info::dlpi_name); empty for the main program.
/// @return Whether it is.
[[nodiscard]] bool isCLibraryObject(std::string_view path) noexcept;

/// Whether the /proc/cpuinfo text @p cpuInfo lists @p flag on its first processor's flags line.
/// @param cpuInfo The text.
/// @param flag The flag, a whole word (user_shstk).
/// @return Whether it is listed.
[[nodiscard]] bool cpuInfoListsFlag(std::string_view cpuInfo, std::string_view flag) noexcept;

/// The runner's and this process's shadow-stack status, by this build's platform row (the CMake-selected
/// ShadowStackStatus{Linux,Windows,None}.cpp).
/// @return It, probed now.
[[nodiscard]] std::unique_ptr<IShadowStackStatus> makeSystemShadowStackStatus();

} // namespace isoline::platform
