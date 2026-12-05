// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <ranges>
#include <span>
#include <vector>

#include "ObjectFuzzTargets.hpp"
#include <isoline/cache/Envelope.hpp>
#include <isoline/object/Payload.hpp>

using isoline::fuzz::objects::makeObjectFixture;
using isoline::fuzz::objects::objectModes;
using isoline::fuzz::objects::objectSeeds;
using isoline::fuzz::objects::runObject;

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
    REQUIRE(seeds.size() == 6);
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
        else
            CHECK(isoline::object::decodePayload(body, fixture.config, {}).has_value());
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
    // Mode 1 is a stub until Task 12 part B; it must still be a row, which part B fills in.
    auto const modes = objectModes();
    REQUIRE(modes.size() == 3);
    for (auto const [index, row]: core::views::enumerate(modes))
    {
        CHECK(static_cast<std::size_t>(row.mode) == static_cast<std::size_t>(index));
        CHECK(!row.name.empty());
        CHECK(row.run != nullptr);
    }
}
