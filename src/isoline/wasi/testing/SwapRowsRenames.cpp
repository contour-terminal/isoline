// SPDX-License-Identifier: Apache-2.0
// The swap row of every system but Linux (macOS, FreeBSD, Windows): three renames through a third name.
#include <isoline/wasi/testing/SwapRows.hpp>

namespace isoline::wasi::testing
{

namespace
{
    std::expected<void, std::error_code> exchangeByRenames(std::filesystem::path const& first,
                                                           std::filesystem::path const& second)
    {
        auto error = std::error_code {};
        auto aside = first;
        aside += ".swap";
        std::filesystem::rename(first, aside, error);
        if (!error)
            std::filesystem::rename(second, first, error);
        if (!error)
            std::filesystem::rename(aside, second, error);
        if (error)
            return std::unexpected { error };
        return {};
    }

    constexpr auto Row = SwapRow { .name = "three renames", .exchange = &exchangeByRenames };
} // namespace

SwapRow const& swapRow() noexcept
{
    return Row;
}

} // namespace isoline::wasi::testing
