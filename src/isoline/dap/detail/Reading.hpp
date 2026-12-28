// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/Events.hpp>

namespace isoline::dap::detail
{

/// Puts what the client sends among the events until nothing more comes, or can be read: nothing tells where
/// the next message begins, or more requests wait than may. Waits for nothing but the stream.
/// @param stream The client.
/// @param events Where the requests go.
/// @param limits What a message may cost.
/// @return Why no more was read, as the session is to be told. The stream is left open: what waits is still
/// answered.
[[nodiscard]] StreamEnded readRequests(IByteStream& stream, Events& events, Limits const& limits);

} // namespace isoline::dap::detail
