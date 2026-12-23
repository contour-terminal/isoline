// SPDX-License-Identifier: Apache-2.0
// The POSIX rows of the system codes core-cpp reports as SystemError (CMake-selected): the P13 map's
// "connection-broken" and "connection-aborted" rows, and its note from P13 Task 8's review (a getpeername
// after a reset or a full close answers ENOTCONN: invalid-state, not other). EINVAL too: macOS' getpeername
// answers it after a reset, and the WIT names EINVAL invalid-state where it is about the socket's state
// ("The socket is already bound. (EINVAL)", listen's "EINVAL on BSD"); the host checks every argument the WIT
// makes EINVAL invalid-argument before the OS sees it (Addresses.hpp), so an EINVAL that reaches here is the
// socket's state.
#include <array>
#include <cerrno>

#include <isoline/wasi/sockets/ErrorMapping.hpp>

namespace isoline::wasi::sockets
{

std::span<SocketSystemRow const> socketSystemRows() noexcept
{
    static constexpr auto Rows = std::to_array<SocketSystemRow>({
        { .systemCode = EPIPE, .to = SocketError::ConnectionBroken },
        { .systemCode = ECONNABORTED, .to = SocketError::ConnectionAborted },
        { .systemCode = ENOTCONN, .to = SocketError::InvalidState },
        { .systemCode = EINVAL, .to = SocketError::InvalidState },
    });
    return Rows;
}

} // namespace isoline::wasi::sockets
