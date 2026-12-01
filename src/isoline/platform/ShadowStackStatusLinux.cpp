// SPDX-License-Identifier: Apache-2.0
// Linux x86-64's row of the shadow-stack status, each observation probed once: the processor's CET_SS bit
// (CPUID); the kernel's arch_prctl(ARCH_SHSTK_STATUS) (Linux 6.6 and later,
// Documentation/arch/x86/shstk.rst), which answers on every kernel built for shadow stacks, and
// /proc/cpuinfo's user_shstk, which says it turned them on for this processor (absent where XSAVES lacks
// CET_U, as in some VMs, or under nousershstk); and the C library: glibc enables the shadow stack at startup,
// from 2.39 on, when the binary and every object it loads are marked for it and the tunable
// glibc.cpu.hwcaps=SHSTK asks it to (glibc leaves CET inactive by default since 2.39; glibc.cpu.x86_shstk=on
// alone does not enable it), and only a glibc built with --enable-cet, whose libc and dynamic loader are
// themselves marked, does so.
#include <sys/auxv.h>
#include <sys/syscall.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <cpuid.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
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
            return CapabilityState::Unsupported; // uncovered(cpuid-leaf-7-absent)
        return (ecx & CetShadowStackBit) != 0 ? CapabilityState::Supported : CapabilityState::Unsupported;
    }

    /// The shadow-stack features the kernel reports enabled for this thread; none where it has no such query.
    [[nodiscard]] std::optional<uint64_t> kernelFeatures() noexcept
    {
        auto features = uint64_t { 0 };
        // One line for both answers: which one a coverage run takes is its kernel's.
        return syscall(SYS_arch_prctl, ArchShadowStackStatus, &features) == 0 ? std::optional { features }
                                                                              : std::nullopt;
    }

    /// The C library's (major, minor) version, where it is glibc: "glibc 2.43" reads as (2, 43).
    [[nodiscard]] std::optional<std::pair<int, int>> glibcVersion() noexcept
    {
        auto text = std::array<char, 64> {};
        auto const length = confstr(_CS_GNU_LIBC_VERSION, text.data(), text.size());
        return glibcVersionOf(length == 0 || length > text.size()
                                  ? std::string_view {}
                                  : std::string_view { text.data(), length - 1 });
    }

    /// Whether the C library is glibc 2.39 or later.
    [[nodiscard]] CapabilityState librarySupport() noexcept
    {
        auto const version = glibcVersion();
        return version.has_value() && *version >= FirstShadowStackLibrary ? CapabilityState::Supported
                                                                          : CapabilityState::Unsupported;
    }

    /// The program header type of a GNU property note's segment (PT_GNU_PROPERTY), spelled here because older
    /// headers lack it.
    constexpr auto ProgramHeaderGnuProperty = uint32_t { 0x6474'e553 };

    /// The text of the file at @p path, read with read(2); empty where it cannot be opened. (A /proc file
    /// reports no size, so it is read in chunks until the end.)
    [[nodiscard]] std::string fileText(char const* path)
    {
        auto text = std::string {};
        auto const descriptor = open(path, O_RDONLY | O_CLOEXEC);
        if (descriptor < 0)
            return text; // uncovered(proc-cpuinfo-unopened)
        auto chunk = std::array<char, 4096> {};
        while (true)
        {
            auto const count = read(descriptor, chunk.data(), chunk.size());
            if (count < 0 && errno == EINTR)
                continue; // uncovered(proc-cpuinfo-read-interrupted)
            if (count <= 0)
                break;
            text.append(chunk.data(), static_cast<std::size_t>(count));
        }
        close(descriptor);
        return text;
    }

    /// Whether the kernel turned shadow stacks on for user space: /proc/cpuinfo's user_shstk.
    [[nodiscard]] CapabilityState kernelFeature()
    {
        return cpuInfoListsFlag(fileText("/proc/cpuinfo"), "user_shstk") ? CapabilityState::Supported
                                                                         : CapabilityState::Unsupported;
    }

    /// How a loaded object to check is found.
    enum class ObjectMatch : uint8_t
    {
        Address,  ///< The object holding an address.
        CLibrary, ///< The C library, by its soname (isCLibraryObject()).
    };

    /// A loaded object to check, and what it was found marked for.
    struct MarkedObject
    {
        ObjectMatch match = ObjectMatch::Address; ///< How it is found.
        std::uintptr_t address = 0;               ///< An address inside it, for ObjectMatch::Address.
        std::optional<uint32_t> features {};      ///< Its x86 features; none until it is found.
    };

    /// Whether @p info is @p object's loaded object.
    [[nodiscard]] bool isObjectOf(dl_phdr_info const& info, MarkedObject const& object) noexcept
    {
        switch (object.match)
        {
            case ObjectMatch::CLibrary:
                return isCLibraryObject(info.dlpi_name != nullptr ? info.dlpi_name : "");
            case ObjectMatch::Address: break;
        }
        return std::ranges::any_of(std::span { info.dlpi_phdr, info.dlpi_phnum },
                                   [&](ElfW(Phdr) const& header) {
                                       auto const begin = info.dlpi_addr + header.p_vaddr;
                                       return header.p_type == PT_LOAD && object.address >= begin
                                              && object.address - begin < header.p_memsz;
                                   });
    }

    /// dl_iterate_phdr's callback: records the x86 features of each object (a std::array<MarkedObject, 2>) it
    /// visits.
    int recordFeatures(dl_phdr_info* info, std::size_t /*size*/, void* data) noexcept
    {
        auto const headers = std::span { info->dlpi_phdr, info->dlpi_phnum };
        for (auto& object: *static_cast<std::array<MarkedObject, 2>*>(data))
        {
            if (!isObjectOf(*info, object))
                continue;
            auto marked = uint32_t { 0 };
            for (auto const& header: headers)
                if (header.p_type == ProgramHeaderGnuProperty || header.p_type == PT_NOTE)
                    marked |= x86FeaturesOfNotes(
                        std::span { reinterpret_cast<std::byte const*>(info->dlpi_addr + header.p_vaddr),
                                    header.p_memsz },
                        header.p_align);
            object.features = marked;
        }
        return 0;
    }

    /// Whether the C library and the dynamic loader are marked for shadow stacks: a glibc built with
    /// --enable-cet. The C library is found by its soname, not by the address of one of its functions, which
    /// in a non-PIE executable is the executable's PLT entry. A static program has no loader (AT_BASE 0) and
    /// no libc.so: its own marking, the object holding this function, stands for both.
    [[nodiscard]] CapabilityState libraryMarked() noexcept
    {
        auto const loader = static_cast<std::uintptr_t>(getauxval(AT_BASE));
        auto const self = reinterpret_cast<std::uintptr_t>(&libraryMarked);
        auto objects =
            loader != 0 ? std::array { MarkedObject { .match = ObjectMatch::CLibrary },
                                       MarkedObject { .address = loader } }
                        : std::array { MarkedObject { .address = self }, MarkedObject { .address = self } };
        dl_iterate_phdr(recordFeatures, &objects);
        return std::ranges::all_of(objects,
                                   [](MarkedObject const& object) {
                                       return (object.features.value_or(0) & GnuPropertyX86FeatureShadowStack)
                                              != 0;
                                   })
                   ? CapabilityState::Supported
                   : CapabilityState::Unsupported;
    }

    /// Linux x86-64's observations, and this process's enforcement.
    [[nodiscard]] std::unique_ptr<IShadowStackStatus> probe()
    {
        auto const features = kernelFeatures();
        auto const observations = observeEach([&features](ShadowStackEvidence evidence) {
            switch (evidence)
            {
                case ShadowStackEvidence::ProcessorFeature: return processorSupport();
                case ShadowStackEvidence::KernelInterface:
                    return features.has_value() ? CapabilityState::Supported : CapabilityState::Unsupported;
                case ShadowStackEvidence::KernelFeature: return kernelFeature();
                case ShadowStackEvidence::LibraryVersion: return librarySupport();
                case ShadowStackEvidence::LibraryMarked: return libraryMarked();
            }
            return CapabilityState::Unsupported; // uncovered(shadow-stack-evidence-no-case)
        });
        return std::make_unique<ObservedShadowStackStatus>(
            observations,
            (features.value_or(0) & ArchShadowStackEnabled) != 0 ? ShadowStackEnforcement::Enforced
                                                                 : ShadowStackEnforcement::Off);
    }
} // namespace

std::unique_ptr<IShadowStackStatus> makeSystemShadowStackStatus()
{
    return probe();
}

} // namespace isoline::platform
