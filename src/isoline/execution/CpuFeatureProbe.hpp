// SPDX-License-Identifier: Apache-2.0
#pragma once

// The CPU the code runs on (P5 Decision "CPU features come from the embedder"): the embedder names the
// features its compiled code may use, and a load checks them against the running CPU through an injected
// ICpuFeatureProbe, so that code needing a feature the CPU lacks is refused rather than met with SIGILL. The
// platform's half of HostCpuFeatureProbe is CMake-selected by the target architecture and operating system
// (cmake/IsolineCpuFeatureProbe.cmake): CPUID on x86-64 (CpuFeatureProbeX86_64.cpp, with CpuidGnu.cpp or
// CpuidMsvc.cpp by the compiler's frontend), what the operating system reports on arm64
// (CpuFeatureProbeArm64{Linux,FreeBSD,MacOS,Windows}.cpp, read by Arm64FeatureTable), and the empty set on an
// architecture without a compiler (CpuFeatureProbePortable.cpp).

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>

#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::execution
{

/// What the CPU code runs on provides: the DI seam for the running CPU.
class ICpuFeatureProbe
{
  public:
    virtual ~ICpuFeatureProbe() = default;

    /// The features of the CPU the calling thread runs on.
    [[nodiscard]] virtual compiler::machine::CpuFeatures features() const noexcept = 0;

  protected:
    ICpuFeatureProbe() = default;
    ICpuFeatureProbe(ICpuFeatureProbe const&) = default;
    ICpuFeatureProbe(ICpuFeatureProbe&&) = default;
    ICpuFeatureProbe& operator=(ICpuFeatureProbe const&) = default;
    ICpuFeatureProbe& operator=(ICpuFeatureProbe&&) = default;
};

/// The running CPU: CPUID on x86-64 (CpuidFeatureTable); what the operating system reports on arm64
/// (Arm64FeatureTable); the empty set on an architecture without a compiler. Stateless.
class HostCpuFeatureProbe final: public ICpuFeatureProbe
{
  public:
    [[nodiscard]] compiler::machine::CpuFeatures features() const noexcept override;
};

/// One of the four registers CPUID returns.
enum class CpuidRegister : uint8_t
{
    Eax,
    Ebx,
    Ecx,
    Edx,
};

/// Where CPUID reports one CPU feature: a bit of a register of a leaf and subleaf.
struct CpuidFeatureRow
{
    compiler::machine::CpuFeature feature; ///< The feature.
    uint32_t leaf;                         ///< CPUID's leaf (EAX), basic or extended (0x8000'0000 and up).
    uint32_t subleaf;                      ///< Its subleaf (ECX).
    CpuidRegister reg;                     ///< The register holding the bit.
    uint8_t bit;                           ///< The bit.
};

/// Every feature HostCpuFeatureProbe reports on x86-64, from the Intel SDM's CPUID tables (and AMD's for
/// LZCNT, its ABM bit). AVX and AVX2 are not among them: using them needs the operating system's support too
/// (OSXSAVE and XGETBV), which arrives with the first selection row that needs either (P5b, SIMD).
inline constexpr auto CpuidFeatureTable = std::to_array<CpuidFeatureRow>({
    { compiler::machine::CpuFeature::Sse41, 1, 0, CpuidRegister::Ecx, 19 },
    { compiler::machine::CpuFeature::Sse42, 1, 0, CpuidRegister::Ecx, 20 },
    { compiler::machine::CpuFeature::Popcnt, 1, 0, CpuidRegister::Ecx, 23 },
    { compiler::machine::CpuFeature::Lzcnt, 0x8000'0001, 0, CpuidRegister::Ecx, 5 },
    { compiler::machine::CpuFeature::Bmi1, 7, 0, CpuidRegister::Ebx, 3 },
    { compiler::machine::CpuFeature::Bmi2, 7, 0, CpuidRegister::Ebx, 8 },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 1 }, CpuidFeatureTable.size()))
            if (CpuidFeatureTable[index - 1].feature >= CpuidFeatureTable[index].feature)
                return false;
        return true;
    }(),
    "CpuidFeatureTable must hold at most one row per CpuFeature, in enumerator order");

/// What CPUID returns for one leaf and subleaf, by CpuidRegister.
using CpuidRegisters = std::array<uint32_t, 4>;

/// Runs CPUID on the calling thread's CPU, through the compiler's intrinsic; all zeros on an architecture
/// without CPUID, where no leaf exists.
/// @param leaf EAX.
/// @param subleaf ECX.
/// @return EAX, EBX, ECX, EDX.
[[nodiscard]] CpuidRegisters cpuid(uint32_t leaf, uint32_t subleaf) noexcept;

/// The features @p read reports by CpuidFeatureTable: each row's bit, of a leaf the CPU has (leaf 0's and
/// 0x8000'0000's EAX name the highest basic and extended leaf).
/// @param read CPUID, or a test's stand-in.
/// @return The features.
template <typename Read>
[[nodiscard]] compiler::machine::CpuFeatures cpuidFeaturesOf(Read const& read) noexcept
{
    constexpr auto ExtendedLeaves = uint32_t { 0x8000'0000 };
    auto const highestBasic = read(0, 0)[0];
    auto const highestExtended = read(ExtendedLeaves, 0)[0];
    auto features = compiler::machine::CpuFeatures {};
    for (auto const& row: CpuidFeatureTable)
    {
        auto const highest = row.leaf >= ExtendedLeaves ? highestExtended : highestBasic;
        if (row.leaf > highest)
            continue;
        auto const word = read(row.leaf, row.subleaf)[static_cast<std::size_t>(row.reg)];
        if (((word >> row.bit) & 1U) != 0)
            features = features.with(row.feature);
    }
    return features;
}

/// The hardware-capability words in which Linux's getauxval() and FreeBSD's elf_aux_info() report arm64's
/// features.
enum class HardwareCapabilityWord : uint8_t
{
    Hwcap,  ///< AT_HWCAP.
    Hwcap2, ///< AT_HWCAP2.
};

/// The last HardwareCapabilityWord.
inline constexpr auto LastHardwareCapabilityWord = HardwareCapabilityWord::Hwcap2;

/// How many HardwareCapabilityWord enumerators there are.
inline constexpr auto HardwareCapabilityWordCount =
    std::size_t { std::to_underlying(LastHardwareCapabilityWord) } + 1;

/// Where the operating systems report one arm64 CPU feature.
struct Arm64FeatureRow
{
    compiler::machine::CpuFeature feature; ///< The feature.
    HardwareCapabilityWord word;           ///< Linux's and FreeBSD's word that holds its bit.
    uint8_t bit;                           ///< Its bit in that word.
    char const* sysctlName;                ///< macOS's sysctl for it, which reads 1 where the CPU has it: a C
                                           ///< string, as sysctlbyname() takes it.
    /// Windows' IsProcessorFeaturePresent() feature for it (a PF_ARM_… number); none where Windows names
    /// none.
    std::optional<uint32_t> processorFeature = std::nullopt;
};

/// Every arm64 CpuFeature, from Linux's uapi asm/hwcap.h (whose bits FreeBSD's follow), Apple's
/// hw.optional.arm sysctls and Windows' PF_ARM_… processor features (winnt.h; IsProcessorFeaturePresent has
/// no CSSC flag).
inline constexpr auto Arm64FeatureTable = std::to_array<Arm64FeatureRow>({
    { .feature = compiler::machine::CpuFeature::Cssc,
      .word = HardwareCapabilityWord::Hwcap2,
      .bit = 34,
      .sysctlName = "hw.optional.arm.FEAT_CSSC" },
    // HWCAP_ATOMICS; PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE.
    { .feature = compiler::machine::CpuFeature::Lse,
      .word = HardwareCapabilityWord::Hwcap,
      .bit = 8,
      .sysctlName = "hw.optional.arm.FEAT_LSE",
      .processorFeature = 34 },
});

static_assert(
    [] {
        auto features = compiler::machine::CpuFeatures {};
        for (auto const index: std::views::iota(std::size_t { 0 }, Arm64FeatureTable.size()))
        {
            auto const& row = Arm64FeatureTable[index];
            if (index > 0 && Arm64FeatureTable[index - 1].feature >= row.feature)
                return false;
            if (row.bit >= 64 || row.sysctlName == nullptr || row.sysctlName[0] == '\0')
                return false;
            features = features.with(row.feature);
        }
        return features == compiler::machine::featuresOf(compiler::machine::Architecture::Arm64);
    }(),
    "Arm64FeatureTable must hold one row per arm64 CpuFeature, in enumerator order, each with a bit of a "
    "64-bit word and a sysctl name");

/// The features @p reports confirms, by Arm64FeatureTable.
/// @param reports Whether the operating system reports a row's feature: a callable of an Arm64FeatureRow.
/// @return The features.
template <typename Reports>
[[nodiscard]] compiler::machine::CpuFeatures arm64FeaturesOf(Reports const& reports) noexcept
{
    auto features = compiler::machine::CpuFeatures {};
    for (auto const& row: Arm64FeatureTable)
        if (reports(row))
            features = features.with(row.feature);
    return features;
}

/// The features an operating system reports by Arm64FeatureTable: a row's bit of its hardware-capability
/// word where the system has the words (Linux, FreeBSD), otherwise its sysctl (macOS), otherwise its
/// processor feature (Windows), otherwise none.
/// @param readWord A word's value, or nullopt: a callable of a HardwareCapabilityWord.
/// @param readFlag A sysctl's flag, or nullopt: a callable of its name.
/// @param readProcessorFeature A processor feature's presence, or nullopt: a callable of its number.
/// @return The features.
template <typename ReadWord, typename ReadFlag, typename ReadProcessorFeature>
[[nodiscard]] compiler::machine::CpuFeatures operatingSystemFeaturesOf(
    ReadWord const& readWord,
    ReadFlag const& readFlag,
    ReadProcessorFeature const& readProcessorFeature) noexcept
{
    return arm64FeaturesOf([&](Arm64FeatureRow const& row) noexcept {
        if (auto const word = readWord(row.word))
            return ((*word >> row.bit) & 1U) != 0;
        if (auto const flag = readFlag(row.sysctlName))
            return *flag;
        if (row.processorFeature)
            return readProcessorFeature(*row.processorFeature).value_or(false);
        return false;
    });
}

/// The running system's hardware-capability word @p word: getauxval() on arm64 Linux, elf_aux_info() on
/// arm64 FreeBSD (CMake-selected, CpuFeatureProbeArm64{Linux,FreeBSD}.cpp; HardwareCapabilitiesNone.cpp
/// elsewhere).
/// @return It; nullopt on a build whose system has no such words for it, or where the system refuses it.
[[nodiscard]] std::optional<uint64_t> readHardwareCapabilityWord(HardwareCapabilityWord word) noexcept;

/// The running system's integer sysctl @p name as a flag: sysctlbyname() on arm64 macOS
/// (CpuFeatureProbeArm64MacOS.cpp; SysctlNone.cpp elsewhere).
/// @param name The sysctl, such as hw.optional.arm.FEAT_LSE.
/// @return Whether it reads 1; nullopt on a build without sysctls for it, or for a name the kernel does not
/// know.
[[nodiscard]] std::optional<bool> readSysctlFlag(char const* name) noexcept;

/// Whether the running system reports processor feature @p feature: IsProcessorFeaturePresent() on arm64
/// Windows (CpuFeatureProbeArm64Windows.cpp; ProcessorFeaturesNone.cpp elsewhere).
/// @param feature A PF_ARM_… number, such as 34 (PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE).
/// @return Whether it is present; nullopt on a build without processor features.
[[nodiscard]] std::optional<bool> readProcessorFeature(uint32_t feature) noexcept;

} // namespace isoline::execution
