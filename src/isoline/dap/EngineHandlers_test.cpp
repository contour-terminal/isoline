// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <string_view>

#include <isoline/dap/detail/EngineHandlers.hpp>

using isoline::dap::detail::shownName;

namespace
{
struct NameCase
{
    std::string_view name;
    std::string_view shown;
};

constexpr auto NameCases = std::to_array<NameCase>({
    { "", "" },
    { "main", "main" },
    { "a\nb\x1B[m\x7F", "a?b?[m?" },
    { "12345678", "12345678" },
    { "123456789", "12345678..." },
    // Never cut within a character.
    { "1234567\xC3\xA4", "1234567..." },
});
} // namespace

TEST_CASE("dap.EngineHandlers: a function's name is shown without what a terminal obeys, and not endlessly",
          "[dap]")
{
    for (auto const& row: NameCases)
        CHECK(shownName(row.name, 8) == row.shown);
}
