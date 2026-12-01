// SPDX-License-Identifier: Apache-2.0
// Linux x86-64's row of the shadow-stack status: the processor's CET_SS bit (CPUID), the kernel's
// arch_prctl(ARCH_SHSTK_STATUS) (Linux 6.6 and later, Documentation/arch/x86/shstk.rst), and the C library's
// version, since glibc enables the shadow stack at startup, from 2.39 on, when the binary and every object it
// loads are marked for it and the tunable glibc.cpu.hwcaps=SHSTK asks it to (glibc leaves CET inactive by
// default since 2.39; glibc.cpu.x86_shstk=on alone does not enable it). Each is probed once.
#include <sys/syscall.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

#include <cpuid.h>
#include <unistd.h>

#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/ThisPlatform.hpp>

namespace isoline::platform
{

static_assert(ThisPlatform.system == OperatingSystem::Linux && ThisPlatform.architecture == Architecture::X64,
              "ShadowStackStatusLinux.cpp is Linux x86-64's shadow-stack row");

namespace
{
    /// arch_prctl's query of the shadow-stack features enabled for the calling thread
    /// (arch/x86/include/uapi/asm/prctl.h), spelled here because older kernel headers lack it.
    constexpr auto ArchShadowStackStatus = 0x5005;

    /// The shadow stack's bit of ARCH_SHSTK_STATUS's features (ARCH_SHSTK_SHSTK).
    constexpr auto ArchShadowStackEnabled = uint64_t { 1 } << 0;

    /// CPUID leaf 7, subleaf 0's ECX bit of CET's shadow stack (CET_SS).
    constexpr auto CetShadowStackBit = uint32_t { 1 } << 7;

    /// The first glibc that enables a shadow stack at startup: its major and minor version.
    constexpr auto FirstShadowStackLibrary = std::pair { 2, 39 };

    /// Whether the processor implements CET's shadow stack.
    [[nodiscard]] CapabilityState processorSupport() noexcept
    {
        auto eax = 0U;
        auto ebx = 0U;
        auto ecx = 0U;
        auto edx = 0U;
        if (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) == 0)
            return CapabilityState::Unsupported;
        return (ecx & CetShadowStackBit) != 0 ? CapabilityState::Supported : CapabilityState::Unsupported;
    }

    /// The shadow-stack features the kernel reports enabled for this thread; none where it has no such query.
    [[nodiscard]] std::optional<uint64_t> kernelFeatures() noexcept
    {
        auto features = uint64_t { 0 };
        if (syscall(SYS_arch_prctl, ArchShadowStackStatus, &features) != 0)
            return std::nullopt;
        return features;
    }

    /// The C library's (major, minor) version, where it is glibc: "glibc 2.43" reads as (2, 43).
    [[nodiscard]] std::optional<std::pair<int, int>> glibcVersion() noexcept
    {
        auto text = std::array<char, 64> {};
        auto const length = confstr(_CS_GNU_LIBC_VERSION, text.data(), text.size());
        if (length == 0 || length > text.size())
            return std::nullopt;
        auto const version = std::string_view { text.data(), length - 1 };
        constexpr auto Prefix = std::string_view { "glibc " };
        if (!version.starts_with(Prefix))
            return std::nullopt;
        auto major = 0;
        auto minor = 0;
        auto const* const end = version.data() + version.size();
        auto const parsedMajor = std::from_chars(version.data() + Prefix.size(), end, major);
        if (parsedMajor.ec != std::errc {} || parsedMajor.ptr == end || *parsedMajor.ptr != '.')
            return std::nullopt;
        if (std::from_chars(parsedMajor.ptr + 1, end, minor).ec != std::errc {})
            return std::nullopt;
        return std::pair { major, minor };
    }

    /// Whether the C library is glibc 2.39 or later.
    [[nodiscard]] CapabilityState librarySupport() noexcept
    {
        auto const version = glibcVersion();
        return version.has_value() && *version >= FirstShadowStackLibrary ? CapabilityState::Supported
                                                                          : CapabilityState::Unsupported;
    }

    /// Linux x86-64's answers, probed at construction.
    class LinuxShadowStackStatus final: public IShadowStackStatus
    {
      public:
        LinuxShadowStackStatus() noexcept:
            _features { kernelFeatures() },
            _supported { processorSupport(),
                         _features.has_value() ? CapabilityState::Supported : CapabilityState::Unsupported,
                         librarySupport() }
        {
        }

        [[nodiscard]] CapabilityState supports(ShadowStackRequirement requirement) const noexcept override
        {
            return _supported[std::to_underlying(requirement)];
        }

        [[nodiscard]] ShadowStackEnforcement enforcement() const noexcept override
        {
            return (_features.value_or(0) & ArchShadowStackEnabled) != 0 ? ShadowStackEnforcement::Enforced
                                                                         : ShadowStackEnforcement::Off;
        }

      private:
        std::optional<uint64_t> _features; ///< ARCH_SHSTK_STATUS's features; none without the query.
        /// Each requirement's state, by ShadowStackRequirement: the processor's, the kernel's, the library's.
        std::array<CapabilityState, ShadowStackRequirementTable.size()> _supported;
    };
} // namespace

std::unique_ptr<IShadowStackStatus> makeSystemShadowStackStatus()
{
    return std::make_unique<LinuxShadowStackStatus>();
}

} // namespace isoline::platform
