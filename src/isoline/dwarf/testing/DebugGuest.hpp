// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Sections.hpp>

// The debug guests (tests/debug-guests/guests.txt) as the tests of isoline::dwarf read them.

namespace isoline::dwarf::testing
{

/// The text of the file @p name of the debug guests (REQUIRE: it can be read).
[[nodiscard]] std::string readGuestFile(std::string_view name);

/// The names of all debug guests, sorted (REQUIRE: there are some).
[[nodiscard]] std::vector<std::string> guestNames();

/// The debug sections of the Wasm module @p module, views into it, the first one of each name (REQUIRE: it
/// is well formed).
[[nodiscard]] Sections sectionsOf(std::string_view module);

} // namespace isoline::dwarf::testing
