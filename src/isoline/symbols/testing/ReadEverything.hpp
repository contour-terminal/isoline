// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <string>

#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/MadeUpGuest.hpp>

// Asks a source everything a debugger's client can ask, where its debug information may be damaged: for the
// fuzz targets and the test of mutated guests. It needs no test framework.

namespace isoline::symbols::testing
{

/// How much readEverything() asks.
struct Effort
{
    std::size_t files = 8;   ///< Files whose lines are asked for.
    std::size_t places = 48; ///< Instructions, from all over the module.
    /// Functions looked for by their names. The first one makes the source read all entries.
    std::size_t functions = 6;
    uint32_t seed = 0; ///< Which instructions, and what the memory of the guest holds.
    MadeUpMemory memory = MadeUpMemory::Varied; ///< What the memory of the guest is like.
    /// How many such guests, behind each other, the variables are asked with. Names, numbers, strings and
    /// single children are asked for in turn: each guest is asked for a share of the values.
    uint32_t memories = 1;
};

/// What readEverything() was told.
struct WhatWasTold
{
    uint64_t answers = 0;    ///< How many answers there were; 0 if the debug information could not be opened.
    uint64_t names = 0;      ///< Names that were looked up and have a value.
    uint64_t results = 0;    ///< Expressions that have one.
    uint64_t containers = 0; ///< Values shown by their size and elements, with one element at least.
    std::array<uint64_t, WalkEndTable.size()> ends {}; ///< Pages of children, by their WalkEnd.

    /// Values that a variant of the built-in rules showed, by the line it begins in.
    std::map<uint32_t, uint64_t> variants {};

    /// Adds what another call was told.
    WhatWasTold& operator+=(WhatWasTold const& other);
};

/// Opens debug information for a module, and asks for its files, lines and functions, and at some
/// instructions for the stack, the steps, and the variables with what they lead to, each of which is written
/// to, too. The variables are also looked up by their names, as are names that may not be there, and an
/// expression is evaluated. It checks what each answer must be, whatever the debug information holds: places
/// are stops, texts UTF-8, one page of children goes on where the other ends, what was written reads back,
/// and the source keeps no more memory than it may.
/// @param map The module's code.
/// @param sections The debug information, of any content. It must not change meanwhile.
/// @param options How to read it.
/// @param effort How much to ask.
/// @return What it was told; or what an answer said that cannot be.
[[nodiscard]] std::expected<WhatWasTold, std::string> readEverything(debug::CodeMap const& map,
                                                                     dwarf::Sections const& sections,
                                                                     SymbolOptions const& options,
                                                                     Effort const& effort);

} // namespace isoline::symbols::testing
