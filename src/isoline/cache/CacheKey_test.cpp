// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/KeyId.hpp>
#include <isoline/cache/detail/Hex.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/garbagecollection/CollectorTraits.hpp>
#include <isoline/interpreter/DispatchKind.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

using isoline::api::EngineIdentity;
using isoline::cache::BuildIdentity;
using isoline::cache::CacheKey;
using isoline::cache::CacheKeyHexDigits;
using isoline::cache::CoreModuleSource;
using isoline::cache::deriveKey;
using isoline::cache::EmbeddedCoreModuleSource;
using isoline::cache::hashModule;
using isoline::cache::KeyId;
using isoline::cache::parseCacheKey;
using isoline::cache::toHex;

namespace
{

/// @return A key whose bytes count up from @p first.
[[nodiscard]] CacheKey countingKey(unsigned first)
{
    auto key = CacheKey {};
    for (auto const [index, byte]: std::views::zip(std::views::iota(first), key.value))
        byte = static_cast<std::byte>(index);
    return key;
}

/// @return @p text's bytes.
[[nodiscard]] std::span<std::byte const> bytesOf(std::string_view text) noexcept
{
    return std::as_bytes(std::span { text.data(), text.size() });
}

/// A digest whose every byte is @p value.
[[nodiscard]] isoline::cache::Digest filledDigest(uint8_t value)
{
    auto digest = isoline::cache::Digest {};
    std::ranges::fill(digest, std::byte { value });
    return digest;
}

/// The key id 01 02 … 08.
[[nodiscard]] KeyId countingKeyId()
{
    auto keyId = KeyId {};
    for (auto const [index, byte]: std::views::zip(std::views::iota(1U), keyId))
        byte = static_cast<std::byte>(index);
    return keyId;
}

/// The identity every field row mutates: a compiled engine whose every field holds a value, so that each
/// row's change is a change.
[[nodiscard]] EngineIdentity baseIdentity()
{
    return isoline::api::identityOf(isoline::api::IdentityInputs {
        .engine = isoline::api::ExecutionEngine::Compiled,
        .features = isoline::FeatureSet::wasm3(),
        .target = { .architecture = isoline::compiler::machine::Architecture::X64,
                    .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV },
        .guardLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                        .guardBytes = uint64_t { 32 } << 20 },
    });
}

/// The key of @p identity, all else fixed.
[[nodiscard]] CacheKey keyOf(EngineIdentity const& identity)
{
    return deriveKey(countingKeyId(),
                     CoreModuleSource { .moduleHash = filledDigest(0x11) },
                     BuildIdentity { .value = filledDigest(0x22) },
                     identity);
}

/// One field row: what it changes of the base identity.
struct FieldRow
{
    std::string_view name;                    ///< For the report.
    void (*mutate)(EngineIdentity& identity); ///< The change.
};

/// A row per identity field, per compile limit, per target member and per layout member (spec §14 rule 4).
constexpr auto FieldRows = std::to_array<FieldRow>({
    { "engine", [](EngineIdentity& i) { i.engine = isoline::api::ExecutionEngine::Interpreter; } },
    { "mode", [](EngineIdentity& i) { i.mode = isoline::api::ExecutionMode::Deterministic; } },
    { "features", [](EngineIdentity& i) { i.features = isoline::FeatureSet::wasm2(); } },
    { "spectre", [](EngineIdentity& i) { i.spectre = isoline::compiler::SpectreGuard::Disabled; } },
    { "maxFunctionBodyUnits", [](EngineIdentity& i) { ++i.compileLimits.maxFunctionBodyUnits; } },
    { "maxFunctionInstructions", [](EngineIdentity& i) { ++i.compileLimits.maxFunctionInstructions; } },
    { "maxBlockParameters", [](EngineIdentity& i) { ++i.compileLimits.maxBlockParameters; } },
    { "maxTotalBlockParameters", [](EngineIdentity& i) { ++i.compileLimits.maxTotalBlockParameters; } },
    { "maxBranchArguments", [](EngineIdentity& i) { ++i.compileLimits.maxBranchArguments; } },
    { "maxPoolEntries", [](EngineIdentity& i) { --i.compileLimits.maxPoolEntries; } },
    { "maxLiveInEntries", [](EngineIdentity& i) { ++i.compileLimits.maxLiveInEntries; } },
    { "artifactBytesFloor", [](EngineIdentity& i) { ++i.compileLimits.artifactBytesFloor; } },
    { "artifactBytesCeiling", [](EngineIdentity& i) { ++i.compileLimits.artifactBytesCeiling; } },
    { "artifactBytesPerMemoryAccess",
      [](EngineIdentity& i) { ++i.compileLimits.artifactBytesPerMemoryAccess; } },
    { "maxExceptionEdges", [](EngineIdentity& i) { ++i.compileLimits.maxExceptionEdges; } },
    { "maxRootCells", [](EngineIdentity& i) { ++i.compileLimits.maxRootCells; } },
    { "maxStackMapSlots", [](EngineIdentity& i) { ++i.compileLimits.maxStackMapSlots; } },
    { "architecture",
      [](EngineIdentity& i) { i.target.architecture = isoline::compiler::machine::Architecture::Arm64; } },
    { "abi windows",
      [](EngineIdentity& i) { i.target.abi = isoline::compiler::machine::OperatingSystemAbi::Windows; } },
    { "abi apple",
      [](EngineIdentity& i) { i.target.abi = isoline::compiler::machine::OperatingSystemAbi::Apple; } },
    { "guard layout absent", [](EngineIdentity& i) { i.guardLayout = std::nullopt; } },
    { "reservation", [](EngineIdentity& i) { i.guardLayout->reservationBytes += 4096; } },
    { "guard", [](EngineIdentity& i) { i.guardLayout->guardBytes += 4096; } },
    { "dispatch", [](EngineIdentity& i) { i.dispatch = isoline::interpreter::Dispatch::Switch; } },
    { "observerPolls",
      [](EngineIdentity& i) { i.observerPolls = isoline::compiler::ObserverPolls::Emitted; } },
    { "speculationBarrier",
      [](EngineIdentity& i) { i.speculationBarrier = isoline::compiler::SpeculationBarrier::AfterClamp; } },
    { "rowContextEntry",
      [](EngineIdentity& i) { i.rowContextEntry = isoline::compiler::RowContextEntry::AlwaysLoaded; } },
    { "rootPolicy", [](EngineIdentity& i) { i.rootPolicy = isoline::compiler::RootPolicy::AbstractStack; } },
    { "collectorMoves",
      [](EngineIdentity& i) { i.collectorMoves = isoline::garbagecollection::MovesObjects::No; } },
    { "collectorBarrier",
      [](EngineIdentity& i) { i.collectorBarrier = isoline::garbagecollection::BarrierKind::Recording; } },
    { "objectLayoutVersion", [](EngineIdentity& i) { ++i.objectLayoutVersion; } },
    { "debugCode", [](EngineIdentity& i) { i.debugCode = isoline::runtime::DebugCode::Emitted; } },
});

} // namespace

TEST_CASE("CacheKey.hashModuleIsSha256")
{
    auto const digest = hashModule(bytesOf("abc"));
    auto hex = std::string {};
    isoline::cache::detail::appendLowerHex(hex, digest);
    CHECK(hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("CacheKey.toHexSpellsEveryByteInLowerCase")
{
    auto const hex = toHex(countingKey(0xE0));
    CHECK(hex.size() == CacheKeyHexDigits);
    CHECK(hex.starts_with("e0e1e2"));
    CHECK(hex.ends_with("fdfeff"));
    CHECK(std::ranges::none_of(hex, [](char digit) { return digit >= 'A' && digit <= 'F'; }));
}

TEST_CASE("CacheKey.parseIsTheInverseOfToHex")
{
    auto const key = countingKey(GENERATE(0U, 0x7FU, 0xF0U));
    auto const parsed = parseCacheKey(toHex(key));
    REQUIRE(parsed.has_value());
    CHECK(*parsed == key);
}

TEST_CASE("CacheKey.parseRefusesEveryOtherSpelling")
{
    auto const valid = toHex(countingKey(0xA0));
    auto upper = valid;
    std::ranges::transform(upper, upper.begin(), [](char digit) {
        return digit >= 'a' && digit <= 'f' ? static_cast<char>(digit - 'a' + 'A') : digit;
    });
    auto nonHex = valid;
    nonHex[CacheKeyHexDigits - 1] = 'g';
    auto const spelling = GENERATE_COPY(
        upper, valid.substr(1), valid + "0", nonHex, std::string {}, std::string(CacheKeyHexDigits, ' '));
    CAPTURE(spelling);
    CHECK_FALSE(parseCacheKey(spelling).has_value());
}

TEST_CASE("CacheKey.ordersByDigest")
{
    CHECK(countingKey(1) < countingKey(2));
    CHECK(countingKey(3) == countingKey(3));
}

TEST_CASE("CacheKey.everyIdentityFieldChangesTheKey")
{
    // Spec §14 rule 4: every field the code depends on is in the key, so two identities differing in any one
    // of them never share an entry.
    auto const base = baseIdentity();
    auto const baseKey = keyOf(base);
    SECTION("each field")
    {
        for (auto const& row: FieldRows)
        {
            CAPTURE(row.name);
            auto identity = base;
            row.mutate(identity);
            REQUIRE(identity != base);
            CHECK(keyOf(identity) != baseKey);
        }
    }
    SECTION("each CPU feature")
    {
        for (auto const index:
             std::views::iota(std::size_t { 0 }, isoline::compiler::machine::CpuFeatureCount))
        {
            CAPTURE(index);
            auto identity = base;
            identity.target.features =
                identity.target.features.with(static_cast<isoline::compiler::machine::CpuFeature>(index));
            CHECK(keyOf(identity) != baseKey);
        }
    }
    SECTION("each feature")
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, isoline::FeatureCount))
        {
            auto const feature = static_cast<isoline::Feature>(index);
            CAPTURE(index);
            auto identity = base;
            identity.features =
                base.features.has(feature) ? base.features.without(feature) : base.features.with(feature);
            CHECK(keyOf(identity) != baseKey);
        }
    }
}

TEST_CASE("CacheKey.flippingRootPolicyChangesKey")
{
    // P20 D6, §14 rule 4: the root policy decides a compile's spills and stack maps, so code compiled under
    // one is another entry than code compiled under the other. A compiled engine's identity takes its mode's
    // (Production keeps only live roots), and the key keys the policy itself, not only the mode.
    auto const production = baseIdentity();
    REQUIRE(production.rootPolicy == isoline::compiler::RootPolicy::Live);
    auto abstractStack = production;
    abstractStack.rootPolicy = isoline::compiler::RootPolicy::AbstractStack;
    CHECK(keyOf(abstractStack) != keyOf(production));

    auto deterministic = isoline::api::IdentityInputs { .engine = isoline::api::ExecutionEngine::Compiled,
                                                        .mode = isoline::api::ExecutionMode::Deterministic,
                                                        .features = isoline::FeatureSet::wasm3() };
    CHECK(isoline::api::identityOf(deterministic).rootPolicy == isoline::compiler::RootPolicy::AbstractStack);
}

TEST_CASE("CacheKey.flippingCollectorChangesKey")
{
    // P20 D4, §14 rule 4: what compiled code assumes of the collector (whether it moves objects, the barrier
    // its reference stores perform) and the object layout it bakes in are key rows: code made for another
    // collector or layout is another entry.
    auto const base = baseIdentity();
    REQUIRE(base.collectorMoves == isoline::garbagecollection::MovesObjects::Yes);
    REQUIRE(base.collectorBarrier == isoline::garbagecollection::BarrierKind::None);
    REQUIRE(base.objectLayoutVersion == isoline::garbagecollection::ObjectLayoutVersion);
    auto stays = base;
    stays.collectorMoves = isoline::garbagecollection::MovesObjects::No;
    auto recording = base;
    recording.collectorBarrier = isoline::garbagecollection::BarrierKind::Recording;
    auto relaid = base;
    ++relaid.objectLayoutVersion;
    auto const keys = std::set { keyOf(base), keyOf(stays), keyOf(recording), keyOf(relaid) };
    CHECK(keys.size() == 4);
    // The interpreters' code assumes none of it.
    auto const interpreted = isoline::api::identityOf(isoline::api::IdentityInputs {
        .engine = isoline::api::ExecutionEngine::Interpreter, .features = isoline::FeatureSet::wasm3() });
    CHECK(interpreted.objectLayoutVersion == 0);
    CHECK(interpreted.collectorMoves == isoline::garbagecollection::MovesObjects::No);
}

TEST_CASE("CacheKey.flippingFeaturesChangesKey")
{
    // P5b Decision D19, through the identity: a compiled engine's identity names its proposals' compiled
    // part (api::identityOf()), so the features P5b-a flips to Compiled reach the identity, and code compiled
    // with one of them is another entry than code compiled without. Before the flip both were one entry.
    for (auto const feature: { isoline::Feature::TailCall,
                               isoline::Feature::TypedFunctionReferences,
                               isoline::Feature::WideArithmetic })
    {
        CAPTURE(isoline::featureRow(feature).name);
        auto with = isoline::api::IdentityInputs {
            .engine = isoline::api::ExecutionEngine::Compiled,
            .features = isoline::FeatureSet::wasm2().with(feature).withPrerequisites()
        };
        auto without = with;
        without.features = isoline::FeatureSet::wasm2();
        auto const flipped = isoline::api::identityOf(with);
        CHECK(flipped.features.has(feature));
        CHECK(keyOf(flipped) != keyOf(isoline::api::identityOf(without)));
    }
}

TEST_CASE("CacheKey.observerPollsInKey")
{
    // P21 D10: code compiled with the observer-only poll sites is other code than code compiled without, and
    // a store with a poll observer refuses the latter (ObserverPollsMissing): the two never share an entry.
    auto omitted = baseIdentity();
    auto emitted = omitted;
    emitted.observerPolls = isoline::compiler::ObserverPolls::Emitted;
    REQUIRE(omitted.observerPolls == isoline::compiler::ObserverPolls::Omitted);
    CHECK(keyOf(emitted) != keyOf(omitted));
    // What identityOf() makes of the input: kept for the compiled engine, dropped for an interpreter, whose
    // code is the same either way.
    auto inputs = isoline::api::IdentityInputs { .engine = isoline::api::ExecutionEngine::Compiled,
                                                 .observerPolls = isoline::compiler::ObserverPolls::Emitted };
    CHECK(isoline::api::identityOf(inputs).observerPolls == isoline::compiler::ObserverPolls::Emitted);
    inputs.engine = isoline::api::ExecutionEngine::Interpreter;
    CHECK(isoline::api::identityOf(inputs).observerPolls == isoline::compiler::ObserverPolls::Omitted);
}

TEST_CASE("CacheKey.speculationBarrierInKey")
{
    // Ruling 2026-12-12 (arm64's clamp without csdb): arm64 code with a csdb after each Spectre clamp is
    // other code than code without, so an artifact built under one policy is never loaded under the other.
    auto none = baseIdentity();
    auto afterClamp = none;
    afterClamp.speculationBarrier = isoline::compiler::SpeculationBarrier::AfterClamp;
    REQUIRE(none.speculationBarrier == isoline::compiler::SpeculationBarrier::None);
    CHECK(afterClamp != none);
    CHECK(keyOf(afterClamp) != keyOf(none));
    // What identityOf() makes of the input: kept for the compiled engine, dropped for an interpreter, whose
    // code is the same either way.
    auto inputs = isoline::api::IdentityInputs { .engine = isoline::api::ExecutionEngine::Compiled,
                                                 .speculationBarrier =
                                                     isoline::compiler::SpeculationBarrier::AfterClamp };
    CHECK(isoline::api::identityOf(inputs).speculationBarrier
          == isoline::compiler::SpeculationBarrier::AfterClamp);
    inputs.engine = isoline::api::ExecutionEngine::Interpreter;
    CHECK(isoline::api::identityOf(inputs).speculationBarrier == isoline::compiler::SpeculationBarrier::None);
}

TEST_CASE("CacheKey.lseInKey")
{
    // P21 Task 17: arm64 code selects the LSE forms where the target has Lse and LL/SC loops where it has
    // not, so the CPU feature decides the code and is in the key.
    auto base = baseIdentity();
    base.target = { .architecture = isoline::compiler::machine::Architecture::Arm64,
                    .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV };
    auto withLse = base;
    withLse.target.features = base.target.features.with(isoline::compiler::machine::CpuFeature::Lse);
    CHECK(keyOf(withLse) != keyOf(base));
}

TEST_CASE("CacheKey.unreadCpuFeaturesOutOfKey")
{
    // A CPU feature no lowering reads (a LoweringUse::Unread row) changes no code, so identityOf() leaves it
    // out and the key with it (isoline#108): hosts that differ only in it share an entry. A feature a
    // lowering reads (BMI2; AVX2 since P5b Task 23's vector loads; AVX-512 F, VL, DQ, BW, VBMI, BITALG and
    // VNNI, and GFNI, since P5b Task 23b's rows; AVX-VNNI since its VEX dot rows, D23) is other code, and
    // another key. No x86-64 feature is unread since then.
    using isoline::compiler::machine::CpuFeature;
    auto const keyFor = [](isoline::compiler::machine::CpuFeatures features) {
        return keyOf(isoline::api::identityOf(isoline::api::IdentityInputs {
            .engine = isoline::api::ExecutionEngine::Compiled,
            .target = { .architecture = isoline::compiler::machine::Architecture::X64,
                        .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV,
                        .features = features } }));
    };
    auto const plain = isoline::compiler::machine::CpuFeatures {}.with(CpuFeature::Sse41);
    for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
        if (row.architecture == isoline::compiler::machine::Architecture::X64 && !plain.contains(row.feature))
        {
            CAPTURE(row.name);
            CHECK((keyFor(plain.with(row.feature)) == keyFor(plain))
                  == (row.use == isoline::compiler::machine::LoweringUse::Unread));
        }
    auto const wide = plain.with(CpuFeature::AvxVnni);
    CHECK(keyFor(wide) != keyFor(plain));
    CHECK(keyFor(plain.with(CpuFeature::Bmi2)) != keyFor(plain));
    CHECK(keyFor(plain.with(CpuFeature::Avx2)) != keyFor(plain));
    for (auto const feature: { CpuFeature::Avx512F,
                               CpuFeature::Avx512Vl,
                               CpuFeature::Avx512Dq,
                               CpuFeature::Avx512Bitalg,
                               CpuFeature::Avx512Bw,
                               CpuFeature::Avx512Vbmi,
                               CpuFeature::Avx512Vnni,
                               CpuFeature::Gfni })
    {
        CAPTURE(std::to_underlying(feature));
        CHECK(keyFor(plain.with(feature)) != keyFor(plain));
    }
    // AVX selects the VEX rows of x86-64's vector code (P5b Task 22), so it keys the artifact.
    CHECK(keyFor(plain.with(CpuFeature::Avx)) != keyFor(plain));
}

TEST_CASE("CacheKey.avx512FeaturesChangeTheKey")
{
    // D25: an identity's target features are hashed whole, so P5b's AVX-512 rows take part in the key with no
    // format change. Code that names any of them (as an identity does once a selection row reads it) is
    // another entry than code without it, and than code naming another; so are the two AVX-512 tiers.
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::CpuFeatures;
    auto const base = baseIdentity();
    auto keys = std::set<CacheKey> { keyOf(base) };
    for (auto const feature: { CpuFeature::Avx512F,
                               CpuFeature::Avx512Bw,
                               CpuFeature::Avx512Vl,
                               CpuFeature::Avx512Dq,
                               CpuFeature::Avx512Vbmi,
                               CpuFeature::Avx512Bitalg,
                               CpuFeature::Avx512Vnni })
    {
        CAPTURE(std::to_underlying(feature));
        auto identity = base;
        identity.target.features = identity.target.features.with(feature);
        CHECK(keys.insert(keyOf(identity)).second);
    }
    auto const avx512 = CpuFeatures {}
                            .with(CpuFeature::Avx512F)
                            .with(CpuFeature::Avx512Vl)
                            .with(CpuFeature::Avx512Bw)
                            .with(CpuFeature::Avx512Dq);
    auto tier = base;
    tier.target.features = avx512;
    auto full = base;
    full.target.features =
        avx512.with(CpuFeature::Avx512Vbmi).with(CpuFeature::Avx512Bitalg).with(CpuFeature::Avx512Vnni);
    CHECK(keys.insert(keyOf(tier)).second);
    CHECK(keys.insert(keyOf(full)).second);
}

TEST_CASE("CacheKey.cpuFeaturesChangeTheKey")
{
    // P5b Task 28 (D19, D25): an artifact is keyed by the CPU features its code was selected for. Every row
    // of CpuFeatureTable a lowering reads is a key of its own, alone and on top of all the others of its
    // architecture, through identityOf() as an engine derives it; every one it does not read keys nothing.
    using isoline::compiler::machine::CpuFeatures;
    using isoline::compiler::machine::CpuFeatureTable;
    using isoline::compiler::machine::LoweringUse;
    for (auto const& row: CpuFeatureTable)
    {
        CAPTURE(row.name);
        auto const keyFor = [&](CpuFeatures features) {
            return keyOf(isoline::api::identityOf(isoline::api::IdentityInputs {
                .engine = isoline::api::ExecutionEngine::Compiled,
                .target = { .architecture = row.architecture,
                            .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV,
                            .features = features } }));
        };
        auto const alone = CpuFeatures {}.with(row.feature);
        auto const others = isoline::compiler::machine::featuresOf(row.architecture).without(alone);
        auto const changes = row.use == LoweringUse::Read;
        CHECK((keyFor(alone) != keyFor(CpuFeatures {})) == changes);
        CHECK((keyFor(others.with(row.feature)) != keyFor(others)) == changes);
    }
}

TEST_CASE("CacheKey.sourceBuildKindAndKeyIdChangeTheKey")
{
    auto const identity = baseIdentity();
    auto const keyId = countingKeyId();
    auto const hash = filledDigest(0x11);
    auto const build = BuildIdentity { .value = filledDigest(0x22) };
    auto const base = deriveKey(keyId, CoreModuleSource { .moduleHash = hash }, build, identity);
    auto otherKeyId = keyId;
    otherKeyId[0] ^= std::byte { 1 };
    auto const embeddedFirst =
        deriveKey(keyId, EmbeddedCoreModuleSource { .componentHash = hash, .ordinal = 0 }, build, identity);
    auto const keys = std::to_array<CacheKey>({
        deriveKey(keyId, CoreModuleSource { .moduleHash = filledDigest(0x12) }, build, identity),
        deriveKey(keyId,
                  CoreModuleSource { .moduleHash = hash },
                  BuildIdentity { .value = filledDigest(0x23) },
                  identity),
        embeddedFirst,
        deriveKey(keyId, EmbeddedCoreModuleSource { .componentHash = hash, .ordinal = 1 }, build, identity),
        deriveKey(otherKeyId, CoreModuleSource { .moduleHash = hash }, build, identity),
        deriveKey(keyId,
                  EmbeddedCoreModuleSource { .componentHash = filledDigest(0x13), .ordinal = 0 },
                  build,
                  identity),
    });
    for (auto const& key: keys)
        CHECK(key != base);
    CHECK(keys[2] != keys[3]);
    CHECK(keys[2] != keys[5]);
    CHECK(deriveKey(keyId, CoreModuleSource { .moduleHash = hash }, build, identity) == base);
}

TEST_CASE("CacheKey.isAKnownAnswer")
{
    // SHA-256("isoline-cache-key-v2" ‖ 01..08 ‖ 00 ‖ 32 × 00 ‖ list ‖ 32 × 22 ‖
    // encodeIdentity(EngineIdentity {})), where the list is its length and its imports, computed apart from
    // Isoline (Python's hashlib over the hand-written encoding of IdentityEncoding.isTheWrittenFormat). It
    // changes only with that format, and with the default identity: last with the context slot imports, v2
    // (#576).
    auto const key = deriveKey(countingKeyId(),
                               CoreModuleSource { .moduleHash = isoline::cache::Digest {} },
                               BuildIdentity { .value = filledDigest(0x22) },
                               EngineIdentity {});
    CHECK(toHex(key) == "350d071c868ca6543717425d7c1d9c264de03a694e1a50d273680a23358005ba");

    // 02 00 00 00, then 01 00 00 00 00 00 00 00 and 02 01 00 00 01 01 01 00.
    using enum isoline::runtime::ContextSlotDirection;
    using enum isoline::runtime::ContextSlotWidth;
    auto const listed = deriveKey(
        countingKeyId(),
        CoreModuleSource {
            .moduleHash = isoline::cache::Digest {},
            .contextSlots = { { .function = 1, .access = { .direction = Get, .width = Bits32, .slot = 0 } },
                              { .function = 258,
                                .access = { .direction = Set, .width = Bits64, .slot = 1 } } } },
        BuildIdentity { .value = filledDigest(0x22) },
        EngineIdentity {});
    CHECK(toHex(listed) == "7ea066c112b3bb0cfe10eadded995bd5abc1b526a806b58c1009cc83a011b2e0");
}

TEST_CASE("CacheKey.contextSlotsChangeTheKey")
{
    // The same bytes compiled for other context slot imports are other code: no two lists share an entry.
    using enum isoline::runtime::ContextSlotDirection;
    using enum isoline::runtime::ContextSlotWidth;
    using isoline::runtime::ContextSlotImport;
    auto const keyFor = [](std::vector<ContextSlotImport> list) {
        return deriveKey(
            countingKeyId(),
            CoreModuleSource { .moduleHash = filledDigest(0x11), .contextSlots = std::move(list) },
            BuildIdentity { .value = filledDigest(0x22) },
            baseIdentity());
    };
    auto const entry =
        ContextSlotImport { .function = 1, .access = { .direction = Get, .width = Bits32, .slot = 0 } };
    auto const changed = [&](auto const& change) {
        auto other = entry;
        change(other);
        return other;
    };
    auto const lists = std::vector<std::vector<ContextSlotImport>> {
        {},
        { entry },
        { changed([](auto& other) { other.function = 2; }) },
        { changed([](auto& other) { other.function = 257; }) },
        { changed([](auto& other) { other.function = uint32_t { 1 } << 24U; }) },
        { changed([](auto& other) { other.access.slot = 1; }) },
        { changed([](auto& other) { other.access.width = Bits64; }) },
        { changed([](auto& other) { other.access.direction = Set; }) },
        { entry, changed([](auto& other) { other.function = 2; }) },
    };
    auto keys = std::set<CacheKey> {};
    for (auto const& list: lists)
    {
        CHECK(keys.insert(keyFor(list)).second);
        CHECK(keyFor(list) == keyFor(list));
    }
}
