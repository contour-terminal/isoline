// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/Events.hpp>

namespace isoline::dap::detail
{

/// The reader: puts what the client sends among the events until the stream ends. It waits for nothing but
/// the stream. Where nothing tells where the next message begins, or more requests wait than may, it closes
/// the stream.
/// @param stream The client.
/// @param events Where the requests go, and the stream's end.
/// @param limits What a message may cost.
void readRequests(IByteStream& stream, Events& events, Limits const& limits);

} // namespace isoline::dap::detail
