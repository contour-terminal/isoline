// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

namespace isoline::symbols::testing
{

/// Places of breakpoints: each a function and a byte of its body.
using Places = std::vector<std::pair<uint32_t, uint32_t>>;

/// The answer of DwarfSymbols::placesOf() for one line.
[[nodiscard]] inline std::expected<BreakpointPlaces, SymbolError> placesOf(ISymbolSource& symbols,
                                                                           std::string_view path,
                                                                           uint32_t line)
{
    auto const answers = symbols.placesOf(path, std::span { &line, 1 });
    REQUIRE(answers.size() == 1);
    return answers.front();
}

/// Where the places of an answer are, without their positions.
[[nodiscard]] inline std::vector<debug::CodeLocation> locationsOf(BreakpointPlaces const& places)
{
    auto locations = std::vector<debug::CodeLocation> {};
    for (auto const& place: places.places)
        locations.push_back(place.location);
    return locations;
}

/// A body of @p count instructions of one byte each, its `end` not counted.
[[nodiscard]] inline std::vector<uint8_t> nops(std::size_t count)
{
    return std::vector<uint8_t>(count, 0x01);
}

/// Debug information with one unit a line table, of made-up modules.
class MadeUp
{
  public:
    /// A module with these bodies.
    explicit MadeUp(std::vector<std::vector<uint8_t>> const& bodies): _map { codeMapOf(moduleOf(bodies)) }
    {
        _builder.abbreviation(1,
                              dwarf::Tag::CompileUnit,
                              dwarf::HasChildren::Yes,
                              { { .name = dwarf::At::StmtList, .form = dwarf::Form::SecOffset },
                                { .name = dwarf::At::CompDir, .form = dwarf::Form::String } });
        _builder.abbreviation(2,
                              dwarf::Tag::InlinedSubroutine,
                              dwarf::HasChildren::Yes,
                              { { .name = dwarf::At::LowPc, .form = dwarf::Form::Addr },
                                { .name = dwarf::At::HighPc, .form = dwarf::Form::Data4 } });
        _builder.abbreviation(3, dwarf::Tag::CompileUnit, dwarf::HasChildren::No);
        _builder.abbreviation(4,
                              dwarf::Tag::CompileUnit,
                              dwarf::HasChildren::No,
                              { { .name = dwarf::At::StmtList, .form = dwarf::Form::SecOffset },
                                { .name = dwarf::At::CompDir, .form = dwarf::Form::String },
                                { .name = dwarf::At::LowPc, .form = dwarf::Form::Addr },
                                { .name = dwarf::At::HighPc, .form = dwarf::Form::Data4 } });
        _builder.abbreviation(5,
                              dwarf::Tag::Subprogram,
                              dwarf::HasChildren::Yes,
                              { { .name = dwarf::At::LowPc, .form = dwarf::Form::Addr },
                                { .name = dwarf::At::HighPc, .form = dwarf::Form::Data4 } });
    }

    /// The address of a byte of a body: 1 is its first instruction.
    [[nodiscard]] uint64_t at(uint32_t function, uint32_t byte) const
    {
        return addressOf(_map, function, byte);
    }

    /// Adds a unit with a line table of the files, number 1 first.
    /// @return Where the table is.
    uint32_t unit(std::initializer_list<std::string_view> files, LineProgram const& program)
    {
        auto const table = lineTable(_builder, files, program);
        unitWithTable(table);
        return table;
    }

    /// Adds a unit with the line table at @p table.
    void unitWithTable(uint32_t table) { openUnit(1, dwarf::testing::Bytes {}.u32(table).string("/work")); }

    /// Adds a unit with a line table, whose root names the code from @p begin to @p end.
    void unitOfCode(std::initializer_list<std::string_view> files,
                    LineProgram const& program,
                    uint64_t begin,
                    uint64_t end)
    {
        endUnit();
        auto const table = lineTable(_builder, files, program);
        _builder.unit({ .version = 4 });
        _builder.entry(4, dwarf::testing::Bytes {}.u32(table).string("/work").u32(begin).u32(end - begin));
    }

    /// Adds an inlined call to the last unit, with calls inlined in it.
    void inlined(uint64_t begin,
                 uint64_t end,
                 std::initializer_list<std::pair<uint64_t, uint64_t>> inner = {})
    {
        _builder.entry(2, dwarf::testing::Bytes {}.u32(begin).u32(end - begin));
        for (auto const& [innerBegin, innerEnd]: inner)
            inlined(innerBegin, innerEnd);
        _builder.endChildren();
    }

    /// Adds the entry of a function to the last unit, with inlined calls in it.
    void functionWith(uint32_t function, std::initializer_list<std::pair<uint64_t, uint64_t>> calls = {})
    {
        auto const body = _map.bodyOf(function).value();
        _builder.entry(5, dwarf::testing::Bytes {}.u32(at(function, 0)).u32(body.end - body.begin));
        for (auto const& [begin, end]: calls)
            inlined(begin, end);
        _builder.endChildren();
    }

    /// The sections (until more is added).
    [[nodiscard]] dwarf::Sections sections()
    {
        endUnit();
        return _builder.sections();
    }

    [[nodiscard]] dwarf::testing::SectionBuilder& builder() noexcept { return _builder; }
    [[nodiscard]] debug::CodeMap const& map() const noexcept { return _map; }

    /// Ends the last unit's children.
    void endUnit()
    {
        if (_isOpen)
            _builder.endChildren();
        _isOpen = false;
    }

    /// The source (REQUIRE: it opens). This must outlive it.
    [[nodiscard]] std::unique_ptr<DwarfSymbols> open(SymbolOptions options = {})
    {
        auto symbols = DwarfSymbols::createFrom(_map, sections(), std::move(options));
        REQUIRE(symbols.has_value());
        return *std::move(symbols);
    }

    /// The places of a line as pairs of a function and a byte of its body.
    [[nodiscard]] Places places(DwarfSymbols& symbols, std::string_view path, uint32_t line) const
    {
        auto const found = testing::placesOf(symbols, path, line);
        REQUIRE(found.has_value());
        auto pairs = Places {};
        for (auto const& place: found->places)
            pairs.emplace_back(place.location.function,
                               place.location.offset - _map.bodyOf(place.location.function).value().begin);
        return pairs;
    }

  protected:
    /// Begins a unit whose root, of abbreviation @p code, has children.
    void openUnit(uint32_t code, dwarf::testing::Bytes const& values)
    {
        endUnit();
        _builder.unit({ .version = 4 });
        _builder.entry(code, values);
        _isOpen = true;
    }

  private:
    debug::CodeMap _map;
    dwarf::testing::SectionBuilder _builder;
    bool _isOpen = false;
};

} // namespace isoline::symbols::testing
