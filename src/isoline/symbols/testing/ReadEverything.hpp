// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>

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
};

/// Opens debug information for a module, and asks for its files, lines and functions, and at some
/// instructions for the stack, the steps, and the variables with what they lead to, each of which is written
/// to, too.
/// @param map The module's code.
/// @param sections The debug information, of any content. It must not change meanwhile.
/// @param options How to read it.
/// @param effort How much to ask.
/// @return How many answers there were, 0 if it could not be opened; or what an answer said that cannot be.
[[nodiscard]] std::expected<uint64_t, std::string> readEverything(debug::CodeMap const& map,
                                                                  dwarf::Sections const& sections,
                                                                  SymbolOptions const& options,
                                                                  Effort const& effort);

} // namespace isoline::symbols::testing
