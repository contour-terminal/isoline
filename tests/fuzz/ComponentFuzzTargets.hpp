// SPDX-License-Identifier: Apache-2.0
#pragma once

// What each component fuzz target does with one input, as a library its executables share: the decoder's
// (decode, encode back, validate with the fake core validator, plan), the canonical lift's (fixed types
// over fuzzed core values and memory) and the text reader's (text, its pool, the binary). Each is a
// function of the input alone, returning the finding it made, if any: a crash or a sanitizer report is a
// finding too, which the process reports itself. Neither function allocates past the caps it sets, so a
// target that grows past libFuzzer's RSS limit or timeout has found a bound broken.

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::fuzz::component
{

/// What a fuzz target's executable is: its name and what it does with one input.
struct ComponentFuzzTarget
{
    std::string_view name; ///< The executable's name, which its reports start with.
    /// Runs one input.
    /// @return Nothing, or the finding, as the lines to print.
    std::expected<void, std::string> (*run)(std::span<std::byte const> input);
};

/// The target this executable is: defined by its source (ComponentDecodeFuzzer.cpp and its siblings).
extern ComponentFuzzTarget const thisTarget;

/// The status a replay exits with at the first finding.
inline constexpr auto ExitFinding = 1;

/// The status a replay exits with when a file it is given cannot be read.
inline constexpr auto ExitUsage = 2;

/// component_decode: decodes @p input as a component under the WASI 0.3 features; a component that
/// decodes must encode to bytes that decode to the same encoding (the canonical form is a fixed point),
/// validate with the fake core validator or be refused, and once valid plan into one plan per component.
/// @param input The bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runDecode(std::span<std::byte const> input);

/// component_lift: lifts one of a fixed table of signatures (LiftSignatures) from fuzzed core values and
/// a fuzzed memory of a fuzzed pointer type, in a fuzzed string encoding, under a budget of a mebibyte. A
/// lift that succeeds must hold exactly what it charged, lower again into a fresh memory and lift back to
/// equal values, and give its charge back when destroyed.
///
/// The input, in order: one byte naming the signature; one the string encoding, whose bit 7 selects a
/// 64-bit memory (🐘: i64 pointers and lengths); MaxFlatParams core values of eight little-endian bytes
/// each (each cut to its kind's width); and the memory's bytes. What is missing is zero.
/// @param input The bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runLift(std::span<std::byte const> input);

/// component_text: compiles @p input as text whose forms may be components; a component it reads must
/// decode under every component feature, and encode back to the same bytes. A binary form is exempt: it
/// compiles to its bytes as they are, which the decode target covers.
/// @param input The text's bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runText(std::span<std::byte const> input);

/// The component forms of a `.wast` script, the text target's seeds: each `(component …)` at its top level,
/// and each a command at its top level holds (`assert_invalid`, `assert_malformed`, …), in order. A form
/// nested in another is part of that one, not a seed of its own.
/// @param script The script's text.
/// @return Each form's text, as the script spells it; none for a script that does not parse.
[[nodiscard]] std::vector<std::string_view> componentForms(std::string_view script);

} // namespace isoline::fuzz::component
