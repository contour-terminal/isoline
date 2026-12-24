// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the fuzz targets of the debug information do with one input, as a library their executables share.
// Each is a function of the input alone, returning the finding it made, if any: a crash or a sanitizer report
// is a finding too, which the process reports itself.

#include <cstddef>
#include <expected>
#include <span>
#include <string>

namespace isoline::fuzz::debug
{

/// json: reads @p input as one JSON text. An error must be at a place of the text; a value must be read back
/// as it is from what json::write() makes of it.
/// @param input The text's bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runJson(std::span<std::byte const> input);

/// formatter_rules: reads @p input, up to its first byte 0, as a file of formatter rules. An error must be at
/// a place of the file, and have a message. What follows the 0, if something does, is an input of symbols:
/// its variables are shown by the rules.
/// @param input The file, and maybe a 0 and a module.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runFormatterRules(std::span<std::byte const> input);

/// dwarf: takes the debug sections of a Wasm module, whatever else it holds, and reads every unit, entry,
/// attribute, line table, range and expression (isoline::dwarf::testing::readEverything()).
/// @param input The module, which need not be one: a section that reaches beyond the end ends there.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runDwarf(std::span<std::byte const> input);

/// symbols: takes the debug sections as dwarf does, and asks for files, lines, functions, stacks, steps and
/// variables (isoline::symbols::testing::readEverything()), for some inputs under small limits.
///
/// The first 8 bytes choose. Where the first 4 are those of a Wasm module, the debug information is asked
/// about the code before it. If they are not, or that is no module, it is asked about the code of a debug
/// guest, whose number the first byte is. The other 4 are the seed of the questions and of the made-up guest;
/// where they are a module's, the variables are asked with a memory of each kind.
/// @param input The 8 bytes, and sections as in a module.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runSymbols(std::span<std::byte const> input);

} // namespace isoline::fuzz::debug
