// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string>

#include <isoline/dwarf/Sections.hpp>

// Reads all there is in debug information that may be damaged, for the fuzz targets and the tests of mutated
// guests. It needs no test framework.

namespace isoline::dwarf::testing
{

/// What was read, so that a test can tell that something was.
struct WhatWasRead
{
    uint64_t units = 0;
    uint64_t entries = 0;
    uint64_t attributes = 0;
    uint64_t rows = 0;        ///< Of line tables.
    uint64_t ranges = 0;      ///< Of entries.
    uint64_t expressions = 0; ///< Those evaluated.
    uint64_t refusals = 0;    ///< Answers that said why they cannot be given.
};

/// Reads every unit, entry and attribute in each way an attribute can be read, every line table with the
/// paths of its files, and every range list, and evaluates every expression against a target of numbers, up
/// to some hundred thousand of each.
/// @param sections The sections, of any content.
/// @return What was read; or what the reader said that cannot be.
[[nodiscard]] std::expected<WhatWasRead, std::string> readEverything(Sections const& sections);

} // namespace isoline::dwarf::testing
