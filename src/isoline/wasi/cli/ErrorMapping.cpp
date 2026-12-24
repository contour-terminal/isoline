// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/cli/ErrorMapping.hpp>

#include <algorithm>
#include <cstddef>

namespace isoline::wasi::cli
{

ErrorCode cliErrorOf(core::net::NetError const& error) noexcept
{
    if (error.code == core::net::NetErrorCode::SystemError
        && std::ranges::contains(pipeSystemCodes(), error.systemCode))
        return ErrorCode::Pipe;
    auto const index = static_cast<std::size_t>(error.code);
    return index < CliErrorRows.size() ? CliErrorRows[index].to : ErrorCode::Io;
}

} // namespace isoline::wasi::cli
