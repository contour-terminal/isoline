// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/dwarf/testing/ReadEverything.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/ReadEverything.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

// The debug guests with damaged debug information: sections cut short, and bytes and bits changed, always the
// same ones. Whatever is in them, everything that can be asked has an answer. The fuzz targets go further
// (tests/fuzz/DebugFuzzTargets.hpp).

using namespace isoline::symbols;
using isoline::dwarf::SectionCount;
using isoline::dwarf::Sections;

namespace
{

/// The debug sections of a guest, to be changed.
class Damaged
{
  public:
    explicit Damaged(Sections const& sections)
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, SectionCount))
            _bytes[index].assign(sections.bytes[index].begin(), sections.bytes[index].end());
    }

    /// Makes one change.
    /// @param random Says which.
    void change(std::mt19937& random)
    {
        // std::uniform_int_distribution gives other numbers with each library.
        auto const below = [&random](std::size_t bound) {
            return static_cast<std::size_t>(random() % bound);
        };
        auto chosen = below(SectionCount);
        while (_bytes[chosen].empty())
            chosen = (chosen + 1) % SectionCount;
        auto& section = _bytes[chosen];
        auto& byte = section[below(section.size())];
        switch (below(6))
        {
            case 0: section.resize(below(section.size())); break;
            case 1: byte = std::byte { 0xff }; break;
            case 2: byte = std::byte { 0 }; break;
            case 3: byte = std::byte { 0x80 }; break;
            case 4: byte ^= static_cast<std::byte>(1U << below(8)); break;
            default: byte = static_cast<std::byte>(below(256)); break;
        }
    }

    [[nodiscard]] Sections sections() const
    {
        auto result = Sections {};
        for (auto const index: std::views::iota(std::size_t { 0 }, SectionCount))
            result.bytes[index] = _bytes[index];
        return result;
    }

  private:
    std::array<std::vector<std::byte>, SectionCount> _bytes;
};

} // namespace

TEST_CASE("MutatedGuests.everyQuestionHasAnAnswer")
{
    auto changes = 0;
    auto opened = 0;
    auto told = testing::WhatWasTold {};
    for (auto const& guest: isoline::dwarf::testing::guestNames())
    {
        CAPTURE(guest);
        auto const module = isoline::dwarf::testing::readGuestFile(guest + ".wasm");
        auto const whole = isoline::dwarf::testing::sectionsOf(module);
        auto const map = testing::guestMap(guest);
        // The guest as it is answers, and its reader reads.
        auto const effort = testing::Effort { .files = 2, .places = 3 };
        auto const wholeTold = testing::readEverything(map, whole, {}, effort);
        INFO((wholeTold.has_value() ? std::string {} : wholeTold.error()));
        CHECK(wholeTold.value_or(testing::WhatWasTold {}).answers > 50);
        auto const read = isoline::dwarf::testing::readEverything(whole);
        REQUIRE(read.has_value());
        CHECK(read->entries > 10);
        CHECK(read->rows > 20);
        CHECK(read->expressions > 5);

        // One damaged copy of the largest takes as long as forty of the others.
        auto const isLargest = guest == "containers-o0-v4";
        // The small one with containers shows them in several memories.
        auto const memories = guest == "library-o0-v4" ? 8U : 1U;
        auto changesHere = 0;
        auto seed = uint32_t { 0 };
        while (changesHere < (isLargest ? 8 : 134))
        {
            ++seed;
            CAPTURE(seed);
            auto random = std::mt19937 { seed };
            auto damaged = Damaged { whole };
            for ([[maybe_unused]] auto const each: std::views::iota(0U, 1 + (random() % 4)))
            {
                damaged.change(random);
                ++changesHere;
            }
            auto options = SymbolOptions {};
            // The limits are to be met as well.
            if (seed % 7 == 3)
                options.memoryBudget = uint64_t { 1 } << (10U + (random() % 12));
            if (seed % 5 == 2)
                options.readBudget = uint64_t { 1 } << (4U + (random() % 16));
            auto const sections = damaged.sections();
            auto const isWhole = seed % 4 == 0;
            auto const answers = testing::readEverything(map,
                                                         sections,
                                                         options,
                                                         { .files = effort.files,
                                                           .places = memories > 1 ? 2 : effort.places,
                                                           .functions = isWhole ? effort.functions : 0,
                                                           .seed = seed,
                                                           .memories = memories });
            INFO((answers.has_value() ? std::string {} : answers.error()));
            CHECK(answers.has_value());
            auto const own = answers.value_or(testing::WhatWasTold {});
            opened += own.answers > 0 ? 1 : 0;
            told += own;
            // Reading all entries takes as long as the rest.
            if (isWhole)
            {
                auto const again = isoline::dwarf::testing::readEverything(sections);
                INFO((again.has_value() ? std::string {} : again.error()));
                CHECK(again.has_value());
            }
        }
        changes += changesHere;
    }
    CHECK(changes >= 2000);
    CHECK(opened > 500);
    // The memory leads to containers, and to every end that a walk over them has but one.
    CAPTURE(told.answers, told.containers, told.ends);
    CHECK(told.containers > 100);
    for (auto const& row: WalkEndTable)
        if (row.end != WalkEnd::StepLimit)
        {
            CAPTURE(std::to_underlying(row.end));
            CHECK(told.ends[static_cast<std::size_t>(std::to_underlying(row.end))] > 0);
        }
}

TEST_CASE("MutatedGuests.aWalkThatGoesOnForTooLongIsStopped")
{
    auto const module = isoline::dwarf::testing::readGuestFile("library-o0-v4.wasm");
    auto const map = testing::guestMap("library-o0-v4");
    auto const told = testing::readEverything(map,
                                              isoline::dwarf::testing::sectionsOf(module),
                                              {},
                                              { .files = 0,
                                                .places = 2,
                                                .functions = 0,
                                                .memory = testing::MadeUpMemory::LongChain,
                                                .memories = 4 });
    INFO((told.has_value() ? std::string {} : told.error()));
    REQUIRE(told.has_value());
    CAPTURE(told->containers, told->ends);
    CHECK(told->ends[static_cast<std::size_t>(std::to_underlying(WalkEnd::StepLimit))] > 0);
}
