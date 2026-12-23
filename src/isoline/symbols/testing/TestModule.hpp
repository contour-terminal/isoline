// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

// Modules and debug information for the tests of isoline::symbols: the debug guests, and made-up ones.

namespace isoline::symbols::testing
{

/// The code of a module (REQUIRE: it loads).
[[nodiscard]] debug::CodeMap codeMapOf(std::span<std::byte const> module);

/// The code of the debug guest @p name (tests/debug-guests/).
[[nodiscard]] debug::CodeMap guestMap(std::string_view name);

/// The line of @p file, a source of the guests, that has @p text, counted from 1 (REQUIRE: one has).
[[nodiscard]] uint32_t lineWith(std::string_view file, std::string_view text);

/// A module of functions without parameters, results and locals, all of type 0. It has a tag and a table too.
/// @param bodies The instructions of each, without the `end`.
/// @param customs Custom sections to append: their names and bytes.
/// @return Its bytes.
[[nodiscard]] std::vector<std::byte> moduleOf(
    std::span<std::vector<uint8_t> const> bodies,
    std::initializer_list<std::pair<std::string_view, std::vector<std::byte>>> customs = {});

/// The address, as DWARF counts it, of a byte of a function's body.
/// @param map The module's code.
/// @param function The function.
/// @param byte The byte: 0 for the count of locals, 1 for the first instruction where there are none.
/// @return The address.
[[nodiscard]] uint64_t addressOf(debug::CodeMap const& map, uint32_t function, uint32_t byte);

/// The bytes of the program of a line table, row by row.
class LineProgram
{
  public:
    /// Appends a row; without a column it is not known.
    LineProgram& row(
        uint64_t address, uint32_t file, uint32_t line, dwarf::LineFlags flags, uint32_t column = 0);

    /// Ends the sequence.
    LineProgram& end(uint64_t address);

    /// The bytes.
    [[nodiscard]] dwarf::testing::Bytes const& bytes() const noexcept { return _bytes; }

  private:
    /// Sets the address.
    void address(uint64_t address);

    dwarf::testing::Bytes _bytes;
    int64_t _line = 1;
    dwarf::LineFlags _statement = dwarf::LineFlags::IsStatement;
};

/// Appends a line table of version 4 to .debug_line.
/// @param builder The sections.
/// @param files The names of its files, number 1 first.
/// @param program The rows.
/// @param directory The number of the directory of every file. There is none but 0, the compilation's.
/// @return Its offset: DW_AT_stmt_list.
uint32_t lineTable(dwarf::testing::SectionBuilder& builder,
                   std::span<std::string_view const> files,
                   LineProgram const& program,
                   uint32_t directory = 0);

} // namespace isoline::symbols::testing
