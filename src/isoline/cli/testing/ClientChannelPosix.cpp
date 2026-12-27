// SPDX-License-Identifier: Apache-2.0
#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <span>
#include <system_error>

#include <unistd.h>

#include <isoline/cli/testing/ClientChannel.hpp>

namespace isoline::cli::testing
{

std::span<ChannelKind const> channelKinds() noexcept
{
    static constexpr auto Kinds = std::to_array<ChannelKind>({ ChannelKind::Pipe, ChannelKind::Socket });
    return Kinds;
}

Channel makeChannel(ChannelKind kind)
{
    auto ends = std::array<int, 2> {};
    auto const made =
        kind == ChannelKind::Pipe ? ::pipe(ends.data()) : ::socketpair(AF_UNIX, SOCK_STREAM, 0, ends.data());
    if (made != 0)
        throw std::system_error { errno, std::generic_category(), "a channel to a client" };
    return Channel { .read = OwnedHandle { ends[0] }, .write = OwnedHandle { ends[1] } };
}

} // namespace isoline::cli::testing
