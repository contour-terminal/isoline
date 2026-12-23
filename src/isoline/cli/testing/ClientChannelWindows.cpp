// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <span>
#include <system_error>

#include <isoline/cli/testing/ClientChannel.hpp>

#define NOMINMAX
#include <windows.h>

namespace isoline::cli::testing
{

std::span<ChannelKind const> channelKinds() noexcept
{
    static constexpr auto Kinds = std::to_array<ChannelKind>({ ChannelKind::Pipe });
    return Kinds;
}

Channel makeChannel(ChannelKind /*kind*/)
{
    auto* read = HANDLE {};
    auto* write = HANDLE {};
    if (CreatePipe(&read, &write, nullptr, 0) == FALSE)
        throw std::system_error { static_cast<int>(GetLastError()),
                                  std::system_category(),
                                  "a channel to a client" };
    return Channel { .read = OwnedHandle { read }, .write = OwnedHandle { write } };
}

} // namespace isoline::cli::testing
