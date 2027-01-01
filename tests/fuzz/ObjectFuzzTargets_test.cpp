// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "ObjectFuzzTargets.hpp"
#include <isoline/api/Module.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/object/Payload.hpp>

using isoline::fuzz::objects::makeObjectFixture;
using isoline::fuzz::objects::objectModes;
using isoline::fuzz::objects::objectSeeds;
using isoline::fuzz::objects::PayloadStage;
using isoline::fuzz::objects::payloadStageOf;
using isoline::fuzz::objects::runObject;
using isoline::fuzz::objects::VerifyStage;
using isoline::fuzz::objects::verifyStageOf;

namespace
{

/// @return @p bytes with @p mode in front.
[[nodiscard]] std::vector<std::byte> withMode(std::byte mode, std::vector<std::byte> bytes)
{
    bytes.insert(bytes.begin(), mode);
    return bytes;
}

/// @param size How many positions there are.
/// @param step The distance between two sampled positions; positive.
/// @return The positions 0, step, 2 * step, ... below @p size (std::views::stride, which libc++ 22 lacks).
[[nodiscard]] auto everyNth(std::size_t size, std::size_t step)
{
    return std::views::iota(std::size_t { 0 }, (size + step - 1) / step)
           | std::views::transform([step](std::size_t position) { return position * step; });
}

} // namespace

TEST_CASE("ObjectFuzzTargets.everySeedIsRunWithNoFinding", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    auto const seeds = objectSeeds(fixture);
    // Per architecture and sample module a payload and an object; on a compiled host also the engine's
    // objects.
    REQUIRE(seeds.size() == (fixture.configs.size() * 3 * 2) + (fixture.engine ? 4 : 0));
    for (auto const& seed: seeds)
    {
        INFO(seed.name);
        auto const verdict = runObject(fixture, seed.bytes);
        CHECK(verdict.has_value());
    }
}

TEST_CASE("ObjectFuzzTargets.aSealedSeedVerifiesAndItsPayloadStillDecodes", "[fuzz][object]")
{
    // The seeds are not rejected at the first byte: every mutation below only has coverage worth fuzzing if
    // the unmutated seed reaches past verification and past decoding.
    auto const fixture = makeObjectFixture();
    for (auto const& seed: objectSeeds(fixture))
    {
        INFO(seed.name);
        auto const body = std::span { seed.bytes }.subspan(1);
        if (seed.name.starts_with("object-"))
            CHECK(isoline::cache::verifyObject(fixture.key, { body.begin(), body.end() }, {}).has_value());
        else if (seed.name.starts_with("payload-"))
            CHECK(std::ranges::any_of(fixture.configs, [&](auto const& config) {
                return isoline::object::decodePayload(body, config, {}).has_value();
            }));
    }
}

TEST_CASE("ObjectFuzzTargets.truncationsAndFlipsAreRefusedWithoutAFinding", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    for (auto const& seed: objectSeeds(fixture))
    {
        INFO(seed.name);
        for (auto const length: everyNth(seed.bytes.size(), 7))
            CHECK(runObject(fixture, std::span { seed.bytes }.first(length)).has_value());
        for (auto const index: everyNth(seed.bytes.size(), 5))
        {
            auto flipped = seed.bytes;
            flipped[index] ^= std::byte { 0x41 };
            CHECK(runObject(fixture, flipped).has_value());
        }
    }
}

TEST_CASE("ObjectFuzzTargets.emptyAndUnnamedModesDoNothing", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    CHECK(runObject(fixture, {}).has_value());
    CHECK(runObject(fixture, withMode(std::byte { 0xFF }, std::vector<std::byte>(64, std::byte { 7 })))
              .has_value());
}

TEST_CASE("ObjectFuzzTargets.everyModeIsOneRowAtItsValue", "[fuzz][object]")
{
    auto const modes = objectModes();
    REQUIRE(modes.size() == 3);
    for (auto const [index, row]: core::views::enumerate(modes))
    {
        CHECK(static_cast<std::size_t>(row.mode) == static_cast<std::size_t>(index));
        CHECK(!row.name.empty());
        CHECK(row.run != nullptr);
    }
}

namespace
{

using isoline::fuzz::objects::firstDifference;
using isoline::fuzz::objects::loadSpliced;
using isoline::fuzz::objects::LoadStage;
using isoline::fuzz::objects::reachedStructureCheck;

/// @return The mode-1 seed named @p name, without its mode byte.
[[nodiscard]] std::vector<std::byte> loadSeed(isoline::fuzz::objects::ObjectFixture const& fixture,
                                              std::string_view name)
{
    for (auto const& seed: objectSeeds(fixture))
        if (seed.name == name)
            return { seed.bytes.begin() + 1, seed.bytes.end() };
    FAIL("no seed named " << name);
    return {};
}

} // namespace

TEST_CASE("ObjectFuzzTargets.everyEngineSeedLoadsAndSealsItsCode", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    for (auto const name: { "load-0", "load-1", "load-2", "load-embedded" })
    {
        INFO(name);
        auto const sealsBefore = fixture.codeMemory->seals();
        auto const loaded = loadSpliced(fixture, loadSeed(fixture, name));
        REQUIRE(loaded.has_value());
        CHECK(loaded->stage == LoadStage::Loaded);
        CHECK(reachedStructureCheck(*loaded));
        CHECK(fixture.codeMemory->seals() > sealsBefore);
    }
}

TEST_CASE("ObjectFuzzTargets.anObjectOfAnotherIdentityLoadsOnceItsIdentityIsSpliced", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    auto foreign = fixture.engine->identity();
    foreign.spectre = foreign.spectre == isoline::compiler::SpectreGuard::Enabled
                          ? isoline::compiler::SpectreGuard::Disabled
                          : isoline::compiler::SpectreGuard::Enabled;
    auto const accepted = isoline::cache::acceptFromTrustedChannel(loadSeed(fixture, "load-0"), {});
    REQUIRE(accepted.has_value());
    auto const& view = accepted->view();
    auto const sealed = isoline::cache::sealObject(
        fixture.key,
        isoline::cache::ObjectContents { .source = view.source,
                                         .identity = foreign,
                                         .moduleBytes = view.moduleBytes,
                                         .payload = { view.payload.begin(), view.payload.end() } });
    // The engine refuses it as sealed ...
    auto const direct = fixture.engine->loadPrecompiled(sealed, isoline::api::CallerModuleBytes {});
    REQUIRE_FALSE(direct.has_value());
    CHECK(std::get<isoline::api::PrecompiledRefused>(direct.error()).reason
          == isoline::api::PrecompiledRefusal::IdentityMismatch);
    // ... and the target loads it, its identity being the engine's by then.
    auto const spliced = loadSpliced(fixture, sealed.bytes());
    REQUIRE(spliced.has_value());
    CHECK(spliced->stage == LoadStage::Loaded);
}

TEST_CASE("ObjectFuzzTargets.garbageIsNoObjectAndCorruptCodeIsRefusedWithoutSealing", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    auto const garbage = loadSpliced(fixture, std::vector<std::byte>(100, std::byte { 7 }));
    REQUIRE(garbage.has_value());
    CHECK(garbage->stage == LoadStage::NotAnObject);
    CHECK_FALSE(reachedStructureCheck(*garbage));

    // A byte of the code flipped after the payload's header: the envelope is as well-formed as ever, the
    // payload decodes, and the structure check or a later one has the say, never a seal.
    auto const seed = loadSeed(fixture, "load-0");
    auto const sealsBefore = fixture.codeMemory->seals();
    auto refusedAtStructure = std::size_t { 0 };
    auto loaded = std::size_t { 0 };
    for (auto const index: everyNth(seed.size(), 3))
    {
        auto flipped = seed;
        flipped[index] ^= std::byte { 0x01 };
        auto const result = loadSpliced(fixture, flipped);
        REQUIRE(result.has_value()); // No oracle broken, whatever the flip did.
        refusedAtStructure += result->stage == LoadStage::Refused && reachedStructureCheck(*result) ? 1 : 0;
        loaded += result->stage == LoadStage::Loaded ? 1 : 0;
    }
    CHECK(refusedAtStructure > 0);
    // Only loaded flips sealed, once each (one load per input).
    CHECK(fixture.codeMemory->seals() - sealsBefore >= loaded);
}

TEST_CASE("ObjectFuzzTargets.aCoreModuleWhoseHashDiffersFromItsBytesIsNoObject", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    auto seed = loadSeed(fixture, "load-0");
    // The hash the envelope's source names, flipped where it sits (sealObject() would not write such an
    // object, its source must match its module bytes, so the bytes are edited in place). The trusted channel
    // refuses it: a mutation of the module bytes alone never gets through, which is why the mutator
    // recomputes the hashes (theMutatorFixesTheModuleHashesUp...).
    auto const hash = isoline::cache::hashModule(fixture.moduleBytes);
    auto const found = std::ranges::search(seed, std::as_bytes(std::span { hash }));
    REQUIRE(!found.empty());
    seed[static_cast<std::size_t>(found.begin() - seed.begin())] ^= std::byte { 0xFF };
    auto const spliced = loadSpliced(fixture, seed);
    REQUIRE(spliced.has_value());
    CHECK(spliced->stage == LoadStage::NotAnObject);
}

namespace
{

using isoline::fuzz::objects::GrowthPeriod;
using isoline::fuzz::objects::mutateObjectInput;
using isoline::fuzz::objects::PlainMutationPeriod;

/// A deterministic stand-in for LLVMFuzzerMutate: flips the first byte it is given and appends a marker.
std::size_t flipAndMark(std::uint8_t* data, std::size_t size, std::size_t maxSize)
{
    if (size > 0)
        data[0] = static_cast<std::uint8_t>(data[0] ^ 0xFFU);
    if (size < maxSize)
        data[size++] = 0x5A;
    return size;
}

/// flipAndMark() under LLVMFuzzerMutate's precondition, whose breach ends libFuzzer: a buffer of no bytes at
/// all is never handed over.
std::size_t flipWhereThereIsRoom(std::uint8_t* data, std::size_t size, std::size_t maxSize)
{
    CHECK(maxSize > 0);
    return flipAndMark(data, size, maxSize);
}

/// @return @p seed behind its mode byte, in a buffer with room for @p spare more bytes.
[[nodiscard]] std::vector<std::uint8_t> inputOf(std::uint8_t mode,
                                                std::span<std::byte const> seed,
                                                std::size_t spare)
{
    auto buffer = std::vector<std::uint8_t>(seed.size() + 1 + spare, mode);
    auto const bytes = std::span { buffer };
    std::ranges::transform(seed, bytes.subspan(1, seed.size()).begin(), [](std::byte b) {
        return std::to_integer<std::uint8_t>(b);
    });
    std::ranges::fill(bytes.subspan(seed.size() + 1), std::uint8_t { 0 });
    return buffer;
}

} // namespace

TEST_CASE("ObjectFuzzTargets.aMutatedModeOneSeedIsStillAnEnvelopeWithAValidMac", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    auto const seed = loadSeed(fixture, "load-0");
    auto const original = isoline::cache::acceptFromTrustedChannel(seed, isoline::cache::ObjectLimits {});
    REQUIRE(original.has_value());
    auto const originalPayload =
        std::vector<std::byte> { original->view().payload.begin(), original->view().payload.end() };
    for (auto const nonPlain: { 1U, 2U, 7U, 15U, 17U })
    {
        INFO(nonPlain);
        REQUIRE(nonPlain % PlainMutationPeriod != 0);
        auto buffer = inputOf(1, seed, 64);
        auto const size =
            mutateObjectInput(fixture, buffer.data(), seed.size() + 1, buffer.size(), nonPlain, &flipAndMark);
        REQUIRE(size > 1);
        CHECK(buffer[0] == 1);
        auto const envelope = std::as_bytes(std::span { buffer }.subspan(1, size - 1));
        auto const verified =
            isoline::cache::verifyObject(fixture.key,
                                         std::vector<std::byte> { envelope.begin(), envelope.end() },
                                         isoline::cache::ObjectLimits {});
        REQUIRE(verified.has_value()); // the MAC holds
        CHECK(!std::ranges::equal(verified->view().payload,
                                  originalPayload)); // and it is the payload that changed
        auto const loaded = loadSpliced(fixture, envelope);
        REQUIRE(loaded.has_value());
        CHECK(loaded->stage != LoadStage::NotAnObject);
    }
}

TEST_CASE("ObjectFuzzTargets.theMutatorMutatesWholeForThePlainShareAndForOtherModes", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    auto const seed = fixture.engine ? loadSeed(fixture, "load-0") : std::vector<std::byte>(8);
    SECTION("the plain share of mode 1 flips the mode byte itself")
    {
        auto buffer = inputOf(1, seed, 4);
        auto const size = mutateObjectInput(
            fixture, buffer.data(), seed.size() + 1, buffer.size(), PlainMutationPeriod, &flipAndMark);
        CHECK(size == seed.size() + 2);
        CHECK(buffer[0] == 0xFE);
    }
    SECTION("other modes are mutated whole")
    {
        auto buffer = inputOf(2, seed, 4);
        auto const size =
            mutateObjectInput(fixture, buffer.data(), seed.size() + 1, buffer.size(), 1, &flipAndMark);
        CHECK(size == seed.size() + 2);
        CHECK(buffer[0] == 0xFD);
    }
    SECTION("a mode-1 input that is no envelope is mutated whole")
    {
        auto buffer = std::vector<std::uint8_t>(16, 0x33);
        buffer[0] = 1;
        auto const size = mutateObjectInput(fixture, buffer.data(), 8, buffer.size(), 1, &flipAndMark);
        CHECK(size == 9);
        CHECK(buffer[0] == 0xFE);
    }
}

namespace
{

/// A stand-in mutator that appends a custom section (id 0, name "abc") when it fits, which leaves a module
/// valid and a different module.
std::size_t appendCustomSection(std::uint8_t* data, std::size_t size, std::size_t maxSize)
{
    constexpr auto Section = std::array<std::uint8_t, 6> { 0x00, 0x04, 0x03, 'a', 'b', 'c' };
    if (size + Section.size() > maxSize)
        return size;
    std::ranges::copy(Section, data + size);
    return size + Section.size();
}

} // namespace

TEST_CASE("ObjectFuzzTargets.theMutatorFixesTheModuleHashesUpSoCodeLoadsAgainstAnotherModule",
          "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    auto const seed = loadSeed(fixture, "load-0");
    auto const original = isoline::cache::acceptFromTrustedChannel(seed, isoline::cache::ObjectLimits {});
    REQUIRE(original.has_value());
    auto const originalModule =
        std::vector<std::byte> { original->view().moduleBytes.begin(), original->view().moduleBytes.end() };
    auto const originalHash = isoline::cache::hashModule(originalModule);
    // A seed whose non-plain index selects the module mutation, and may grow it.
    constexpr auto ModuleSeed =
        ((isoline::fuzz::objects::ModuleMutationPeriod - 1) * PlainMutationPeriod) + 1;
    REQUIRE((ModuleSeed / PlainMutationPeriod) % isoline::fuzz::objects::ModuleMutationPeriod
            == isoline::fuzz::objects::ModuleMutationPeriod - 1);
    auto buffer = inputOf(1, seed, 64);
    auto const size = mutateObjectInput(
        fixture, buffer.data(), seed.size() + 1, buffer.size(), ModuleSeed, &appendCustomSection);
    REQUIRE(size > seed.size() + 1);
    auto const envelope = std::as_bytes(std::span { buffer }.subspan(1, size - 1));
    auto const accepted = isoline::cache::acceptFromTrustedChannel(
        std::vector<std::byte> { envelope.begin(), envelope.end() }, isoline::cache::ObjectLimits {});
    REQUIRE(accepted.has_value()); // the source names the new module
    auto const& view = accepted->view();
    CHECK(view.moduleBytes.size() == originalModule.size() + 6);
    auto const newHash = isoline::cache::hashModule({ view.moduleBytes.begin(), view.moduleBytes.end() });
    CHECK(newHash != originalHash);
    CHECK(std::get<isoline::cache::CoreModuleSource>(view.source).moduleHash == newHash);
    // The payload's module-hash section names it too, and no longer the module compiled from.
    CHECK_FALSE(std::ranges::search(view.payload, std::as_bytes(std::span { newHash })).empty());
    CHECK(std::ranges::search(view.payload, std::as_bytes(std::span { originalHash })).empty());
    // The code is the original's, the module another valid one: the loader gets past the hash and the
    // structure check against a module the code was not compiled from.
    auto const loaded = loadSpliced(fixture, envelope);
    REQUIRE(loaded.has_value());
    CHECK(loaded->stage == LoadStage::Loaded);
}

TEST_CASE("ObjectFuzzTargets.anInputNearTheSizeLimitIsNeverSealedPastIt", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    // An object of a shorter-encoding identity than the engine's, filled to the limit exactly: re-sealed for
    // the engine it overshoots the limit, where sealObject() would abort.
    auto const foreign = isoline::api::EngineIdentity {};
    auto const foreignBytes = isoline::cache::encodeIdentity(foreign).size();
    auto const engineBytes = isoline::cache::encodeIdentity(fixture.engine->identity()).size();
    REQUIRE(foreignBytes < engineBytes);
    auto const moduleHash = isoline::cache::hashModule(fixture.moduleBytes);
    auto const payloadBytes = isoline::fuzz::objects::MaxInputBytes - 1
                              - isoline::cache::EnvelopeOverheadBytes - foreignBytes
                              - fixture.moduleBytes.size();
    auto const sealed = isoline::cache::sealObject(
        fixture.key,
        isoline::cache::ObjectContents { .source = isoline::cache::CoreModuleSource { moduleHash },
                                         .identity = foreign,
                                         .moduleBytes = fixture.moduleBytes,
                                         .payload =
                                             std::vector<std::byte>(payloadBytes, std::byte { 0x11 }) },
        isoline::cache::ObjectLimits { .maxObjectBytes = isoline::fuzz::objects::MaxInputBytes - 1 });
    auto const envelope = std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() };
    REQUIRE(envelope.size() == isoline::fuzz::objects::MaxInputBytes - 1);

    SECTION("the loader target declines it as no object")
    {
        auto const loaded = loadSpliced(fixture, envelope);
        REQUIRE(loaded.has_value());
        CHECK(loaded->stage == LoadStage::NotAnObject);
    }
    SECTION("the mutator leaves it to a plain mutation, whichever kind it was after")
    {
        for (auto const seed:
             std::views::iota(1U, 4U * PlainMutationPeriod * isoline::fuzz::objects::ModuleMutationPeriod))
        {
            if (seed % PlainMutationPeriod == 0)
                continue;
            INFO(seed);
            auto buffer = inputOf(1, envelope, 1);
            auto const size = mutateObjectInput(
                fixture, buffer.data(), envelope.size() + 1, buffer.size(), seed, &flipAndMark);
            CHECK(size <= buffer.size());
            // The plain mutation it fell back to: flipAndMark flips the mode byte and appends one byte.
            CHECK(buffer[0] == 0xFE);
            CHECK(size == envelope.size() + 2);
        }
    }
}

TEST_CASE("ObjectFuzzTargets.theViewComparisonNamesTheFirstFieldThatDiffers", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    auto const seed = loadSeed(fixture, "load-0");
    auto const accepted = isoline::cache::acceptFromTrustedChannel(seed, isoline::cache::ObjectLimits {});
    REQUIRE(accepted.has_value());
    auto const base = accepted->view();
    CHECK(firstDifference(base, base).empty());
    auto const other = std::vector<std::byte>(base.payload.size() + 1, std::byte { 0x22 });
    SECTION("key")
    {
        auto changed = base;
        changed.key.value[0] ^= std::byte { 1 };
        CHECK(firstDifference(base, changed) == "key");
    }
    SECTION("key id")
    {
        auto changed = base;
        changed.keyId[0] ^= std::byte { 1 };
        CHECK(firstDifference(base, changed) == "key id");
    }
    SECTION("source")
    {
        auto changed = base;
        changed.source = isoline::cache::EmbeddedCoreModuleSource { .componentHash = {}, .ordinal = 0 };
        CHECK(firstDifference(base, changed) == "source");
    }
    SECTION("build identity")
    {
        auto changed = base;
        changed.build.value[0] ^= std::byte { 1 };
        CHECK(firstDifference(base, changed) == "build identity");
    }
    SECTION("identity")
    {
        auto changed = base;
        changed.identity = isoline::api::EngineIdentity {};
        CHECK(firstDifference(base, changed) == "identity");
    }
    SECTION("module bytes")
    {
        auto changed = base;
        changed.moduleBytes = other;
        CHECK(firstDifference(base, changed) == "module bytes");
    }
    SECTION("payload")
    {
        auto changed = base;
        changed.payload = other;
        CHECK(firstDifference(base, changed) == "payload");
    }
}

TEST_CASE("ObjectFuzzTargets.theSeedsReachTheStagesTheModesAreFor", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    auto verified = std::size_t { 0 };
    auto checked = std::size_t { 0 };
    for (auto const& seed: objectSeeds(fixture))
    {
        INFO(seed.name);
        auto const body = std::span { seed.bytes }.subspan(1);
        if (seed.name.starts_with("object-"))
        {
            auto const stage = verifyStageOf(fixture, body);
            REQUIRE(stage.has_value());
            CHECK(*stage == VerifyStage::Verified);
            verified += *stage == VerifyStage::Verified ? 1 : 0;
            auto flipped = std::vector<std::byte> { body.begin(), body.end() };
            flipped.back() ^= std::byte { 1 }; // the MAC's last byte
            auto const refused = verifyStageOf(fixture, flipped);
            REQUIRE(refused.has_value());
            CHECK(*refused == VerifyStage::Refused);
        }
        else if (seed.name.starts_with("payload-"))
        {
            auto const stage = payloadStageOf(fixture, body);
            REQUIRE(stage.has_value());
            CHECK(*stage != PayloadStage::Undecodable);
            // The first sample module is the one the fixture checks against.
            if (seed.name.ends_with("-0"))
            {
                CHECK(*stage == PayloadStage::StructureChecked);
                checked += *stage == PayloadStage::StructureChecked ? 1 : 0;
            }
        }
    }
    CHECK(verified == fixture.configs.size() * 3);
    CHECK(checked == fixture.configs.size());
    CHECK(payloadStageOf(fixture, {}).value() == PayloadStage::Undecodable);
}

TEST_CASE("ObjectFuzzTargets.theTwoLoadOverloadsAlternateWithTheInputsLastByte", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    auto seed = loadSeed(fixture, "load-0");
    // The last byte is the MAC's, which the trusted channel does not read: either parity is the same object.
    for (auto const& [bit, route]:
         { std::pair { std::byte { 0 }, isoline::fuzz::objects::LoadRoute::Verified },
           std::pair { std::byte { 1 }, isoline::fuzz::objects::LoadRoute::TrustedChannel } })
    {
        seed.back() = bit;
        auto const loaded = loadSpliced(fixture, seed);
        REQUIRE(loaded.has_value());
        CHECK(loaded->stage == LoadStage::Loaded);
        CHECK(loaded->route == route);
    }
}

TEST_CASE("ObjectFuzzTargets.aMutantThatWouldOutgrowTheCallersBufferIsMutatedPlainly", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    // Sealed under a shorter-encoding identity and handed over in a buffer with no room to spare: sealed for
    // the engine it is longer than the buffer.
    auto const accepted = isoline::cache::acceptFromTrustedChannel(loadSeed(fixture, "load-0"), {});
    REQUIRE(accepted.has_value());
    auto const& view = accepted->view();
    auto const sealed = isoline::cache::sealObject(
        fixture.key,
        isoline::cache::ObjectContents { .source = view.source,
                                         .identity = isoline::api::EngineIdentity {},
                                         .moduleBytes = view.moduleBytes,
                                         .payload = { view.payload.begin(), view.payload.end() } });
    REQUIRE(isoline::cache::encodeIdentity(isoline::api::EngineIdentity {}).size()
            < isoline::cache::encodeIdentity(fixture.engine->identity()).size());
    for (auto const seed: { 1U, 2U, 49U })
    {
        INFO(seed);
        auto buffer = inputOf(1, sealed.bytes(), 0);
        auto const size =
            mutateObjectInput(fixture, buffer.data(), buffer.size(), buffer.size(), seed, &flipAndMark);
        CHECK(size == buffer.size()); // flipAndMark has no room to append
        CHECK(buffer[0] == 0xFE);     // it is the plain mutation: the mode byte flipped
    }
}

TEST_CASE("ObjectFuzzTargets.theMutatorIsNeverHandedABufferOfNoBytes", "[fuzz][object]")
{
    auto const fixture = makeObjectFixture();
    if (!fixture.engine)
        SKIP("this host runs no compiled code");
    auto const accepted = isoline::cache::acceptFromTrustedChannel(loadSeed(fixture, "load-0"), {});
    REQUIRE(accepted.has_value());
    auto const& view = accepted->view();
    // Most mutations leave a section no room to grow, and then an empty one has nothing to mutate. Two
    // sections beside the module hash's id 1, the first empty: count; id, length; id, length, body. And a
    // payload of nothing.
    auto const payloads = std::array {
        std::vector { std::byte { 2 },
                      std::byte { 2 },
                      std::byte { 0 },
                      std::byte { 3 },
                      std::byte { 1 },
                      std::byte { 7 } },
        std::vector<std::byte> {},
    };
    for (auto const& payload: payloads)
    {
        auto const sealed = isoline::cache::sealObject(
            fixture.key,
            isoline::cache::ObjectContents { .source = view.source,
                                             .identity = fixture.engine->identity(),
                                             .moduleBytes = view.moduleBytes,
                                             .payload = payload });
        // Every section, with and without room to grow.
        for (auto const seed: std::views::iota(1U, PlainMutationPeriod * GrowthPeriod * 4))
        {
            INFO(payload.size() << " bytes of payload, seed " << seed);
            auto buffer = inputOf(1, sealed.bytes(), 8);
            auto const size = mutateObjectInput(fixture,
                                                buffer.data(),
                                                sealed.bytes().size() + 1,
                                                buffer.size(),
                                                seed,
                                                &flipWhereThereIsRoom);
            CHECK(size > 1);
            CHECK(size <= buffer.size());
            // The section that has bytes is mutated in the empty one's place.
            if (!payload.empty())
                CHECK(!std::ranges::equal(std::as_bytes(std::span { buffer }.subspan(1, size - 1)),
                                          sealed.bytes()));
        }
    }
}
