// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string_view>
#include <utility>

#include <isoline/platform/Platform.hpp>

namespace isoline::compiler::machine
{

/// An instruction set the compiler can describe. A row of the target table (P5 Task 16) exists for
/// each architecture that has a backend; describing one does not imply that it has.
enum class Architecture : uint8_t
{
    /// x86-64 (AMD64, Intel 64). Spelled X64, as Windows does: the naming rule's CamelCase has no
    /// room for x86_64's underscore.
    X64,
    Arm64, ///< AArch64 (ARMv8-A and later); its backend is P6's.
};

/// The last Architecture enumerator.
inline constexpr auto LastArchitecture = Architecture::Arm64;

/// How many Architecture enumerators there are: the rows of a table indexed by one.
inline constexpr auto ArchitectureCount = static_cast<std::size_t>(LastArchitecture) + 1;

/// One architecture as the platform layer names it (platform::PlatformTable's rows, and the runtime's
/// per-architecture rows such as runtime::StoreFaultAtomicityTable).
struct ArchitectureRow
{
    Architecture architecture;       ///< The compiler's architecture; equal to the row's index.
    platform::Architecture platform; ///< The platform layer's.
};

/// Every Architecture, at its enumerator's index.
inline constexpr auto ArchitectureTable = std::to_array<ArchitectureRow>({
    { .architecture = Architecture::X64, .platform = platform::Architecture::X64 },
    { .architecture = Architecture::Arm64, .platform = platform::Architecture::Arm64 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ArchitectureTable)
            if (std::to_underlying(row.architecture) != index++)
                return false;
        return index == ArchitectureCount;
    }(),
    "ArchitectureTable holds one row per Architecture, at its enumerator's index");

/// A set of architectures: one bit per Architecture.
class ArchitectureSet
{
  public:
    /// The empty set.
    constexpr ArchitectureSet() noexcept = default;

    /// Every Architecture.
    /// @return The set.
    [[nodiscard]] static constexpr ArchitectureSet every() noexcept
    {
        auto all = ArchitectureSet {};
        for (auto const& row: ArchitectureTable)
            all = all.with(row.architecture);
        return all;
    }

    /// This set and @p architecture.
    /// @param architecture The architecture to add.
    /// @return The new set.
    [[nodiscard]] constexpr ArchitectureSet with(Architecture architecture) const noexcept
    {
        return ArchitectureSet { static_cast<uint8_t>(_bits | bitOf(architecture)) };
    }

    /// Whether @p architecture is in the set.
    /// @param architecture The architecture.
    /// @return Whether it is.
    [[nodiscard]] constexpr bool contains(Architecture architecture) const noexcept
    {
        return (_bits & bitOf(architecture)) != 0;
    }

    /// Whether the set holds no architecture.
    [[nodiscard]] constexpr bool empty() const noexcept { return _bits == 0; }

    /// Whether both sets hold the same architectures.
    [[nodiscard]] constexpr bool operator==(ArchitectureSet const&) const noexcept = default;

  private:
    static_assert(ArchitectureCount <= 8, "ArchitectureSet stores one bit per Architecture in a uint8_t");

    constexpr explicit ArchitectureSet(uint8_t bits) noexcept: _bits { bits } {}

    [[nodiscard]] static constexpr uint8_t bitOf(Architecture architecture) noexcept
    {
        return static_cast<uint8_t>(1U << std::to_underlying(architecture));
    }

    uint8_t _bits = 0;
};

/// The platform layer's name of @p architecture.
/// @param architecture The architecture.
/// @return Its ArchitectureTable row's platform::Architecture.
[[nodiscard]] constexpr platform::Architecture platformArchitectureOf(Architecture architecture) noexcept
{
    return ArchitectureTable[std::to_underlying(architecture)].platform;
}

/// The operating-system ABI generated code runs under: which calling convention the host uses, and
/// which platform rules (hardening, unwinding) apply. On x86-64, Apple uses the SystemV convention but
/// is a row of its own, so that the platform tables and an artifact's key can tell macOS apart.
enum class OperatingSystemAbi : uint8_t
{
    SystemV, ///< Linux, the BSDs and other System V platforms.
    Windows, ///< Windows (the Microsoft x64 or arm64 convention).
    Apple,   ///< macOS and the other Apple platforms.
};

/// The last OperatingSystemAbi enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastOperatingSystemAbi = OperatingSystemAbi::Apple;

/// An optional instruction-set extension generated code may use, given by the embedder (never probed
/// by the compiler itself). In the order they were added: an enumerator's value is its bit in an artifact's
/// key (CpuFeatures), so a new feature is appended, whichever architecture it extends.
enum class CpuFeature : uint8_t
{
    Sse41,    ///< SSE4.1: roundss/roundsd, pinsr/pextr, pmulld.
    Sse42,    ///< SSE4.2.
    Popcnt,   ///< POPCNT.
    Lzcnt,    ///< LZCNT (ABM).
    Bmi1,     ///< BMI1: TZCNT, ANDN.
    Bmi2,     ///< BMI2: SHLX, SHRX, SARX.
    Avx,      ///< AVX (VEX encodings).
    Avx2,     ///< AVX2.
    Cssc,     ///< arm64 FEAT_CSSC: the general-register cnt and ctz.
    Lse,      ///< arm64 FEAT_LSE: the atomic read-modify-write, swap and compare-and-swap instructions.
    Avx512F,  ///< AVX-512 Foundation: the EVEX encodings, the zmm registers and the opmask registers.
    Avx512Bw, ///< AVX-512 BW: byte and word elements, so byte-granular masks (vmovdqu8, kmovq).
    Avx512Vl, ///< AVX-512 VL: the EVEX encodings at 128 and 256 bits, masks on xmm and ymm included.
    AvxVnni,  ///< AVX-VNNI: VEX-encoded VNNI ({vex} vpdpwssd, P5b D23); on Intel, also the mark of a core
              ///< that keeps its clock under zmm.
    Ssse3,    ///< SSSE3: pshufb, pabs, palignr, pmaddubsw, pmulhrsw (P5b, D10).
    Fma, ///< FMA3: vfmadd and vfnmadd, rounded once; VEX-encoded, so it needs the YMM state AVX does (D10).
    Avx512Dq,     ///< AVX-512 DQ: vpmullq, vrangeps and vrangepd, EVEX's vandps family (P5b D25).
    Avx512Vbmi,   ///< AVX-512 VBMI: vpermi2b, the two-source byte permute (P5b D25).
    Avx512Bitalg, ///< AVX-512 BITALG: vpopcntb and vpopcntw (P5b D25).
    Avx512Vnni,   ///< AVX-512 VNNI: EVEX-encoded vpdpbusd and vpdpwssd (P5b D25).
    Gfni, ///< GFNI: gf2p8affineqb, the byte shifts as one affine transform (P5b D29). Its legacy form needs
          ///< SSE only; a row that wants its VEX or EVEX form requires AVX or AVX-512 VL beside it.
};

/// The last CpuFeature enumerator.
inline constexpr auto LastCpuFeature = CpuFeature::Gfni;

/// How many CpuFeature enumerators there are.
inline constexpr auto CpuFeatureCount = static_cast<std::size_t>(LastCpuFeature) + 1;

/// A set of CPU features: one bit per CpuFeature.
class CpuFeatures
{
  public:
    /// The empty set: the architecture's baseline only.
    constexpr CpuFeatures() noexcept = default;

    /// This set and @p feature.
    /// @param feature The feature to add.
    /// @return The new set.
    [[nodiscard]] constexpr CpuFeatures with(CpuFeature feature) const noexcept
    {
        return CpuFeatures { _bits | bitOf(feature) };
    }

    /// This set and every feature of @p other.
    /// @param other The features to add.
    /// @return The union.
    [[nodiscard]] constexpr CpuFeatures with(CpuFeatures other) const noexcept
    {
        return CpuFeatures { _bits | other._bits };
    }

    /// Whether @p feature is in the set.
    /// @param feature The feature.
    /// @return Whether it is.
    [[nodiscard]] constexpr bool contains(CpuFeature feature) const noexcept
    {
        return (_bits & bitOf(feature)) != 0;
    }

    /// Whether every feature of @p other is in the set: whether code that needs @p other runs on a CPU
    /// of this set.
    /// @param other The features needed.
    /// @return Whether all of them are here.
    [[nodiscard]] constexpr bool containsAll(CpuFeatures other) const noexcept
    {
        return (_bits & other._bits) == other._bits;
    }

    /// The features of this set that @p other lacks: what code needing this set misses on a CPU of @p other.
    /// @param other The features there are.
    /// @return This set without every feature of @p other.
    [[nodiscard]] constexpr CpuFeatures without(CpuFeatures other) const noexcept
    {
        return CpuFeatures { _bits & ~other._bits };
    }

    /// Whether both sets hold the same features.
    [[nodiscard]] constexpr bool operator==(CpuFeatures const&) const noexcept = default;

  private:
    static_assert(CpuFeatureCount <= 32, "CpuFeatures stores one bit per CpuFeature in a uint32_t");

    constexpr explicit CpuFeatures(uint32_t bits) noexcept: _bits { bits } {}

    [[nodiscard]] static constexpr uint32_t bitOf(CpuFeature feature) noexcept
    {
        return uint32_t { 1 } << static_cast<uint32_t>(feature);
    }

    uint32_t _bits = 0;
};

/// Whether generated code depends on a CPU feature (isoline#108).
enum class LoweringUse : uint8_t
{
    Unread, ///< No selection row requires it: the code is the same with it or without it. The runtime may
            ///< still read it (the shared bulk kernels' tier), from its own probe.
    Read,   ///< A selection row requires it (a Requires set of a target's Selection.def, or of x86-64's
            ///< ShufflePatternTable, which its i8x16.shuffle row selects by).
};

/// Which architecture a CPU feature extends, and whether generated code depends on it.
struct CpuFeatureRow
{
    CpuFeature feature;        ///< The feature; equal to the row's index.
    Architecture architecture; ///< The instruction set it extends.
    std::string_view name;     ///< Its name, as a message names it (the CPU vendors' own).
    LoweringUse use;           ///< Whether a lowering reads it: what an artifact's identity keys on.
};

/// Every CpuFeature's row, in enumerator order.
inline constexpr auto CpuFeatureTable = std::to_array<CpuFeatureRow>({
    { .feature = CpuFeature::Sse41,
      .architecture = Architecture::X64,
      .name = "SSE4.1",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Sse42,
      .architecture = Architecture::X64,
      .name = "SSE4.2",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Popcnt,
      .architecture = Architecture::X64,
      .name = "POPCNT",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Lzcnt,
      .architecture = Architecture::X64,
      .name = "LZCNT",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Bmi1,
      .architecture = Architecture::X64,
      .name = "BMI1",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Bmi2,
      .architecture = Architecture::X64,
      .name = "BMI2",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx,
      .architecture = Architecture::X64,
      .name = "AVX",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx2,
      .architecture = Architecture::X64,
      .name = "AVX2",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Cssc,
      .architecture = Architecture::Arm64,
      .name = "CSSC",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Lse,
      .architecture = Architecture::Arm64,
      .name = "LSE",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx512F,
      .architecture = Architecture::X64,
      .name = "AVX512F",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx512Bw,
      .architecture = Architecture::X64,
      .name = "AVX512BW",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx512Vl,
      .architecture = Architecture::X64,
      .name = "AVX512VL",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::AvxVnni,
      .architecture = Architecture::X64,
      .name = "AVX-VNNI",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Ssse3,
      .architecture = Architecture::X64,
      .name = "SSSE3",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Fma,
      .architecture = Architecture::X64,
      .name = "FMA",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx512Dq,
      .architecture = Architecture::X64,
      .name = "AVX512DQ",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx512Vbmi,
      .architecture = Architecture::X64,
      .name = "AVX512VBMI",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx512Bitalg,
      .architecture = Architecture::X64,
      .name = "AVX512BITALG",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Avx512Vnni,
      .architecture = Architecture::X64,
      .name = "AVX512VNNI",
      .use = LoweringUse::Read },
    { .feature = CpuFeature::Gfni,
      .architecture = Architecture::X64,
      .name = "GFNI",
      .use = LoweringUse::Read },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: CpuFeatureTable)
            if (static_cast<std::size_t>(row.feature) != index++)
                return false;
        return index == CpuFeatureCount;
    }(),
    "CpuFeatureTable must hold one row per CpuFeature, at the index of its enumerator");

/// What one CPU feature is usable only beside: the features every CPU that has it has too, and that its
/// encodings rely on (P5b D25). An injected set that holds a feature without them is no CPU's, and a tier
/// masked to it could select a row it cannot run, so the compiler refuses it (checkConsistent()).
struct CpuFeatureImplication
{
    CpuFeature feature;     ///< The feature.
    CpuFeatures implies {}; ///< What it is usable only beside.
};

/// Every feature that implies another, in enumerator order: AVX2 and FMA are VEX encodings, AVX's; every
/// AVX-512 extension is an extension of AVX-512 Foundation's EVEX encodings. The probe reports each only
/// beside what it implies (execution::CpuidFeatureTable's prerequisites), so a probed set is consistent. GFNI
/// implies nothing: its legacy encoding is SSE's, and a row that wants its VEX or EVEX form requires AVX or
/// AVX-512 VL in its own Requires set (D29).
inline constexpr auto CpuFeatureImplicationTable = [] {
    using enum CpuFeature;
    constexpr auto BesideAvx = CpuFeatures {}.with(Avx);
    constexpr auto BesideAvx512F = CpuFeatures {}.with(Avx512F);
    // Positional rows: MSVC refuses designated initializers in a braced list within a lambda.
    return std::to_array<CpuFeatureImplication>({
        { Avx2, BesideAvx },
        { Avx512Bw, BesideAvx512F },
        { Avx512Vl, BesideAvx512F },
        { Fma, BesideAvx },
        { Avx512Dq, BesideAvx512F },
        { Avx512Vbmi, BesideAvx512F },
        { Avx512Bitalg, BesideAvx512F },
        { Avx512Vnni, BesideAvx512F },
    });
}();

/// What @p feature is usable only beside: its CpuFeatureImplicationTable row's, none without one.
/// @param feature The feature.
/// @return The features it implies.
[[nodiscard]] constexpr CpuFeatures impliedBy(CpuFeature feature) noexcept
{
    for (auto const& row: CpuFeatureImplicationTable)
        if (row.feature == feature)
            return row.implies;
    return {};
}

/// The features @p features lacks of what its own features imply: none for a set some CPU has.
/// @param features The features.
/// @return Every feature implied by one of them and missing from them.
[[nodiscard]] constexpr CpuFeatures missingImplications(CpuFeatures features) noexcept
{
    auto missing = CpuFeatures {};
    for (auto const& row: CpuFeatureImplicationTable)
        if (features.contains(row.feature))
            missing = missing.with(row.implies.without(features));
    return missing;
}

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, CpuFeatureImplicationTable.size()))
        {
            auto const& row = CpuFeatureImplicationTable[index];
            // In enumerator order, each feature once; never itself, and never across architectures.
            if ((index > 0 && CpuFeatureImplicationTable[index - 1].feature >= row.feature)
                || row.implies.contains(row.feature) || row.implies == CpuFeatures {})
                return false;
            for (auto const& other: CpuFeatureTable)
                if (row.implies.contains(other.feature)
                    && other.architecture != CpuFeatureTable[std::to_underlying(row.feature)].architecture)
                    return false;
        }
        return true;
    }(),
    "CpuFeatureImplicationTable must hold one row per implying feature, in enumerator order, each implying "
    "other features of its own architecture");

/// Whether every feature of @p features extends @p architecture: what a target for it may be given.
/// @param features The features.
/// @param architecture The instruction set.
/// @return Whether none of them belongs to another architecture.
[[nodiscard]] constexpr bool extendsOnly(CpuFeatures features, Architecture architecture) noexcept
{
    for (auto const& row: CpuFeatureTable)
        if (features.contains(row.feature) && row.architecture != architecture)
            return false;
    return true;
}

/// Every feature that extends @p architecture: the most a target for it may be given.
/// @param architecture The instruction set.
/// @return Its features, from CpuFeatureTable.
[[nodiscard]] constexpr CpuFeatures featuresOf(Architecture architecture) noexcept
{
    auto features = CpuFeatures {};
    for (auto const& row: CpuFeatureTable)
        if (row.architecture == architecture)
            features = features.with(row.feature);
    return features;
}

/// The features of @p features that some lowering reads: the part of them generated code depends on, and the
/// part an artifact's identity keys and checks (isoline#108).
/// @param features The features.
/// @return Them, without every LoweringUse::Unread feature.
[[nodiscard]] constexpr CpuFeatures readByLowering(CpuFeatures features) noexcept
{
    // Every LoweringUse::Unread feature of CpuFeatureTable, gathered as the program is compiled.
    constexpr auto Unread = []() consteval {
        auto unread = CpuFeatures {};
        for (auto const& row: CpuFeatureTable)
            if (row.use == LoweringUse::Unread)
                unread = unread.with(row.feature);
        return unread;
    }();
    return features.without(Unread);
}

/// What code is generated for: the instruction set, the operating-system ABI, and the CPU features it
/// may use. Data only, so that an artifact's key (P8) can name it without the backend.
struct TargetDescription
{
    Architecture architecture = Architecture::X64;        ///< The instruction set.
    OperatingSystemAbi abi = OperatingSystemAbi::SystemV; ///< The operating-system ABI.
    CpuFeatures features {};                              ///< The optional extensions generated code may use.

    /// Whether both describe the same target.
    [[nodiscard]] bool operator==(TargetDescription const&) const = default;
};

} // namespace isoline::compiler::machine
