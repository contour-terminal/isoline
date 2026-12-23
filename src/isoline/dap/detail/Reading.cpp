// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Reading.hpp>

#include <isoline/dap/Framing.hpp>
#include <isoline/dap/detail/Requests.hpp>

namespace isoline::dap::detail
{

void readRequests(IByteStream& stream, Events& events, Limits const& limits)
{
    auto reader = MessageReader { stream, limits };
    auto end = StreamError::Failed;
    while (true)
    {
        auto const message = reader.next();
        if (!message.has_value())
        {
            if (message.error() == FramingError::Closed)
                end = StreamError::Closed;
            break;
        }
        if (events.put(readRequest(*message, limits)) == Taken::TooMany)
            break;
    }
    stream.close();
    events.streamEnded(end);
}

} // namespace isoline::dap::detail
