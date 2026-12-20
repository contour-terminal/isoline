// SPDX-License-Identifier: Apache-2.0
// Linux's swap row: renameat2(RENAME_EXCHANGE), atomic.
#include <cerrno>
#include <cstdio>

#include <fcntl.h>

#include <isoline/wasi/testing/SwapRows.hpp>
#include <linux/fs.h>

namespace isoline::wasi::testing
{

namespace
{
    std::expected<void, std::error_code> exchangeAtomically(std::filesystem::path const& first,
                                                            std::filesystem::path const& second)
    {
        if (::renameat2(AT_FDCWD, first.c_str(), AT_FDCWD, second.c_str(), RENAME_EXCHANGE) != 0)
            return std::unexpected { std::error_code { errno, std::generic_category() } };
        return {};
    }

    constexpr auto Row = SwapRow { .name = "renameat2(RENAME_EXCHANGE)", .exchange = &exchangeAtomically };
} // namespace

SwapRow const& swapRow() noexcept
{
    return Row;
}

} // namespace isoline::wasi::testing
