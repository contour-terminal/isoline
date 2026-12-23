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
/// a place of the file, and have a message. What follows the 0 is a Wasm module with debug information, if
/// there is something: its variables are shown by the rules.
/// @param input The file, and maybe a 0 and a module.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runFormatterRules(std::span<std::byte const> input);

/// dwarf: takes the debug sections of a Wasm module, whatever else it holds, and reads every unit, entry,
/// attribute, line table, range and expression (isoline::dwarf::testing::readEverything()).
/// @param input The module, which need not be one: a section that reaches beyond the end ends there.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runDwarf(std::span<std::byte const> input);

/// symbols: loads @p input as a module, and asks for files, lines, functions, stacks, steps and variables of
/// its debug information (isoline::symbols::testing::readEverything()), sometimes under small limits. A
/// module that does not load is no finding: the load target is for that.
/// @param input The module.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runSymbols(std::span<std::byte const> input);

} // namespace isoline::fuzz::debug
