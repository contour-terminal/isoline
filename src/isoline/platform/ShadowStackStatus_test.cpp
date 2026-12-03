// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/execution/testing/ShadowStacks.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>

using isoline::execution::testing::ShadowStackBuild;
using isoline::execution::testing::ShadowStackCase;
using isoline::execution::testing::shadowStackDecisionOf;
using isoline::platform::CapabilityState;
using isoline::platform::ObservedShadowStackStatus;
using isoline::platform::ShadowStackEnforcement;
using isoline::platform::ShadowStackEvidence;
using isoline::platform::ShadowStackObservations;
using isoline::platform::ShadowStackRequirement;
using isoline::platform::ShadowStackRequirementTable;

namespace
{

/// A runner that meets exactly the requirements it is given, and a process of the enforcement it is given.
class FakeShadowStackStatus final: public isoline::platform::IShadowStackStatus
{
  public:
    FakeShadowStackStatus(std::array<CapabilityState, ShadowStackRequirementTable.size()> supported,
                          ShadowStackEnforcement enforcement) noexcept:
        _supported { supported }, _enforcement { enforcement }
    {
    }

    [[nodiscard]] CapabilityState supports(ShadowStackRequirement requirement) const noexcept override
    {
        return _supported[std::to_underlying(requirement)];
    }

    [[nodiscard]] ShadowStackEnforcement enforcement() const noexcept override { return _enforcement; }

  private:
    std::array<CapabilityState, ShadowStackRequirementTable.size()> _supported;
    ShadowStackEnforcement _enforcement;
};

/// Every requirement met.
constexpr auto AllMet =
    std::array { CapabilityState::Supported, CapabilityState::Supported, CapabilityState::Supported };

/// Every requirement met but @p missing.
[[nodiscard]] constexpr std::array<CapabilityState, ShadowStackRequirementTable.size()> allBut(
    ShadowStackRequirement missing) noexcept
{
    auto supported = AllMet;
    supported[std::to_underlying(missing)] = CapabilityState::Unsupported;
    return supported;
}

} // namespace

TEST_CASE("ShadowStackStatus.probeRows")
{
    // Each requirement missing alone makes the runner unable to enforce, naming it; all met, it can.
    for (auto const& row: ShadowStackRequirementTable)
    {
        CAPTURE(std::to_underlying(row.requirement));
        auto const status = FakeShadowStackStatus { allBut(row.requirement), ShadowStackEnforcement::Off };
        auto const enforceable = isoline::platform::enforceability(status);
        REQUIRE_FALSE(enforceable.has_value());
        CHECK(enforceable.error() == row.requirement);
        CHECK(isoline::platform::describeMissing(row.requirement) == row.missing);
        CHECK_FALSE(row.missing.empty());
    }
    CHECK(isoline::platform::enforceability(FakeShadowStackStatus { AllMet, ShadowStackEnforcement::Off })
              .has_value());
    // Several missing: the first in the table's order is named, the processor before the kernel.
    auto none = AllMet;
    none.fill(CapabilityState::Unsupported);
    auto const nothing =
        isoline::platform::enforceability(FakeShadowStackStatus { none, ShadowStackEnforcement::Off });
    REQUIRE_FALSE(nothing.has_value());
    CHECK(nothing.error() == ShadowStackRequirement::Processor);
    // A platform without a probe meets none.
    auto const unprobed = isoline::platform::enforceability(isoline::platform::NoShadowStackStatus {});
    REQUIRE_FALSE(unprobed.has_value());
    CHECK(unprobed.error() == ShadowStackRequirement::Processor);
    CHECK(isoline::platform::NoShadowStackStatus {}.enforcement() == ShadowStackEnforcement::Off);
}

TEST_CASE("ShadowStackStatus.caseDecisionRows")
{
    // A [shadow-stack] case runs where the process is enforced; fails where the runner could enforce and the
    // build asks for it, but the process is not; and skips, with the missing requirement's text or the
    // build's, everywhere else.
    struct Row
    {
        std::array<CapabilityState, ShadowStackRequirementTable.size()> supported;
        ShadowStackEnforcement enforcement;
        ShadowStackBuild build;
        ShadowStackCase action;
    };
    auto const rows = std::to_array<Row>({
        { AllMet, ShadowStackEnforcement::Enforced, ShadowStackBuild::Requested, ShadowStackCase::Runs },
        { AllMet, ShadowStackEnforcement::Enforced, ShadowStackBuild::Unrequested, ShadowStackCase::Runs },
        { AllMet, ShadowStackEnforcement::Off, ShadowStackBuild::Requested, ShadowStackCase::Fails },
        { AllMet, ShadowStackEnforcement::Off, ShadowStackBuild::Unrequested, ShadowStackCase::Skips },
        { allBut(ShadowStackRequirement::Kernel),
          ShadowStackEnforcement::Off,
          ShadowStackBuild::Requested,
          ShadowStackCase::Skips },
    });
    for (auto const [index, row]: core::views::enumerate(rows))
    {
        CAPTURE(index);
        auto const decision =
            shadowStackDecisionOf(FakeShadowStackStatus { row.supported, row.enforcement }, row.build);
        CHECK(decision.action == row.action);
        CHECK(decision.reason.empty() == (row.action == ShadowStackCase::Runs));
    }
    auto const lacking = shadowStackDecisionOf(
        FakeShadowStackStatus { allBut(ShadowStackRequirement::Library), ShadowStackEnforcement::Off },
        ShadowStackBuild::Requested);
    CHECK(lacking.reason
          == "shadow stacks not enforceable on this runner: "
                 + std::string { isoline::platform::describeMissing(ShadowStackRequirement::Library) });
}

TEST_CASE("ShadowStackStatus.observationRows")
{
    // A requirement is met only where every observation of it is: each shape in which an interface answers
    // but shadow stacks still cannot be enforced names the requirement it fails; a process already on a
    // shadow stack meets every one, whatever an observation missed.
    struct Row
    {
        std::string_view shape;
        std::vector<ShadowStackEvidence> missing;
        ShadowStackEnforcement enforcement;
        std::optional<ShadowStackRequirement> lacking;
    };
    auto const rows = std::to_array<Row>({
        { "every observation made", {}, ShadowStackEnforcement::Off, std::nullopt },
        { "a processor without CET_SS",
          { ShadowStackEvidence::ProcessorFeature },
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Processor },
        { "a kernel built without CONFIG_X86_USER_SHADOW_STACK (no ARCH_SHSTK_STATUS)",
          { ShadowStackEvidence::KernelInterface },
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Kernel },
        { "ARCH_SHSTK_STATUS answers, no user_shstk: a VM whose XSAVES lacks CET_U, or nousershstk",
          { ShadowStackEvidence::KernelFeature },
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Kernel },
        { "Windows: the shadow-stack policy answers, user CET unavailable",
          { ShadowStackEvidence::KernelFeature },
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Kernel },
        { "glibc 2.39 or later, built without --enable-cet (libc or ld.so unmarked)",
          { ShadowStackEvidence::LibraryMarked },
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Library },
        { "a marked glibc older than 2.39",
          { ShadowStackEvidence::LibraryVersion },
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Library },
        { "no kernel and no library: the processor's lack is not the first",
          { ShadowStackEvidence::KernelFeature, ShadowStackEvidence::LibraryMarked },
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Kernel },
        { "on a shadow stack, /proc/cpuinfo masked (a container)",
          { ShadowStackEvidence::KernelFeature },
          ShadowStackEnforcement::Enforced,
          std::nullopt },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.shape);
        auto observations = ShadowStackObservations {};
        observations.fill(CapabilityState::Supported);
        for (auto const evidence: row.missing)
            observations[std::to_underlying(evidence)] = CapabilityState::Unsupported;
        auto const status = ObservedShadowStackStatus { observations, row.enforcement };
        CHECK(status.enforcement() == row.enforcement);
        auto const enforceable = isoline::platform::enforceability(status);
        CHECK(enforceable.has_value() == !row.lacking.has_value());
        if (row.lacking.has_value() && !enforceable.has_value())
            CHECK(enforceable.error() == *row.lacking);
        // A build that asks for shadow stacks fails on such a runner only where it really could enforce them.
        auto const decision = shadowStackDecisionOf(status, ShadowStackBuild::Requested);
        CHECK(decision.action
              == (row.enforcement == ShadowStackEnforcement::Enforced ? ShadowStackCase::Runs
                  : row.lacking.has_value()                           ? ShadowStackCase::Skips
                                                                      : ShadowStackCase::Fails));
    }
}

namespace
{

/// The bytes of a note: its header, @p owner padded, @p descriptor padded, each to @p alignment.
[[nodiscard]] std::vector<std::byte> noteOf(uint32_t type,
                                            std::string_view owner,
                                            std::span<std::byte const> descriptor,
                                            std::size_t alignment)
{
    // Sized once and written in place: appending piecewise makes GCC 14 at -O2 and above report a
    // stringop-overflow into the vector's not yet grown storage.
    auto const padded = [&](std::size_t size) {
        return (size + alignment - 1) / alignment * alignment;
    };
    auto const header = std::bit_cast<std::array<std::byte, 3 * sizeof(uint32_t)>>(std::array<uint32_t, 3> {
        static_cast<uint32_t>(owner.size()), static_cast<uint32_t>(descriptor.size()), type });
    auto const descriptorOffset = padded(header.size() + owner.size());
    auto bytes = std::vector<std::byte>(descriptorOffset + padded(descriptor.size()));
    auto const ownerAt = std::ranges::copy(header, bytes.begin()).out;
    std::ranges::transform(owner, ownerAt, [](char character) { return static_cast<std::byte>(character); });
    std::ranges::copy(descriptor, bytes.begin() + static_cast<std::ptrdiff_t>(descriptorOffset));
    return bytes;
}

/// A GNU property descriptor of the properties @p properties: each (type, 4-byte value), padded to 8.
[[nodiscard]] std::vector<std::byte> propertiesOf(
    std::initializer_list<std::pair<uint32_t, uint32_t>> properties)
{
    auto bytes = std::vector<std::byte> {};
    auto const append = [&](uint32_t word) {
        auto const raw = std::bit_cast<std::array<std::byte, sizeof(word)>>(word);
        bytes.insert(bytes.end(), raw.begin(), raw.end());
    };
    for (auto const& [type, value]: properties)
    {
        append(type);
        append(sizeof(uint32_t));
        append(value);
        append(0);
    }
    return bytes;
}

/// The owner name of a GNU note, NUL included.
constexpr auto Gnu = std::string_view { "GNU\0", 4 };

/// NT_GNU_PROPERTY_TYPE_0.
constexpr auto PropertyNote = uint32_t { 5 };

/// GNU_PROPERTY_X86_FEATURE_1_AND.
constexpr auto X86FeatureAnd = uint32_t { 0xc000'0002 };

/// The property featuresOfNotes() reads for x86-64.
constexpr auto X86FeatureProperty = isoline::platform::GnuFeatureProperty::X86Feature1And;

/// GNU_PROPERTY_AARCH64_FEATURE_1_AND.
constexpr auto Aarch64FeatureAnd = uint32_t { 0xc000'0000 };

/// GNU_PROPERTY_X86_ISA_1_NEEDED: a property before the one read.
constexpr auto X86IsaNeeded = uint32_t { 0xc000'8002 };

} // namespace

TEST_CASE("ShadowStackStatus.readsTheX86FeatureNote")
{
    using isoline::platform::GnuPropertyX86FeatureIbt;
    using isoline::platform::GnuPropertyX86FeatureShadowStack;
    auto const x86FeaturesOfNotes = [](std::span<std::byte const> notes, std::size_t alignment) {
        return isoline::platform::featuresOfNotes(notes, alignment, X86FeatureProperty);
    };
    constexpr auto Both = GnuPropertyX86FeatureIbt | GnuPropertyX86FeatureShadowStack;
    // glibc's own shape: a build-id note (4-aligned) elsewhere, the property note behind PT_GNU_PROPERTY with
    // an ISA property before the features.
    auto const marked =
        noteOf(PropertyNote, Gnu, propertiesOf({ { X86IsaNeeded, 1 }, { X86FeatureAnd, Both } }), 8);
    CHECK(x86FeaturesOfNotes(marked, 8) == Both);
    // Behind a PT_NOTE that holds another note first.
    auto const buildId = std::to_array<std::byte>({ std::byte { 1 }, std::byte { 2 }, std::byte { 3 } });
    auto notes = noteOf(3, Gnu, buildId, 8);
    notes.insert(notes.end(), marked.begin(), marked.end());
    CHECK(x86FeaturesOfNotes(notes, 8) == Both);
    // IBT only: an object without SHSTK.
    CHECK(x86FeaturesOfNotes(
              noteOf(PropertyNote, Gnu, propertiesOf({ { X86FeatureAnd, GnuPropertyX86FeatureIbt } }), 8), 8)
          == GnuPropertyX86FeatureIbt);
    // No feature property, another owner, an unknown alignment, a truncated note: nothing.
    CHECK(x86FeaturesOfNotes(noteOf(PropertyNote, Gnu, propertiesOf({ { X86IsaNeeded, 1 } }), 8), 8) == 0);
    CHECK(x86FeaturesOfNotes(noteOf(PropertyNote,
                                    std::string_view { "XYZ\0", 4 },
                                    propertiesOf({ { X86FeatureAnd, Both } }),
                                    8),
                             8)
          == 0);
    CHECK(x86FeaturesOfNotes(marked, 2) == 0);
    CHECK(x86FeaturesOfNotes(std::span { marked }.first(marked.size() - 8), 8) == 0);
    CHECK(x86FeaturesOfNotes(std::span { marked }.first(10), 8) == 0);
    CHECK(x86FeaturesOfNotes({}, 8) == 0);
    // A property whose size runs past its note: nothing.
    auto oversized = propertiesOf({ { X86FeatureAnd, Both } });
    oversized[4] = std::byte { 0xff };
    CHECK(x86FeaturesOfNotes(noteOf(PropertyNote, Gnu, oversized, 8), 8) == 0);
}

TEST_CASE("ShadowStackStatus.readsTheAarch64FeatureNote")
{
    // An arm64 object marked for BTI, PAC and GCS (the AArch64 psABI's property), read as arm64's: its bits;
    // read as x86-64's, nothing. And an x86-64 note read as arm64's: nothing.
    using isoline::platform::featuresOfNotes;
    using isoline::platform::GnuFeatureProperty;
    using isoline::platform::GnuPropertyAarch64FeatureGcs;
    constexpr auto All = uint32_t { 0b111 };
    auto const arm64 = noteOf(PropertyNote, Gnu, propertiesOf({ { Aarch64FeatureAnd, All } }), 8);
    CHECK(featuresOfNotes(arm64, 8, GnuFeatureProperty::Aarch64Feature1And) == All);
    CHECK((featuresOfNotes(arm64, 8, GnuFeatureProperty::Aarch64Feature1And) & GnuPropertyAarch64FeatureGcs)
          != 0);
    CHECK(featuresOfNotes(arm64, 8, GnuFeatureProperty::X86Feature1And) == 0);
    auto const x86 = noteOf(PropertyNote, Gnu, propertiesOf({ { X86FeatureAnd, 3 } }), 8);
    CHECK(featuresOfNotes(x86, 8, GnuFeatureProperty::Aarch64Feature1And) == 0);
    // BTI and PAC without GCS: an object built before GCS marking.
    CHECK((featuresOfNotes(noteOf(PropertyNote, Gnu, propertiesOf({ { Aarch64FeatureAnd, 0b011 } }), 8),
                           8,
                           GnuFeatureProperty::Aarch64Feature1And)
           & GnuPropertyAarch64FeatureGcs)
          == 0);
}

TEST_CASE("ShadowStackStatus.gcsReadingRows")
{
    // Linux arm64's readings, decided on every host: each missing answer names its requirement, a process
    // whose kernel status has PR_SHADOW_STACK_ENABLE is enforced, and whatever else is missing it then meets
    // all.
    using isoline::platform::FirstGcsLibrary;
    using isoline::platform::GcsReadings;
    using isoline::platform::LinuxArm64HardwareCapabilityGcs;
    using isoline::platform::LinuxShadowStackEnable;
    constexpr auto Marked = isoline::platform::GnuPropertyAarch64FeatureGcs;
    auto const everything = GcsReadings { .hardwareCapabilities = LinuxArm64HardwareCapabilityGcs,
                                          .kernelStatus = uint64_t { 0 },
                                          .libraryVersion = FirstGcsLibrary,
                                          .libraryFeatures = Marked };
    struct Row
    {
        std::string_view shape;
        GcsReadings readings;
        ShadowStackEnforcement enforcement;
        std::optional<ShadowStackRequirement> lacking;
    };
    auto const with = [&everything](auto change) {
        auto readings = everything;
        change(readings);
        return readings;
    };
    auto const rows = std::to_array<Row>({
        { "every answer given, GCS not enabled", everything, ShadowStackEnforcement::Off, std::nullopt },
        { "no HWCAP_GCS: a processor without FEAT_GCS, or a kernel that does not give it",
          with([](GcsReadings& readings) { readings.hardwareCapabilities = 0; }),
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Processor },
        { "only another AT_HWCAP bit",
          with([](GcsReadings& readings) {
              readings.hardwareCapabilities = LinuxArm64HardwareCapabilityGcs >> 1;
          }),
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Processor },
        { "a kernel without PR_GET_SHADOW_STACK_STATUS (before 6.13, or no CONFIG_ARM64_GCS)",
          with([](GcsReadings& readings) { readings.kernelStatus = std::nullopt; }),
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Kernel },
        { "glibc 2.40: before GCS",
          with([](GcsReadings& readings) { readings.libraryVersion = std::pair { 2, 40 }; }),
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Library },
        { "another C library",
          with([](GcsReadings& readings) { readings.libraryVersion = std::nullopt; }),
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Library },
        { "glibc 2.41 whose libc or loader is not marked for GCS",
          with([](GcsReadings& readings) { readings.libraryFeatures = Marked >> 1; }),
          ShadowStackEnforcement::Off,
          ShadowStackRequirement::Library },
        { "on GCS: glibc.cpu.aarch64_gcs=1, every object marked",
          with([](GcsReadings& readings) { readings.kernelStatus = LinuxShadowStackEnable; }),
          ShadowStackEnforcement::Enforced,
          std::nullopt },
        { "on GCS, with another status bit (PR_SHADOW_STACK_WRITE)",
          with([](GcsReadings& readings) { readings.kernelStatus = LinuxShadowStackEnable | 2U; }),
          ShadowStackEnforcement::Enforced,
          std::nullopt },
        { "a status of other bits alone is not GCS",
          with([](GcsReadings& readings) { readings.kernelStatus = uint64_t { 2 }; }),
          ShadowStackEnforcement::Off,
          std::nullopt },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.shape);
        auto const status = isoline::platform::gcsStatusOf(row.readings);
        CHECK(status.enforcement() == row.enforcement);
        auto const enforceable = isoline::platform::enforceability(status);
        CHECK(enforceable.has_value() == !row.lacking.has_value());
        if (row.lacking.has_value() && !enforceable.has_value())
            CHECK(enforceable.error() == *row.lacking);
    }
}

TEST_CASE("ShadowStackStatus.readsTheGlibcVersion")
{
    using isoline::platform::glibcVersionOf;
    CHECK(glibcVersionOf("glibc 2.43") == std::pair { 2, 43 });
    CHECK(glibcVersionOf("glibc 2.39") == std::pair { 2, 39 });
    CHECK(glibcVersionOf("glibc 10.0") == std::pair { 10, 0 });
    for (auto const text: { std::string_view {},
                            std::string_view { "musl 1.2" },
                            std::string_view { "glibc 2" },
                            std::string_view { "glibc x.1" },
                            std::string_view { "glibc 2." },
                            std::string_view { "glibc 2,39" } })
    {
        CAPTURE(text);
        CHECK_FALSE(glibcVersionOf(text).has_value());
    }
}

TEST_CASE("ShadowStackStatus.findsTheCLibraryByItsSoname")
{
    // The C library's object as dl_iterate_phdr names it, by its soname, wherever it was loaded from; the
    // main program (an empty name), another library and a name merely starting with libc are not it.
    using isoline::platform::isCLibraryObject;
    for (auto const path: { std::string_view { "/lib64/libc.so.6" },
                            std::string_view { "/usr/lib/x86_64-linux-gnu/libc.so.6" },
                            std::string_view { "libc.so.6" },
                            std::string_view { "/opt/glibc-2.43/lib/libc.so.7" } })
    {
        CAPTURE(path);
        CHECK(isCLibraryObject(path));
    }
    for (auto const path: { std::string_view {},
                            std::string_view { "/lib64/libcrypt.so.2" },
                            std::string_view { "/lib64/libc.so" },
                            std::string_view { "/lib64/libc.so." },
                            std::string_view { "/lib64/ld-linux-x86-64.so.2" },
                            std::string_view { "/usr/lib/libc.so.6/libm.so.6" },
                            std::string_view { "/lib64/mylibc.so.6" } })
    {
        CAPTURE(path);
        CHECK_FALSE(isCLibraryObject(path));
    }
}

TEST_CASE("ShadowStackStatus.readsCpuInfoFlags")
{
    using isoline::platform::cpuInfoListsFlag;
    constexpr auto WithFlag =
        std::string_view { "processor\t: 0\nvendor_id\t: AuthenticAMD\n"
                           "flags\t\t: fpu vme shstk user_shstk ibt\n\nprocessor\t: 1\n" };
    CHECK(cpuInfoListsFlag(WithFlag, "user_shstk"));
    CHECK(cpuInfoListsFlag(WithFlag, "ibt"));
    // A whole word only, and only on a flags line: the processor's shstk without the kernel's user_shstk.
    constexpr auto Without =
        std::string_view { "processor\t: 0\nflags\t\t: fpu shstk ibt\nbugs\t\t: user_shstk\n" };
    CHECK_FALSE(cpuInfoListsFlag(Without, "user_shstk"));
    CHECK_FALSE(cpuInfoListsFlag(Without, "shs"));
    CHECK_FALSE(cpuInfoListsFlag("", "user_shstk"));
    // Lines without a key are passed over.
    CHECK(cpuInfoListsFlag("\n\nno key here\nflags\t: user_shstk\n", "user_shstk"));
    // The first processor's line decides.
    CHECK_FALSE(cpuInfoListsFlag("flags\t: fpu\nflags\t: user_shstk\n", "user_shstk"));
}

TEST_CASE("ShadowStackStatus.systemAnswersConsistently")
{
    // This system's status: a process on a shadow stack runs on a runner that can enforce one.
    auto const status = isoline::platform::makeSystemShadowStackStatus();
    REQUIRE(status != nullptr);
    if (status->enforcement() == ShadowStackEnforcement::Enforced)
        CHECK(isoline::platform::enforceability(*status).has_value());
    else
        SUCCEED("this process runs without a shadow stack");
}
