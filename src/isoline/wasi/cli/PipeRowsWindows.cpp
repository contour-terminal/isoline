// SPDX-License-Identifier: Apache-2.0
// The Windows row of the broken-pipe codes (CMake-selected): ERROR_BROKEN_PIPE and ERROR_NO_DATA, by value,
// so that no Windows header is needed.
#include <array>

#include <isoline/wasi/cli/ErrorMapping.hpp>

namespace isoline::wasi::cli
{

std::span<int const> pipeSystemCodes() noexcept
{
    static constexpr auto BrokenPipe = 109; // ERROR_BROKEN_PIPE
    static constexpr auto NoData = 232;     // ERROR_NO_DATA
    static constexpr auto Codes = std::to_array<int>({ BrokenPipe, NoData });
    return Codes;
}

} // namespace isoline::wasi::cli
