// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <map>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::featuresOf;
using isoline::execution::cpuid;
using isoline::execution::cpuidFeaturesOf;
using isoline::execution::CpuidRegisters;
using isoline::execution::HardwareCapabilityWord;
using isoline::execution::ICpuFeatureProbe;
using isoline::execution::operatingSystemFeaturesOf;
using isoline::execution::readHardwareCapabilityWord;
using isoline::execution::readProcessorFeature;
using isoline::execution::readSysctlFlag;
using isoline::execution::readXcr0;
using isoline::execution::UncappedHostCpuFeatureProbe;

namespace
{

/// A CPU of chosen CPUID words: what the api tests stand in for the running CPU, and what cpuidFeaturesOf()
/// is checked against here.
class FakeCpu
{
  public:
    /// Sets leaf @p leaf, subleaf @p subleaf to @p registers.
    FakeCpu& with(uint32_t leaf, uint32_t subleaf, CpuidRegisters registers)
    {
        _leaves[{ leaf, subleaf }] = registers;
        return *this;
    }

    [[nodiscard]] CpuidRegisters operator()(uint32_t leaf, uint32_t subleaf) const noexcept
    {
        auto const found = _leaves.find({ leaf, subleaf });
        return found == _leaves.end() ? CpuidRegisters {} : found->second;
    }

  private:
    std::map<std::pair<uint32_t, uint32_t>, CpuidRegisters> _leaves;
};

/// XGETBV where CPUID.1:ECX.OSXSAVE is clear: the probe must not ask, as the real instruction would fault.
struct NoXgetbv
{
    [[nodiscard]] uint64_t operator()() const noexcept
    {
        FAIL_CHECK("XGETBV read without OSXSAVE");
        return 0;
    }
};

/// XGETBV reporting a chosen XCR0.
struct FakeXcr0
{
    uint64_t value;

    [[nodiscard]] uint64_t operator()() const noexcept { return value; }
};

/// CPUID leaf 1's ECX bit OSXSAVE: the operating system enabled XGETBV.
constexpr auto Osxsave = 1U << 27U;

/// A CPU with every AVX row's CPUID bit set (leaf 1 AVX, leaf 7 AVX2 and AVX-512 F, BW and VL, leaf (7, 1)
/// AVX-VNNI), and OSXSAVE where @p osxsave; XCR0 decides the rest.
[[nodiscard]] FakeCpu everyAvxBit(bool osxsave)
{
    return FakeCpu {}
        .with(0, 0, { 7, 0, 0, 0 })
        .with(1, 0, { 0, 0, (1U << 28U) | (osxsave ? Osxsave : 0U), 0 })
        .with(7, 0, { 1, (1U << 5U) | (1U << 16U) | (1U << 30U) | (1U << 31U), 0, 0 })
        .with(7, 1, { 1U << 4U, 0, 0, 0 });
}

/// A probe that reports a fixed set: what the api tests inject.
class FakeCpuFeatureProbe final: public ICpuFeatureProbe
{
  public:
    explicit FakeCpuFeatureProbe(CpuFeatures features) noexcept: _features { features } {}

    [[nodiscard]] CpuFeatures features() const noexcept override { return _features; }

  private:
    CpuFeatures _features;
};

/// The bit @p bit of @p word.
[[nodiscard]] bool bitOf(uint64_t word, unsigned bit) noexcept
{
    return ((word >> bit) & 1U) != 0;
}

/// The auxiliary vector entries Linux describes the process with, by type: read from /proc/self/auxv (pairs
/// of 64-bit type and value, ending at AT_NULL), apart from the getauxval() the probe calls.
[[nodiscard]] std::map<uint64_t, uint64_t> auxiliaryVector()
{
    auto entries = std::map<uint64_t, uint64_t> {};
    auto file = std::ifstream { "/proc/self/auxv", std::ios::binary };
    auto raw = std::array<char, 2 * sizeof(uint64_t)> {};
    while (file.read(raw.data(), raw.size()))
    {
        auto const entry = std::bit_cast<std::array<uint64_t, 2>>(raw);
        if (entry[0] == 0)
            break;
        entries[entry[0]] = entry[1];
    }
    return entries;
}

/// A system's hardware-capability words: the given values, or none at all (macOS, Windows). One type for
/// every case, so that the cases share one instantiation of operatingSystemFeaturesOf().
struct FakeWords
{
    std::optional<std::array<uint64_t, isoline::execution::HardwareCapabilityWordCount>> values;

    [[nodiscard]] std::optional<uint64_t> operator()(HardwareCapabilityWord word) const noexcept
    {
        if (!values)
            return std::nullopt;
        return (*values)[std::to_underlying(word)];
    }
};

/// A system's sysctls: the one name that reads 1, or none at all (Linux, FreeBSD, Windows).
struct FakeSysctls
{
    std::optional<std::string_view> present;

    [[nodiscard]] std::optional<bool> operator()(char const* name) const noexcept
    {
        if (!present)
            return std::nullopt;
        return std::string_view { name } == *present;
    }
};

/// A system's processor features: the one number that is present, or none at all (Linux, FreeBSD, macOS).
struct FakeProcessorFeatures
{
    std::optional<uint32_t> present;

    [[nodiscard]] std::optional<bool> operator()(uint32_t feature) const noexcept
    {
        if (!present)
            return std::nullopt;
        return *present == feature;
    }
};

} // namespace

TEST_CASE("CpuFeatureProbe.consistentWithCpuid")
{
    auto const features = UncappedHostCpuFeatureProbe {}.features();
    if (isoline::HostArchitecture != Architecture::X64)
    {
        // No CPUID, nor XGETBV: features of the host's own architecture at most (arm64AgreesWithTheKernel
        // checks which), and none where it has no compiler.
        CHECK(cpuid(1, 0) == CpuidRegisters {});
        CHECK(readXcr0() == 0);
        auto const own = isoline::HostArchitecture ? featuresOf(*isoline::HostArchitecture) : CpuFeatures {};
        CHECK(own.containsAll(features));
        return;
    }
    // The Intel SDM's bits, spelled here rather than read from the table, so that a row of the wrong bit
    // fails.
    auto const basic = cpuid(0, 0)[0];
    auto const leaf1 = cpuid(1, 0);
    CHECK(features.contains(CpuFeature::Sse41) == bitOf(leaf1[2], 19));
    CHECK(features.contains(CpuFeature::Sse42) == bitOf(leaf1[2], 20));
    CHECK(features.contains(CpuFeature::Popcnt) == bitOf(leaf1[2], 23));
    auto const leaf7 = basic >= 7 ? cpuid(7, 0) : CpuidRegisters {};
    CHECK(features.contains(CpuFeature::Bmi1) == bitOf(leaf7[1], 3));
    CHECK(features.contains(CpuFeature::Bmi2) == bitOf(leaf7[1], 8));
    auto const extended = cpuid(0x8000'0000, 0)[0];
    auto const leaf81 = extended >= 0x8000'0001 ? cpuid(0x8000'0001, 0) : CpuidRegisters {};
    CHECK(features.contains(CpuFeature::Lzcnt) == bitOf(leaf81[2], 5));
    CHECK(features.contains(CpuFeature::Ssse3) == bitOf(leaf1[2], 9));
    CHECK(features.contains(CpuFeature::Gfni) == bitOf(leaf7[2], 8));
    // x86-64's baseline is SSE2; no CPU this runs on lacks SSE4.1's predecessor, so the probe saw a real
    // CPUID.
    CHECK(bitOf(cpuid(1, 0)[3], 26));
    // The rows with registers beyond SSE's, where the operating system saves them: XCR0's SSE and AVX bits
    // for AVX, AVX2, FMA and AVX-VNNI, and AVX-512's three more for its own (OSXSAVE first, or XGETBV
    // faults); AVX2 and FMA beside AVX only.
    auto const xcr0 = bitOf(leaf1[2], 27) ? readXcr0() : uint64_t { 0 };
    auto const ymm = (xcr0 & 0b0000'0110U) == 0b0000'0110U;
    auto const zmm = (xcr0 & 0b1110'0110U) == 0b1110'0110U;
    auto const leaf71 = basic >= 7 ? cpuid(7, 1) : CpuidRegisters {};
    auto const avx = ymm && bitOf(leaf1[2], 28);
    CHECK(features.contains(CpuFeature::Avx) == avx);
    CHECK(features.contains(CpuFeature::Avx2) == (avx && bitOf(leaf7[1], 5)));
    CHECK(features.contains(CpuFeature::Fma) == (avx && bitOf(leaf1[2], 12)));
    CHECK(features.contains(CpuFeature::AvxVnni) == (ymm && bitOf(leaf71[0], 4)));
    CHECK(features.contains(CpuFeature::Avx512F) == (zmm && bitOf(leaf7[1], 16)));
    // Every AVX-512 extension beside AVX-512 Foundation only (D25's implications, the rows' prerequisites).
    auto const avx512 = zmm && bitOf(leaf7[1], 16);
    CHECK(features.contains(CpuFeature::Avx512Bw) == (avx512 && bitOf(leaf7[1], 30)));
    CHECK(features.contains(CpuFeature::Avx512Vl) == (avx512 && bitOf(leaf7[1], 31)));
    CHECK(features.contains(CpuFeature::Avx512Dq) == (avx512 && bitOf(leaf7[1], 17)));
    CHECK(features.contains(CpuFeature::Avx512Vbmi) == (avx512 && bitOf(leaf7[2], 1)));
    CHECK(features.contains(CpuFeature::Avx512Bitalg) == (avx512 && bitOf(leaf7[2], 12)));
    CHECK(features.contains(CpuFeature::Avx512Vnni) == (avx512 && bitOf(leaf7[2], 11)));
}

TEST_CASE("CpuFeatureProbe.readsTheTableRows")
{
    SECTION("each row's bit, and nothing else")
    {
        auto const cpu = FakeCpu {}
                             .with(0, 0, { 7, 0, 0, 0 })
                             .with(1, 0, { 0, 0, (1U << 19U) | (1U << 23U), 0 })
                             .with(7, 0, { 0, 1U << 3U, 0, 0 })
                             .with(0x8000'0000, 0, { 0x8000'0001, 0, 0, 0 })
                             .with(0x8000'0001, 0, { 0, 0, 1U << 5U, 0 });
        CHECK(cpuidFeaturesOf(cpu, NoXgetbv {})
              == CpuFeatures {}
                     .with(CpuFeature::Sse41)
                     .with(CpuFeature::Popcnt)
                     .with(CpuFeature::Bmi1)
                     .with(CpuFeature::Lzcnt));
    }
    SECTION("a leaf past the highest the CPU names is not read")
    {
        auto const cpu = FakeCpu {}
                             .with(0, 0, { 1, 0, 0, 0 })
                             .with(7, 0, { 0, ~0U, 0, 0 })
                             .with(0x8000'0000, 0, { 0x8000'0000, 0, 0, 0 })
                             .with(0x8000'0001, 0, { 0, 0, ~0U, 0 });
        CHECK(cpuidFeaturesOf(cpu, NoXgetbv {}) == CpuFeatures {});
    }
    SECTION("a CPU that names no leaf 1 is not asked for OSXSAVE, nor XGETBV")
    {
        // Leaf 1 holds every bit OSXSAVE would set: unread, it reports nothing, and XGETBV would fault.
        auto const cpu = FakeCpu {}
                             .with(0, 0, { 0, 0, 0, 0 })
                             .with(1, 0, { 0, 0, ~0U, 0 })
                             .with(0x8000'0000, 0, { 0x8000'0000, 0, 0, 0 });
        CHECK(cpuidFeaturesOf(cpu, NoXgetbv {}) == CpuFeatures {});
    }
    SECTION("a row with registers beyond SSE's needs the operating system to save them")
    {
        auto const avx =
            CpuFeatures {}.with(CpuFeature::Avx).with(CpuFeature::Avx2).with(CpuFeature::AvxVnni);
        auto const avx512 =
            avx.with(CpuFeature::Avx512F).with(CpuFeature::Avx512Bw).with(CpuFeature::Avx512Vl);
        // Without OSXSAVE, XGETBV is not asked (it would fault) and no such row is reported.
        CHECK(cpuidFeaturesOf(everyAvxBit(false), NoXgetbv {}) == CpuFeatures {});
        // XCR0 with x87 and SSE only: no ymm state, so neither AVX nor AVX-512.
        CHECK(cpuidFeaturesOf(everyAvxBit(true), FakeXcr0 { 0b0000'0011 }) == CpuFeatures {});
        // ymm state, but not the opmask and zmm state (an OS that predates AVX-512, or turned it off): AVX
        // only.
        CHECK(cpuidFeaturesOf(everyAvxBit(true), FakeXcr0 { 0b0000'0111 }) == avx);
        // Two of AVX-512's three components are not enough.
        CHECK(cpuidFeaturesOf(everyAvxBit(true), FakeXcr0 { 0b0110'0111 }) == avx);
        CHECK(cpuidFeaturesOf(everyAvxBit(true), FakeXcr0 { 0b1110'0111 }) == avx512);
    }
    SECTION("a fake probe reports what it was given")
    {
        auto const fake = FakeCpuFeatureProbe { CpuFeatures {}.with(CpuFeature::Sse41) };
        ICpuFeatureProbe const& probe = fake;
        CHECK(probe.features() == CpuFeatures {}.with(CpuFeature::Sse41));
    }
}

TEST_CASE("CpuFeatureProbe.avxNeedsTheOsToSaveYmm")
{
    // D10: AVX, AVX2 and FMA only where the CPU has them and the operating system saves the YMM state: CPUID
    // reports OSXSAVE (leaf 1, ECX bit 27), and XGETBV's XCR0 has bits 1 (SSE) and 2 (AVX). XGETBV faults
    // without OSXSAVE, so it is not run then. SSSE3 needs nothing of the operating system.
    constexpr auto Leaf1 = (1U << 9U) | (1U << 12U) | (1U << 28U); // SSSE3, FMA, AVX
    constexpr auto Leaf7 = 1U << 5U;                               // AVX2
    auto const cpuOf = [](uint32_t leaf1, uint32_t leaf7) {
        return FakeCpu {}
            .with(0, 0, { 7, 0, 0, 0 })
            .with(1, 0, { 0, 0, leaf1, 0 })
            .with(7, 0, { 0, leaf7, 0, 0 });
    };
    auto const ssse3 = CpuFeatures {}.with(CpuFeature::Ssse3);
    auto const all = ssse3.with(CpuFeature::Avx).with(CpuFeature::Avx2).with(CpuFeature::Fma);
    SECTION("without OSXSAVE, XGETBV is not run and nothing needing the YMM state is reported")
    {
        CHECK(cpuidFeaturesOf(cpuOf(Leaf1, Leaf7), NoXgetbv {}) == ssse3);
    }
    SECTION("XCR0 without the AVX state, or without the SSE state")
    {
        for (auto const xcr0: { uint64_t { 0b001 }, uint64_t { 0b011 }, uint64_t { 0b101 } })
        {
            INFO("XCR0 " << xcr0);
            auto reads = 0;
            auto const xgetbv = [&reads, xcr0]() noexcept {
                ++reads;
                return xcr0;
            };
            CHECK(cpuidFeaturesOf(cpuOf(Leaf1 | Osxsave, Leaf7), xgetbv) == ssse3);
            CHECK(reads == 1);
        }
    }
    SECTION("XCR0 with both, beside other state: every feature the CPU has")
    {
        for (auto const xcr0: { uint64_t { 0b111 }, uint64_t { 0b1110'0111 } })
        {
            INFO("XCR0 " << xcr0);
            CHECK(cpuidFeaturesOf(cpuOf(Leaf1 | Osxsave, Leaf7), [xcr0]() noexcept { return xcr0; }) == all);
        }
        // And none the CPU lacks, whatever the operating system saves.
        CHECK(cpuidFeaturesOf(cpuOf(Osxsave, 0), []() noexcept { return uint64_t { 0b111 }; })
              == CpuFeatures {});
    }
    SECTION("AVX2 and FMA only beside AVX, whose VEX encoding they are: a hypervisor may mask AVX alone")
    {
        auto const ymm = []() noexcept {
            return uint64_t { 0b111 };
        };
        CHECK(cpuidFeaturesOf(cpuOf((Leaf1 & ~(1U << 28U)) | Osxsave, Leaf7), ymm) == ssse3);
        CHECK(cpuidFeaturesOf(cpuOf((1U << 28U) | Osxsave, 0), ymm) == CpuFeatures {}.with(CpuFeature::Avx));
        CHECK(cpuidFeaturesOf(cpuOf((1U << 28U) | Osxsave, Leaf7), ymm)
              == CpuFeatures {}.with(CpuFeature::Avx).with(CpuFeature::Avx2));
    }
}

TEST_CASE("CpuFeatureProbe.avx512NeedsOpmaskAndZmmState")
{
    // D25: an AVX-512 feature only where the operating system saves the opmask and the zmm state, XCR0's bits
    // 5, 6 and 7 besides SSE's and AVX's (1 and 2). A CPU with every AVX-512 row's bit under an XCR0 with
    // any of the three clear reports none of them, the four P5b appends included, and keeps AVX; and an
    // extension is reported only beside AVX-512 Foundation, which a hypervisor may mask alone.
    constexpr auto Leaf1 = (1U << 28U) | Osxsave; // AVX
    // Leaf 7's EBX: F (16), DQ (17), BW (30), VL (31); its ECX: VBMI (1), VNNI (11), BITALG (12).
    constexpr auto Leaf7Ebx = (1U << 16U) | (1U << 17U) | (1U << 30U) | (1U << 31U);
    constexpr auto Leaf7Ecx = (1U << 1U) | (1U << 11U) | (1U << 12U);
    auto const cpuOf = [](uint32_t ebx, uint32_t ecx) {
        return FakeCpu {}
            .with(0, 0, { 7, 0, 0, 0 })
            .with(1, 0, { 0, 0, Leaf1, 0 })
            .with(7, 0, { 0, ebx, ecx, 0 });
    };
    auto const avx = CpuFeatures {}.with(CpuFeature::Avx);
    auto const avx512 = avx.with(CpuFeature::Avx512F)
                            .with(CpuFeature::Avx512Dq)
                            .with(CpuFeature::Avx512Bw)
                            .with(CpuFeature::Avx512Vl)
                            .with(CpuFeature::Avx512Vbmi)
                            .with(CpuFeature::Avx512Vnni)
                            .with(CpuFeature::Avx512Bitalg);
    constexpr auto Full = uint64_t { 0b1110'0111 };
    CHECK(cpuidFeaturesOf(cpuOf(Leaf7Ebx, Leaf7Ecx), []() noexcept { return Full; }) == avx512);
    for (auto const cleared: { 5U, 6U, 7U })
    {
        INFO("XCR0 bit " << cleared << " clear");
        auto const xcr0 = Full & ~(uint64_t { 1 } << cleared);
        CHECK(cpuidFeaturesOf(cpuOf(Leaf7Ebx, Leaf7Ecx), [xcr0]() noexcept { return xcr0; }) == avx);
    }
    // Foundation masked: no extension, whatever its own bit says.
    CHECK(cpuidFeaturesOf(cpuOf(Leaf7Ebx & ~(1U << 16U), Leaf7Ecx), []() noexcept { return Full; }) == avx);
    // What the probe reports is a set the compiler takes.
    for (auto const ebx: { Leaf7Ebx, Leaf7Ebx & ~(1U << 16U), uint32_t { 1U << 16U } })
        CHECK(isoline::compiler::machine::missingImplications(
                  cpuidFeaturesOf(cpuOf(ebx, Leaf7Ecx), []() noexcept { return Full; }))
              == CpuFeatures {});
}

TEST_CASE("CpuFeatureProbe.gfniNeedsNoExtendedState")
{
    // D29: GFNI is leaf 7's ECX bit 8, and its legacy encoding uses the SSE registers only, so it is reported
    // with no OSXSAVE and no XCR0 to read, and beside neither AVX nor AVX-512 (a row that wants its VEX or
    // EVEX form requires those itself). Its neighbours' bits, AVX-512 VBMI2 (6) and VAES (9), are no feature.
    constexpr auto GfniBit = 1U << 8U;
    auto const cpuOf = [](uint32_t leaf1Ecx, uint32_t leaf7Ecx) {
        return FakeCpu {}
            .with(0, 0, { 7, 0, 0, 0 })
            .with(1, 0, { 0, 0, leaf1Ecx, 0 })
            .with(7, 0, { 0, 0, leaf7Ecx, 0 });
    };
    auto const gfni = CpuFeatures {}.with(CpuFeature::Gfni);
    CHECK(cpuidFeaturesOf(cpuOf(0, GfniBit), NoXgetbv {}) == gfni);
    CHECK(cpuidFeaturesOf(cpuOf(0, (1U << 6U) | (1U << 9U)), NoXgetbv {}) == CpuFeatures {});
    // An operating system that saves no AVX state leaves GFNI as it is.
    constexpr auto Avx = (1U << 28U) | Osxsave;
    CHECK(cpuidFeaturesOf(cpuOf(Avx, GfniBit), []() noexcept { return uint64_t { 0b0000'0011 }; }) == gfni);
    CHECK(isoline::compiler::machine::missingImplications(gfni) == CpuFeatures {});
}

TEST_CASE("CpuFeatureProbe.readsTheArm64Rows")
{
    auto const noWords = FakeWords {};
    auto const noSysctls = FakeSysctls {};
    auto const noFeatures = FakeProcessorFeatures {};
    SECTION("a hardware-capability bit: HWCAP2_CSSC, bit 34 of AT_HWCAP2, and nothing else")
    {
        auto const cssc = FakeWords { .values = std::array<uint64_t, 2> { 0, uint64_t { 1 } << 34U } };
        CHECK(operatingSystemFeaturesOf(cssc, noSysctls, noFeatures)
              == CpuFeatures {}.with(CpuFeature::Cssc));
        auto const others = FakeWords { .values = std::array<uint64_t, 2> { ~(uint64_t { 1 } << 8U),
                                                                            ~(uint64_t { 1 } << 34U) } };
        CHECK(operatingSystemFeaturesOf(others, noSysctls, noFeatures) == CpuFeatures {});
    }
    SECTION("macOS's sysctl names, read where there are no words")
    {
        auto const cssc = FakeSysctls { .present = "hw.optional.arm.FEAT_CSSC" };
        CHECK(operatingSystemFeaturesOf(noWords, cssc, noFeatures) == CpuFeatures {}.with(CpuFeature::Cssc));
        CHECK(operatingSystemFeaturesOf(
                  noWords, FakeSysctls { .present = "hw.optional.arm.FEAT_LSE" }, noFeatures)
              == CpuFeatures {}.with(CpuFeature::Lse));
        // Where the words exist, they decide: the sysctl is not asked.
        auto const zeros = FakeWords { .values = std::array<uint64_t, 2> {} };
        CHECK(operatingSystemFeaturesOf(zeros, cssc, noFeatures) == CpuFeatures {});
    }
    SECTION("HWCAP_ATOMICS: bit 8 of AT_HWCAP, and nothing else")
    {
        auto const lse = FakeWords { .values = std::array<uint64_t, 2> { uint64_t { 1 } << 8U, 0 } };
        CHECK(operatingSystemFeaturesOf(lse, noSysctls, noFeatures) == CpuFeatures {}.with(CpuFeature::Lse));
        auto const others = FakeWords { .values = std::array<uint64_t, 2> { ~(uint64_t { 1 } << 8U), 0 } };
        CHECK(operatingSystemFeaturesOf(others, noSysctls, noFeatures) == CpuFeatures {});
    }
    SECTION("Windows' processor features, read where there are neither words nor sysctls")
    {
        // PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE is 34; Windows names no CSSC feature.
        auto const atomics = FakeProcessorFeatures { .present = 34 };
        CHECK(operatingSystemFeaturesOf(noWords, noSysctls, atomics) == CpuFeatures {}.with(CpuFeature::Lse));
        auto const other = FakeProcessorFeatures { .present = 33 };
        CHECK(operatingSystemFeaturesOf(noWords, noSysctls, other) == CpuFeatures {});
        // Where the words exist, they decide: the processor features are not asked.
        auto const zeros = FakeWords { .values = std::array<uint64_t, 2> {} };
        CHECK(operatingSystemFeaturesOf(zeros, noSysctls, atomics) == CpuFeatures {});
    }
    SECTION("a system with none of the three reports none")
    {
        CHECK(operatingSystemFeaturesOf(noWords, noSysctls, noFeatures) == CpuFeatures {});
    }
}

TEST_CASE("CpuFeatureProbe.readersBelongToTheirSystems")
{
    // Each reader answers on its own systems' arm64 builds only, and nowhere else.
    constexpr auto SystemName = std::string_view { ISOLINE_TEST_SYSTEM_NAME };
    INFO("system " << SystemName);
    auto const isArm64 = isoline::HostArchitecture == Architecture::Arm64;
    auto const hasWords = isArm64 && (SystemName == "Linux" || SystemName == "FreeBSD");
    auto const hasSysctls = isArm64 && SystemName == "Darwin";
    CHECK(readHardwareCapabilityWord(HardwareCapabilityWord::Hwcap).has_value() == hasWords);
    CHECK(readSysctlFlag("hw.optional.arm.FEAT_LSE").has_value() == hasSysctls);
    CHECK(readProcessorFeature(34).has_value() == (isArm64 && SystemName == "Windows"));
}

TEST_CASE("CpuFeatureProbe.arm64AgreesWithTheKernel")
{
    if (isoline::HostArchitecture != Architecture::Arm64)
        SKIP("the host is no arm64");
    constexpr auto SystemName = std::string_view { ISOLINE_TEST_SYSTEM_NAME };
    INFO("system " << SystemName);
    auto const features = UncappedHostCpuFeatureProbe {}.features();
    if (SystemName == "Linux")
    {
        // The kernel's (or qemu's) auxiliary vector, read apart from getauxval(): AT_HWCAP2 is type 26,
        // HWCAP2_CSSC its bit 34.
        constexpr auto HardwareCapabilities = uint64_t { 16 };
        constexpr auto HardwareCapabilities2 = uint64_t { 26 };
        auto const vector = auxiliaryVector();
        REQUIRE(vector.contains(HardwareCapabilities));
        auto const found = vector.find(HardwareCapabilities2);
        auto const word = found == vector.end() ? uint64_t { 0 } : found->second;
        INFO("AT_HWCAP2 " << word);
        CHECK(readHardwareCapabilityWord(HardwareCapabilityWord::Hwcap2) == word);
        CHECK(readHardwareCapabilityWord(HardwareCapabilityWord::Hwcap) == vector.at(HardwareCapabilities));
        CHECK(features.contains(CpuFeature::Cssc) == bitOf(word, 34));
    }
    else if (SystemName == "Darwin")
    {
        // The positive control: every Apple Silicon chip has LSE, so a reader that always says no fails here.
        CHECK(readSysctlFlag("hw.optional.arm.FEAT_LSE") == std::optional<bool> { true });
        auto const cssc = readSysctlFlag("hw.optional.arm.FEAT_CSSC").value_or(false);
        INFO("FEAT_CSSC " << cssc);
        CHECK(features.contains(CpuFeature::Cssc) == cssc);
    }
    else if (SystemName == "FreeBSD")
    {
        // Unproven: no CI row runs FreeBSD. HWCAP2_CSSC is bit 34 of AT_HWCAP2, as on Linux.
        auto const word = readHardwareCapabilityWord(HardwareCapabilityWord::Hwcap2);
        REQUIRE(word.has_value());
        CHECK(features.contains(CpuFeature::Cssc) == bitOf(*word, 34));
    }
    else
        CHECK_FALSE(features.contains(CpuFeature::Cssc)); // Windows: IsProcessorFeaturePresent names no CSSC
}

TEST_CASE("CpuFeatureProbe.lseAgreesWithTheKernel")
{
    // FEAT_LSE as the operating system reports it: under qemu-user, `max` reports it and `cortex-a53` does
    // not (scripts/arm64-cross.sh), so both of the probe's answers are executed.
    if (isoline::HostArchitecture != Architecture::Arm64)
        SKIP("the host is no arm64");
    constexpr auto SystemName = std::string_view { ISOLINE_TEST_SYSTEM_NAME };
    INFO("system " << SystemName);
    auto const features = UncappedHostCpuFeatureProbe {}.features();
    if (SystemName == "Linux")
    {
        // The kernel's (or qemu's) AT_HWCAP (type 16), read apart from getauxval(): HWCAP_ATOMICS is bit 8.
        constexpr auto HardwareCapabilities = uint64_t { 16 };
        auto const vector = auxiliaryVector();
        REQUIRE(vector.contains(HardwareCapabilities));
        auto const word = vector.at(HardwareCapabilities);
        INFO("AT_HWCAP " << word);
        CHECK(features.contains(CpuFeature::Lse) == bitOf(word, 8));
    }
    else if (SystemName == "Darwin")
        CHECK(features.contains(CpuFeature::Lse)); // every Apple Silicon chip has LSE
    else if (SystemName == "FreeBSD")
    {
        // Unproven: no CI row runs FreeBSD. HWCAP_ATOMICS is bit 8 of AT_HWCAP, as on Linux.
        auto const word = readHardwareCapabilityWord(HardwareCapabilityWord::Hwcap);
        REQUIRE(word.has_value());
        CHECK(features.contains(CpuFeature::Lse) == bitOf(*word, 8));
    }
    else
    {
        // Unproven: no CI row runs Windows on arm64, and this compares the probe with the reader it uses
        // itself (IsProcessorFeaturePresent(PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE), 34), so it pins the
        // row's number, not the system's answer.
        CHECK(features.contains(CpuFeature::Lse) == readProcessorFeature(34).value_or(false));
    }
}

TEST_CASE("CpuFeatureProbe.vendorAndZmmFrequency")
{
    using isoline::execution::cpuidVendorOf;
    using isoline::execution::CpuVendor;
    using isoline::execution::ZmmFrequency;
    using isoline::execution::zmmFrequencyOf;
    // Leaf 0's EBX, EDX, ECX spell the vendor in little-endian words.
    auto const named = [](std::string_view name) {
        auto words = std::array<uint32_t, 3> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, name.size()))
            words[index / 4] |= uint32_t { static_cast<unsigned char>(name[index]) } << (8U * (index % 4));
        return FakeCpu {}.with(0, 0, { 7, words[0], words[2], words[1] });
    };
    CHECK(cpuidVendorOf(named("GenuineIntel")) == CpuVendor::Intel);
    CHECK(cpuidVendorOf(named("AuthenticAMD")) == CpuVendor::Amd);
    CHECK(cpuidVendorOf(named("HygonGenuine")) == CpuVendor::Other);
    CHECK(cpuidVendorOf(FakeCpu {}) == CpuVendor::Other);
    if (isoline::HostArchitecture != Architecture::X64)
        CHECK(isoline::execution::hostCpuVendor() == CpuVendor::Other);

    // glibc's rule: Intel's AVX-512 cores lower the clock under zmm unless they have AVX-VNNI; AMD's do not.
    auto const avx512 = CpuFeatures {}.with(CpuFeature::Avx512F).with(CpuFeature::Avx512Bw);
    CHECK(zmmFrequencyOf(CpuVendor::Intel, avx512) == ZmmFrequency::Lowered);
    CHECK(zmmFrequencyOf(CpuVendor::Intel, avx512.with(CpuFeature::AvxVnni)) == ZmmFrequency::Kept);
    CHECK(zmmFrequencyOf(CpuVendor::Amd, avx512) == ZmmFrequency::Kept);
    CHECK(zmmFrequencyOf(CpuVendor::Other, avx512) == ZmmFrequency::Kept);
}
