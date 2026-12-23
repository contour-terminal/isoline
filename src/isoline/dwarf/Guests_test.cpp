// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>

using namespace isoline::dwarf;

namespace
{

/// How many entries llvm-dwarfdump found in each unit of a guest: the numbers behind "entries" in its record.
[[nodiscard]] std::vector<std::size_t> recordedEntries(std::string_view guest)
{
    constexpr auto Key = std::string_view { "\"entries\":" };
    auto const record = testing::readGuestFile(std::string { guest } + ".dwarfdump.json");
    auto counts = std::vector<std::size_t> {};
    auto rest = std::string_view { record };
    while (true)
    {
        auto const place = rest.find(Key);
        if (place == std::string_view::npos)
            return counts;
        rest.remove_prefix(place + Key.size());
        auto count = std::size_t { 0 };
        std::from_chars(rest.data(), rest.data() + rest.size(), count);
        counts.push_back(count);
    }
}

/// Why @p attribute gives no value of any kind; nothing if it gives one.
[[nodiscard]] std::optional<Error> problemOf(Attribute const& attribute)
{
    if (attribute.asUnsigned().has_value() || attribute.asString().has_value()
        || attribute.asAddress().has_value() || attribute.asReference().has_value()
        || attribute.asExpression().has_value() || attribute.asBytes().has_value()
        || attribute.asFlag().has_value() || attribute.asOffset().has_value())
        return std::nullopt;
    auto const number = attribute.asSigned();
    return number.has_value() ? std::nullopt : std::optional { number.error() };
}

/// Walks a unit by next().
/// @return How many entries it has (REQUIRE: each can be read, with every attribute).
[[nodiscard]] std::size_t walk(Unit const& unit)
{
    auto count = std::size_t { 0 };
    auto const root = unit.root();
    REQUIRE(root.has_value());
    auto entry = std::optional { *root };
    while (entry.has_value())
    {
        ++count;
        auto attributes = entry->attributes();
        while (true)
        {
            auto const attribute = attributes.next();
            if (!attribute.has_value())
                FAIL("entry " << entry->offset() << ": " << describe(attribute.error()));
            if (!attribute->has_value())
                break;
            if (auto const problem = problemOf(**attribute); problem.has_value())
                FAIL("entry " << entry->offset() << ": " << describe(*problem));
        }
        auto const next = entry->next();
        if (!next.has_value())
            FAIL("behind entry " << entry->offset() << ": " << describe(next.error()));
        entry = *next;
    }
    return count;
}

} // namespace

TEST_CASE("DwarfGuests.everyEntryIsReadAsLlvmReadsIt", "[dwarf]")
{
    for (auto const& name: testing::guestNames())
    {
        INFO(name);
        auto const module = testing::readGuestFile(name + ".wasm");
        auto const info = DebugInfo::of(testing::sectionsOf(module));
        REQUIRE(info.has_value());
        auto counts = std::vector<std::size_t> {};
        std::ranges::transform(info->units(), std::back_inserter(counts), walk);
        CHECK(counts == recordedEntries(name));
    }
}
