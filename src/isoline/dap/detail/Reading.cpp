// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Reading.hpp>

#include <string>

#include <isoline/dap/Framing.hpp>
#include <isoline/dap/detail/Requests.hpp>

namespace isoline::dap::detail
{

StreamEnded readRequests(IByteStream& stream, Events& events, Limits const& limits)
{
    auto reader = MessageReader { stream, limits };
    while (true)
    {
        auto const message = reader.next();
        if (!message.has_value())
        {
            if (message.error() == FramingError::Closed)
                return { .error = StreamError::Closed };
            return { .error = StreamError::Failed, .reason = std::string { messageOf(message.error()) } };
        }
        if (events.put(readRequest(*message, limits)) == Taken::TooMany)
            return { .error = StreamError::Failed, .reason = "more requests wait for an answer than may" };
    }
}

} // namespace isoline::dap::detail
