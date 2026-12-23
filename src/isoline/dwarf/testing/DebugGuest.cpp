// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/testing/DebugGuest.hpp>

#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>

namespace isoline::dwarf::testing
{

namespace
{

    /// Where the guests lie.
    [[nodiscard]] std::filesystem::path guestDirectory()
    {
        return std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "debug-guests";
    }

    /// The value of @p read (REQUIRE: there is one).
    template <typename T>
    [[nodiscard]] T required(Expected<T> const& read)
    {
        REQUIRE(read.has_value());
        return *read;
    }

} // namespace

std::string readGuestFile(std::string_view name)
{
    auto const path = guestDirectory() / name;
    INFO(path.string());
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(text.has_value());
    return *text;
}

std::vector<std::string> guestNames()
{
    auto names = std::vector<std::string> {};
    for (auto const& file: std::filesystem::directory_iterator { guestDirectory() })
        if (file.path().extension() == ".wasm")
            names.push_back(file.path().stem().string());
    std::ranges::sort(names);
    REQUIRE(!names.empty());
    return names;
}

Sections sectionsOf(std::string_view module)
{
    // The magic number and the version.
    constexpr auto HeaderSize = std::size_t { 8 };
    auto counters = ReadCounters {};
    // Which section the reader names in an error does not matter here.
    auto reader = ByteReader { std::as_bytes(std::span { module }), SectionId::Info, counters, HeaderSize };
    auto sections = Sections {};
    while (!reader.atEnd())
    {
        auto const id = required(reader.readU8());
        auto content = required(reader.take(required(reader.readUleb())));
        // A custom section's is 0.
        if (id != 0)
            continue;
        auto const name = required(content.readBytes(required(content.readUleb())));
        auto const section =
            sectionOf(std::string_view { reinterpret_cast<char const*>(name.data()), name.size() });
        // Of two with one name the first counts, as Sections says.
        if (section.has_value() && sections[*section].empty())
            sections[*section] = required(content.readBytes(content.remaining()));
    }
    return sections;
}

} // namespace isoline::dwarf::testing
