// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>

using namespace isoline::dwarf;

namespace
{

/// What the record of a guest says about one unit.
struct UnitRecord
{
    uint64_t offset = 0;      ///< Its place in .debug_info.
    uint64_t version = 0;     ///< Its version.
    uint64_t addressSize = 0; ///< The bytes of an address.
    uint64_t entries = 0;     ///< Its entries, without the null ones.

    /// Compares two units.
    [[nodiscard]] bool operator==(UnitRecord const&) const noexcept = default;
};

/// The number behind @p key in @p object, a flat JSON object as scripts/build-debug-guests.py writes it
/// (REQUIRE: there is one).
[[nodiscard]] uint64_t numberOf(std::string_view object, std::string_view key)
{
    INFO(object);
    auto const place = object.find(key);
    REQUIRE(place != std::string_view::npos);
    auto const digits = object.substr(place + key.size());
    auto number = uint64_t { 0 };
    REQUIRE(std::from_chars(digits.data(), digits.data() + digits.size(), number).ec == std::errc {});
    return number;
}

/// The units in the record of the guest @p name, which is llvm-dwarfdump's word (REQUIRE: it has some).
[[nodiscard]] std::vector<UnitRecord> recordedUnits(std::string_view name)
{
    constexpr auto Key = std::string_view { "\"units\":[" };
    auto const record = testing::readGuestFile(std::string { name } + ".dwarfdump.json");
    auto rest = std::string_view { record };
    auto const begin = rest.find(Key);
    REQUIRE(begin != std::string_view::npos);
    rest.remove_prefix(begin + Key.size());
    // The objects in the list hold no list themselves.
    rest = rest.substr(0, rest.find(']'));
    auto units = std::vector<UnitRecord> {};
    for (auto end = rest.find('}'); end != std::string_view::npos; end = rest.find('}'))
    {
        auto const object = rest.substr(0, end);
        units.push_back({ .offset = numberOf(object, "\"offset\":"),
                          .version = numberOf(object, "\"version\":"),
                          .addressSize = numberOf(object, "\"addressSize\":"),
                          .entries = numberOf(object, "\"entries\":") });
        rest.remove_prefix(end + 1);
    }
    REQUIRE(!units.empty());
    return units;
}

/// Why @p attribute gives no value of any kind; nothing if it gives one.
[[nodiscard]] std::optional<Error> problemOf(Attribute const& attribute)
{
    if (attribute.asUnsigned().has_value() || attribute.asString().has_value()
        || attribute.asAddress().has_value() || attribute.asReference().has_value()
        || attribute.asExpression().has_value() || attribute.asBytes().has_value()
        || attribute.asFlag() != FlagState::NoFlag || attribute.asOffset().has_value())
        return std::nullopt;
    auto const number = attribute.asSigned();
    return number.has_value() ? std::nullopt : std::optional { number.error() };
}

/// Walks a unit by next().
/// @return How many entries it has (REQUIRE: each can be read, with every attribute).
[[nodiscard]] uint64_t walk(Unit const& unit)
{
    auto count = uint64_t { 0 };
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
        auto const next = entry->next(attributes);
        if (!next.has_value())
            FAIL("behind entry " << entry->offset() << ": " << describe(next.error()));
        entry = *next;
    }
    return count;
}

} // namespace

TEST_CASE("DwarfGuests.everyEntryIsReadAndCounted", "[dwarf]")
{
    for (auto const& name: testing::guestNames())
    {
        INFO(name);
        auto const module = testing::readGuestFile(name + ".wasm");
        auto const info = DebugInfo::of(testing::sectionsOf(module));
        REQUIRE(info.has_value());
        auto units = std::vector<UnitRecord> {};
        for (auto const& unit: info->units())
            units.push_back({ .offset = unit.offset(),
                              .version = unit.version(),
                              .addressSize = unit.addressSize(),
                              .entries = walk(unit) });
        CHECK(units == recordedUnits(name));
    }
}

TEST_CASE("DwarfGuests.aLineTableSaysWhatItKeeps", "[dwarf]")
{
    for (auto const& name: testing::guestNames())
    {
        INFO(name);
        auto const module = testing::readGuestFile(name + ".wasm");
        auto const info = DebugInfo::of(testing::sectionsOf(module));
        REQUIRE(info.has_value());
        for (auto const& unit: info->units())
        {
            auto const table = LineTable::of(unit);
            REQUIRE(table.has_value());
            auto const files = table->files().size() * sizeof(LineFile);
            CHECK(files > 0);
            CHECK(table->keptBytes() >= files);
            // The list may have grown by doubling.
            CHECK(table->keptBytes() <= 2 * files);
        }
    }
}

TEST_CASE("DwarfGuests.theFirstOfTwoSectionsCounts", "[dwarf]")
{
    auto const custom = [](std::string_view name, std::string_view content) {
        auto section = std::string { '\0', static_cast<char>(1 + name.size() + content.size()) };
        section += static_cast<char>(name.size());
        return section.append(name).append(content);
    };
    auto const module = std::string { "\0asm\1\0\0\0", 8 } + custom(".debug_str", "first")
                        + custom(".debug_line", "line") + custom("name", "other")
                        + custom(".debug_str", "second");
    auto const sections = testing::sectionsOf(module);
    CHECK(sections[SectionId::Str].size() == 5);
    CHECK(sections[SectionId::Line].size() == 4);
    CHECK(sections[SectionId::Info].empty());
}
