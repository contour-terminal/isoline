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
using isoline::execution::HostCpuFeatureProbe;
using isoline::execution::ICpuFeatureProbe;
using isoline::execution::operatingSystemFeaturesOf;
using isoline::execution::readHardwareCapabilityWord;
using isoline::execution::readProcessorFeature;
using isoline::execution::readSysctlFlag;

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
    auto const features = HostCpuFeatureProbe {}.features();
    if (isoline::HostArchitecture != Architecture::X64)
    {
        // No CPUID: features of the host's own architecture at most (arm64AgreesWithTheKernel checks which),
        // and none where it has no compiler.
        CHECK(cpuid(1, 0) == CpuidRegisters {});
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
    // x86-64's baseline is SSE2; no CPU this runs on lacks SSE4.1's predecessor, so the probe saw a real
    // CPUID.
    CHECK(bitOf(cpuid(1, 0)[3], 26));
    CHECK_FALSE(features.contains(CpuFeature::Avx));
    CHECK_FALSE(features.contains(CpuFeature::Avx2));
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
        CHECK(cpuidFeaturesOf(cpu)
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
        CHECK(cpuidFeaturesOf(cpu) == CpuFeatures {});
    }
    SECTION("a fake probe reports what it was given")
    {
        auto const fake = FakeCpuFeatureProbe { CpuFeatures {}.with(CpuFeature::Sse41) };
        ICpuFeatureProbe const& probe = fake;
        CHECK(probe.features() == CpuFeatures {}.with(CpuFeature::Sse41));
    }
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
    auto const features = HostCpuFeatureProbe {}.features();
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
    auto const features = HostCpuFeatureProbe {}.features();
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
