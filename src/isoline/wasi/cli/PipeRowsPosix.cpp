// SPDX-License-Identifier: Apache-2.0
// The POSIX row of the broken-pipe codes (CMake-selected).
#include <array>
#include <cerrno>

#include <isoline/wasi/cli/ErrorMapping.hpp>

namespace isoline::wasi::cli
{

std::span<int const> pipeSystemCodes() noexcept
{
    static constexpr auto Codes = std::to_array<int>({ EPIPE });
    return Codes;
}

} // namespace isoline::wasi::cli
