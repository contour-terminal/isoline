// SPDX-License-Identifier: Apache-2.0
// The shadow-stack probe's readers, on every platform so that their tests run everywhere: an ELF object's
// GNU property note (the System V gABI's note layout, and the x86-64 and AArch64 psABIs' property sections),
// /proc/cpuinfo's flags line, and Linux arm64's readings.
#include <isoline/platform/ShadowStackStatus.hpp>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>

#include <isoline/platform/HardwareCapabilities.hpp>

namespace isoline::platform
{

namespace
{
    /// The note type of a GNU property note (NT_GNU_PROPERTY_TYPE_0).
    constexpr auto NoteGnuPropertyType = uint32_t { 5 };

    /// The owner name of a GNU note, its terminating NUL included.
    constexpr auto GnuOwner = std::string_view { "GNU\0", 4 };

    /// A property's alignment in a 64-bit object's property note.
    constexpr auto PropertyAlignment = std::size_t { 8 };

    /// The 32-bit word at @p offset of @p bytes, in the host's byte order (a loaded object's own); none past
    /// the end.
    [[nodiscard]] std::optional<uint32_t> wordAt(std::span<std::byte const> bytes,
                                                 std::size_t offset) noexcept
    {
        if (offset > bytes.size() || bytes.size() - offset < sizeof(uint32_t))
            return std::nullopt;
        auto word = uint32_t { 0 };
        std::memcpy(&word, bytes.data() + offset, sizeof(word));
        return word;
    }

    /// @p bytes rounded up to a multiple of @p alignment (a power of two).
    [[nodiscard]] constexpr std::size_t alignedUp(std::size_t bytes, std::size_t alignment) noexcept
    {
        return (bytes + alignment - 1) & ~(alignment - 1);
    }

    /// @p property's bits among the properties @p descriptor holds; none if it lacks it.
    [[nodiscard]] std::optional<uint32_t> featuresOfProperties(std::span<std::byte const> descriptor,
                                                               GnuFeatureProperty property) noexcept
    {
        auto offset = std::size_t { 0 };
        while (offset < descriptor.size())
        {
            auto const type = wordAt(descriptor, offset);
            auto const size = wordAt(descriptor, offset + 4);
            if (!type || !size || descriptor.size() - offset - 8 < *size)
                return std::nullopt;
            if (*type == std::to_underlying(property))
                return *size == sizeof(uint32_t) ? wordAt(descriptor, offset + 8) : std::nullopt;
            offset += 8 + alignedUp(*size, PropertyAlignment);
        }
        return std::nullopt;
    }
} // namespace

uint32_t featuresOfNotes(std::span<std::byte const> notes,
                         std::size_t alignment,
                         GnuFeatureProperty property) noexcept
{
    if (alignment != 4 && alignment != 8)
        return 0;
    auto offset = std::size_t { 0 };
    while (offset < notes.size())
    {
        auto const nameSize = wordAt(notes, offset);
        auto const descriptorSize = wordAt(notes, offset + 4);
        auto const type = wordAt(notes, offset + 8);
        if (!nameSize || !descriptorSize || !type)
            return 0;
        auto const name = offset + 12;
        auto const descriptor = alignedUp(name + *nameSize, alignment);
        if (descriptor > notes.size() || notes.size() - descriptor < *descriptorSize)
            return 0;
        auto const owner = notes.subspan(name, *nameSize);
        if (*type == NoteGnuPropertyType && owner.size() == GnuOwner.size()
            && std::memcmp(owner.data(), GnuOwner.data(), GnuOwner.size()) == 0)
            return featuresOfProperties(notes.subspan(descriptor, *descriptorSize), property).value_or(0);
        offset = alignedUp(descriptor + *descriptorSize, alignment);
    }
    return 0;
}

std::optional<std::pair<int, int>> glibcVersionOf(std::string_view version) noexcept
{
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

bool isCLibraryObject(std::string_view path) noexcept
{
    constexpr auto Soname = std::string_view { "libc.so." };
    auto const slash = path.rfind('/');
    auto const name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    return name.starts_with(Soname) && name.size() > Soname.size();
}

bool cpuInfoListsFlag(std::string_view cpuInfo, std::string_view flag) noexcept
{
    for (auto const lineRange: std::views::split(cpuInfo, '\n'))
    {
        auto const line = std::string_view { lineRange.begin(), lineRange.end() };
        auto const colon = line.find(':');
        if (colon == std::string_view::npos)
            continue;
        auto key = line.substr(0, colon);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            key.remove_suffix(1);
        if (key != "flags")
            continue;
        for (auto const wordRange: std::views::split(line.substr(colon + 1), ' '))
            if (std::string_view { wordRange.begin(), wordRange.end() } == flag)
                return true;
        return false;
    }
    return false;
}

ObservedShadowStackStatus gcsStatusOf(GcsReadings const& readings) noexcept
{
    auto const supportedIf = [](bool isMet) {
        return isMet ? CapabilityState::Supported : CapabilityState::Unsupported;
    };
    auto const advertised = (readings.hardwareCapabilities & LinuxArm64HardwareCapabilityGcs) != 0;
    auto const observations = observeEach([&](ShadowStackEvidence evidence) {
        switch (evidence)
        {
            case ShadowStackEvidence::ProcessorFeature: return supportedIf(advertised);
            case ShadowStackEvidence::KernelInterface: return supportedIf(readings.kernelStatus.has_value());
            case ShadowStackEvidence::KernelFeature: return supportedIf(advertised);
            case ShadowStackEvidence::LibraryVersion:
                return supportedIf(readings.libraryVersion.has_value()
                                   && *readings.libraryVersion >= FirstGcsLibrary);
            case ShadowStackEvidence::LibraryMarked: break;
        }
        // LibraryMarked's answer, the switch's last case folded into its tail.
        return supportedIf((readings.libraryFeatures & GnuPropertyAarch64FeatureGcs) != 0);
    });
    return ObservedShadowStackStatus { observations,
                                       (readings.kernelStatus.value_or(0) & LinuxShadowStackEnable) != 0
                                           ? ShadowStackEnforcement::Enforced
                                           : ShadowStackEnforcement::Off };
}

} // namespace isoline::platform
