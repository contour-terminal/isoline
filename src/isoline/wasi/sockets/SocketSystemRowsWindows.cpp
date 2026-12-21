// SPDX-License-Identifier: Apache-2.0
// The Windows rows of the system codes core-cpp reports as SystemError (CMake-selected), as the POSIX ones:
// the P13 map's WSAESHUTDOWN (connection-broken) and WSAECONNABORTED (connection-aborted), and WSAENOTCONN
// (invalid-state). Native Windows CI decides them (P14b Global Constraints): wine's socket codes are not
// Windows'.
#include <array>

// winsock2.h includes windows.h, which defines min and max as macros, which break
// std::numeric_limits<…>::max() in the headers that follow.
#define NOMINMAX
#include <winsock2.h>

#include <isoline/wasi/sockets/ErrorMapping.hpp>

namespace isoline::wasi::sockets
{

std::span<SocketSystemRow const> socketSystemRows() noexcept
{
    static constexpr auto Rows = std::to_array<SocketSystemRow>({
        { .systemCode = WSAESHUTDOWN, .to = SocketError::ConnectionBroken },
        { .systemCode = WSAECONNABORTED, .to = SocketError::ConnectionAborted },
        { .systemCode = WSAENOTCONN, .to = SocketError::InvalidState },
    });
    return Rows;
}

} // namespace isoline::wasi::sockets
