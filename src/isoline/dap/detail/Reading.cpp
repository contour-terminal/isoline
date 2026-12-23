// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Reading.hpp>

#include <isoline/dap/Framing.hpp>
#include <isoline/dap/detail/Requests.hpp>

namespace isoline::dap::detail
{

StreamError readRequests(IByteStream& stream, Events& events, Limits const& limits)
{
    auto reader = MessageReader { stream, limits };
    while (true)
    {
        auto const message = reader.next();
        if (!message.has_value())
            return message.error() == FramingError::Closed ? StreamError::Closed : StreamError::Failed;
        if (events.put(readRequest(*message, limits)) == Taken::TooMany)
            return StreamError::Failed;
    }
}

} // namespace isoline::dap::detail
