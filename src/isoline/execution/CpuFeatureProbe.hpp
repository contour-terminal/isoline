// SPDX-License-Identifier: Apache-2.0
#pragma once

// The CPU the code runs on (P5 Decision "CPU features come from the embedder"): the embedder names the
// features its compiled code may use, and a load checks them against the running CPU through an injected
// ICpuFeatureProbe, so that code needing a feature the CPU lacks is refused rather than met with SIGILL. The
// platform's half (UncappedHostCpuFeatureProbe) is CMake-selected by the target architecture and operating
// system (cmake/IsolineCpuFeatureProbe.cmake): CPUID on x86-64, with XGETBV's XCR0 for the register state the
// operating system saves (CpuFeatureProbeX86_64.cpp, with CpuidGnu.cpp or CpuidMsvc.cpp by the compiler's
// frontend), what the operating system reports on arm64
// (CpuFeatureProbeArm64{Linux,FreeBSD,MacOS,Windows}.cpp, read by Arm64FeatureTable), and the empty set on an
// architecture without a compiler (CpuFeatureProbePortable.cpp). HostCpuFeatureProbe, which every selection
// reads, is that within a test build's cap (CpuFeatureCap.hpp, HostCpuFeatureProbe.cpp).

#include <algorithm>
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

/// The running CPU as it reports itself: CPUID on x86-64, where the operating system saves each feature's
/// state (CpuidFeatureTable); what the operating system reports on arm64 (Arm64FeatureTable); the empty set
/// on an architecture without a compiler. Stateless. Nothing selects code by it: HostCpuFeatureProbe does,
/// which a test build caps (CpuFeatureCap.hpp); a test that checks the probe against the hardware reads this
/// one.
class UncappedHostCpuFeatureProbe final: public ICpuFeatureProbe
{
  public:
    [[nodiscard]] compiler::machine::CpuFeatures features() const noexcept override;
};

/// The running CPU, as the engine selects code by it: UncappedHostCpuFeatureProbe's features within the cap
/// in force (cpuFeatureCapInForce(), CpuFeatureCap.hpp), which only a test build has, read from the
/// environment once per process. Stateless itself.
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

/// The register state a feature's instructions need the operating system to save across a context switch,
/// which it reports in XCR0 (read by XGETBV, which exists where CPUID reports OSXSAVE). A CPU may implement
/// an instruction set whose registers the operating system does not save: using them would then corrupt
/// another thread's state, or fault.
enum class OsState : uint8_t
{
    None, ///< Nothing beyond the baseline's: the general and the SSE registers.
    Ymm,  ///< The SSE and AVX state, XCR0 bits 1 and 2: what every VEX-encoded vector instruction needs.
    /// Ymm and AVX-512's three (XCR0 bits 5 to 7): the opmask registers, the zmm registers' upper halves, and
    /// zmm16 to zmm31.
    Zmm,
};

/// The last OsState enumerator.
inline constexpr auto LastOsState = OsState::Zmm;

/// The XCR0 bits one OsState needs.
struct OsStateRow
{
    OsState state;     ///< The state; equal to the row's index.
    uint64_t xcr0Mask; ///< The bits of XCR0 that must all be set.
};

/// Every OsState's XCR0 bits, in enumerator order (Intel SDM vol. 1, 13.3).
inline constexpr auto OsStateTable = std::to_array<OsStateRow>({
    { .state = OsState::None, .xcr0Mask = 0 },
    { .state = OsState::Ymm, .xcr0Mask = 0b0000'0110 },
    { .state = OsState::Zmm, .xcr0Mask = 0b1110'0110 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: OsStateTable)
            if (std::to_underlying(row.state) != index++)
                return false;
        return index == std::to_underlying(LastOsState) + std::size_t { 1 };
    }(),
    "OsStateTable must hold one row per OsState, at the index of its enumerator");

/// Where CPUID reports one CPU feature: a bit of a register of a leaf and subleaf, the register state the
/// operating system must save for it to be usable, and the features it is usable only beside.
struct CpuidFeatureRow
{
    compiler::machine::CpuFeature feature; ///< The feature.
    uint32_t leaf;                         ///< CPUID's leaf (EAX), basic or extended (0x8000'0000 and up).
    uint32_t subleaf;                      ///< Its subleaf (ECX).
    CpuidRegister reg;                     ///< The register holding the bit.
    uint8_t bit;                           ///< The bit.
    OsState state;                         ///< What the operating system must save (D10: AVX, AVX2 and FMA
                                           ///< only where XCR0 shows the YMM state enabled; AVX-512 only
                                           ///< where it shows the zmm state too).
    /// The features it is reported only beside: AVX2's and FMA's VEX encodings are AVX's, which a hypervisor
    /// may mask while leaving their own bits set. Each is a feature that needs none itself, so that one pass
    /// over the probed set closes it.
    compiler::machine::CpuFeatures prerequisites {};
};

/// The prerequisites of AVX2 and FMA: AVX, whose VEX encoding theirs is.
inline constexpr auto BesideAvx = compiler::machine::CpuFeatures {}.with(compiler::machine::CpuFeature::Avx);

/// The prerequisites of every AVX-512 extension: AVX-512 Foundation, whose EVEX encoding theirs is (P5b D25).
inline constexpr auto BesideAvx512F =
    compiler::machine::CpuFeatures {}.with(compiler::machine::CpuFeature::Avx512F);

/// Every feature HostCpuFeatureProbe reports on x86-64, from the Intel SDM's CPUID tables (Vol. 2A, CPUID;
/// and AMD's for LZCNT, its ABM bit): one row per x86-64 CpuFeature. A feature with registers beyond SSE's
/// is reported only where the operating system also saves them (Intel SDM Vol. 1, 13.3 and 15.2: OSXSAVE,
/// then XGETBV): a CPU that has AVX-512 under a system that does not save zmm state cannot use it. A subleaf
/// past leaf 7's highest reads as zeros (Intel SDM, CPUID leaf 07H), so AVX-VNNI's row needs no guard of its
/// own.
inline constexpr auto CpuidFeatureTable = std::to_array<CpuidFeatureRow>({
    { compiler::machine::CpuFeature::Sse41, 1, 0, CpuidRegister::Ecx, 19, OsState::None, {} },
    { compiler::machine::CpuFeature::Sse42, 1, 0, CpuidRegister::Ecx, 20, OsState::None, {} },
    { compiler::machine::CpuFeature::Popcnt, 1, 0, CpuidRegister::Ecx, 23, OsState::None, {} },
    { compiler::machine::CpuFeature::Lzcnt, 0x8000'0001, 0, CpuidRegister::Ecx, 5, OsState::None, {} },
    { compiler::machine::CpuFeature::Bmi1, 7, 0, CpuidRegister::Ebx, 3, OsState::None, {} },
    { compiler::machine::CpuFeature::Bmi2, 7, 0, CpuidRegister::Ebx, 8, OsState::None, {} },
    { compiler::machine::CpuFeature::Avx, 1, 0, CpuidRegister::Ecx, 28, OsState::Ymm, {} },
    { compiler::machine::CpuFeature::Avx2, 7, 0, CpuidRegister::Ebx, 5, OsState::Ymm, BesideAvx },
    { compiler::machine::CpuFeature::Avx512F, 7, 0, CpuidRegister::Ebx, 16, OsState::Zmm, {} },
    { compiler::machine::CpuFeature::Avx512Bw, 7, 0, CpuidRegister::Ebx, 30, OsState::Zmm, BesideAvx512F },
    { compiler::machine::CpuFeature::Avx512Vl, 7, 0, CpuidRegister::Ebx, 31, OsState::Zmm, BesideAvx512F },
    { compiler::machine::CpuFeature::AvxVnni, 7, 1, CpuidRegister::Eax, 4, OsState::Ymm, {} },
    { compiler::machine::CpuFeature::Ssse3, 1, 0, CpuidRegister::Ecx, 9, OsState::None, {} },
    { compiler::machine::CpuFeature::Fma, 1, 0, CpuidRegister::Ecx, 12, OsState::Ymm, BesideAvx },
    { compiler::machine::CpuFeature::Avx512Dq, 7, 0, CpuidRegister::Ebx, 17, OsState::Zmm, BesideAvx512F },
    { compiler::machine::CpuFeature::Avx512Vbmi, 7, 0, CpuidRegister::Ecx, 1, OsState::Zmm, BesideAvx512F },
    { compiler::machine::CpuFeature::Avx512Bitalg,
      7,
      0,
      CpuidRegister::Ecx,
      12,
      OsState::Zmm,
      BesideAvx512F },
    { compiler::machine::CpuFeature::Avx512Vnni, 7, 0, CpuidRegister::Ecx, 11, OsState::Zmm, BesideAvx512F },
    { compiler::machine::CpuFeature::Gfni, 7, 0, CpuidRegister::Ecx, 8, OsState::None, {} },
});

static_assert(
    [] {
        auto features = compiler::machine::CpuFeatures {};
        for (auto const index: std::views::iota(std::size_t { 0 }, CpuidFeatureTable.size()))
        {
            if (index > 0 && CpuidFeatureTable[index - 1].feature >= CpuidFeatureTable[index].feature)
                return false;
            features = features.with(CpuidFeatureTable[index].feature);
        }
        // A prerequisite needs none itself: one pass of cpuidFeaturesOf() closes the probed set.
        for (auto const& row: CpuidFeatureTable)
            for (auto const& prerequisite: CpuidFeatureTable)
                if (row.prerequisites.contains(prerequisite.feature)
                    && prerequisite.prerequisites != compiler::machine::CpuFeatures {})
                    return false;
        // A row's prerequisites are what its feature implies (CpuFeatureImplicationTable), so that a probed
        // set is one the compiler takes (compiler::checkConsistent()).
        for (auto const& row: CpuidFeatureTable)
            if (row.prerequisites != compiler::machine::impliedBy(row.feature))
                return false;
        return features == compiler::machine::featuresOf(compiler::machine::Architecture::X64);
    }(),
    "CpuidFeatureTable must hold one row per x86-64 CpuFeature, in enumerator order, each prerequisite one "
    "that needs none and the feature's implications");

/// Where CPUID reports that the operating system enabled XGETBV (and XSAVE): leaf 1, ECX bit 27, OSXSAVE.
/// XGETBV is an invalid opcode without it, so XCR0 is read only where it is set.
inline constexpr auto OsxsaveBit = uint8_t { 27 };

/// What CPUID returns for one leaf and subleaf, by CpuidRegister.
using CpuidRegisters = std::array<uint32_t, 4>;

/// Runs CPUID on the calling thread's CPU, through the compiler's intrinsic; all zeros on an architecture
/// without CPUID, where no leaf exists.
/// @param leaf EAX.
/// @param subleaf ECX.
/// @return EAX, EBX, ECX, EDX.
[[nodiscard]] CpuidRegisters cpuid(uint32_t leaf, uint32_t subleaf) noexcept;

/// Runs XGETBV with ECX 0 on the calling thread's CPU: the state components (XCR0) the operating system
/// saves. Precondition: CPUID.1:ECX.OSXSAVE is set (XGETBV faults otherwise); zero on an architecture
/// without it.
/// @return XCR0.
[[nodiscard]] uint64_t readXcr0() noexcept;

/// The features @p read reports by CpuidFeatureTable: each row's bit, of a leaf the CPU has (leaf 0's and
/// 0x8000'0000's EAX name the highest basic and extended leaf), where the operating system saves the
/// row's register state (XCR0, read through @p readXcr0 only where CPUID reports OSXSAVE, holds its
/// OsStateTable bits) and every one of its prerequisites is reported too.
/// @param read CPUID, or a test's stand-in.
/// @param readXcr0 XGETBV of XCR0, or a test's stand-in; called at most once, and never without OSXSAVE.
/// @return The features.
template <typename Read, typename ReadXcr0>
[[nodiscard]] compiler::machine::CpuFeatures cpuidFeaturesOf(Read const& read,
                                                             ReadXcr0 const& readXcr0) noexcept
{
    constexpr auto ExtendedLeaves = uint32_t { 0x8000'0000 };
    auto const highestBasic = read(0, 0)[0];
    auto const highestExtended = read(ExtendedLeaves, 0)[0];
    auto const osxsave =
        highestBasic >= 1 && ((read(1, 0)[std::to_underlying(CpuidRegister::Ecx)] >> OsxsaveBit) & 1U) != 0;
    auto const xcr0 = osxsave ? uint64_t { readXcr0() } : uint64_t { 0 };
    auto features = compiler::machine::CpuFeatures {};
    for (auto const& row: CpuidFeatureTable)
    {
        auto const highest = row.leaf >= ExtendedLeaves ? highestExtended : highestBasic;
        if (row.leaf > highest)
            continue;
        auto const mask = OsStateTable[std::to_underlying(row.state)].xcr0Mask;
        if ((xcr0 & mask) != mask)
            continue;
        auto const word = read(row.leaf, row.subleaf)[static_cast<std::size_t>(row.reg)];
        if (((word >> row.bit) & 1U) != 0)
            features = features.with(row.feature);
    }
    auto withoutPrerequisites = compiler::machine::CpuFeatures {};
    for (auto const& row: CpuidFeatureTable)
        if (!features.containsAll(row.prerequisites))
            withoutPrerequisites = withoutPrerequisites.with(row.feature);
    return features.without(withoutPrerequisites);
}

/// The vendor CPUID's leaf 0 names (EBX, EDX, ECX spell "GenuineIntel", "AuthenticAMD"), as far as a rule of
/// ZmmFrequencyTable needs it.
enum class CpuVendor : uint8_t
{
    Other, ///< Any vendor no row names, and an architecture without CPUID.
    Intel, ///< GenuineIntel.
    Amd,   ///< AuthenticAMD.
};

/// One vendor's leaf-0 signature.
struct CpuVendorRow
{
    CpuVendor vendor;              ///< The vendor.
    std::array<uint32_t, 3> words; ///< EBX, ECX and EDX of leaf 0, in CPUID's register order (the name's
                                   ///< twelve bytes are EBX's, EDX's, then ECX's).
};

/// Every vendor a rule names, by its twelve-byte name in little-endian words.
inline constexpr auto CpuVendorTable = std::to_array<CpuVendorRow>({
    { CpuVendor::Intel, { 0x756e'6547, 0x6c65'746e, 0x4965'6e69 } }, // "Genu" "ntel" "ineI"
    { CpuVendor::Amd, { 0x6874'7541, 0x444d'4163, 0x6974'6e65 } },   // "Auth" "cAMD" "enti"
});

/// The vendor @p read names by CpuVendorTable.
/// @param read CPUID, or a test's stand-in.
/// @return The vendor; Other where no row matches.
template <typename Read>
[[nodiscard]] CpuVendor cpuidVendorOf(Read const& read) noexcept
{
    auto const leaf0 = read(0, 0);
    for (auto const& row: CpuVendorTable)
        if (std::ranges::equal(leaf0 | std::views::drop(1), row.words))
            return row.vendor;
    return CpuVendor::Other;
}

/// What 512-bit vector instructions cost a core's clock.
enum class ZmmFrequency : uint8_t
{
    Kept,    ///< The clock holds: a 512-bit loop beats two 256-bit ones (AMD Zen 4 and 5; Intel Sapphire
             ///< Rapids).
    Lowered, ///< The core drops to a lower frequency licence while zmm registers are in use (Intel Skylake-SP
             ///< to Ice Lake), which a copy pays for in the code around it: prefer 256-bit EVEX.
};

/// One vendor's rule: its cores lower the clock under zmm unless the CPU has @c keptWith.
struct ZmmFrequencyRow
{
    CpuVendor vendor;                       ///< The vendor.
    compiler::machine::CpuFeature keptWith; ///< The feature that marks a core whose clock holds.
};

/// The rule glibc applies to choose between its zmm and its 256-bit EVEX string functions
/// (sysdeps/x86/cpu-features.c, init_cpu_features(): Prefer_No_AVX512 on Intel unless the CPU has AVX-VNNI,
/// "processors with AVX512 and AVX-VNNI won't lower CPU frequency when ZMM load and store instructions are
/// used"): Intel's AVX-512 cores before Sapphire Rapids, which is the first with AVX-VNNI, pay a frequency
/// licence for zmm. AMD has no row: Zen 4 and Zen 5 run zmm at full clock (Zen 4 splits it into two 256-bit
/// halves, Zen 5 runs it natively).
inline constexpr auto ZmmFrequencyTable = std::to_array<ZmmFrequencyRow>({
    { CpuVendor::Intel, compiler::machine::CpuFeature::AvxVnni },
});

/// What zmm costs a CPU of @p vendor with @p features, by ZmmFrequencyTable.
/// @param vendor The CPU's vendor.
/// @param features Its features.
/// @return Lowered where a row of the vendor names a feature the CPU lacks, else Kept.
[[nodiscard]] constexpr ZmmFrequency zmmFrequencyOf(CpuVendor vendor,
                                                    compiler::machine::CpuFeatures features) noexcept
{
    for (auto const& row: ZmmFrequencyTable)
        if (row.vendor == vendor && !features.contains(row.keptWith))
            return ZmmFrequency::Lowered;
    return ZmmFrequency::Kept;
}

/// The running CPU's vendor (cpuidVendorOf() of cpuid()): Other on an architecture without CPUID.
/// @return The vendor.
[[nodiscard]] inline CpuVendor hostCpuVendor() noexcept
{
    return cpuidVendorOf([](uint32_t leaf, uint32_t subleaf) noexcept { return cpuid(leaf, subleaf); });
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
