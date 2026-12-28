// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/LogMessage.hpp>

#include <algorithm>
#include <cstdint>
#include <utility>

#include <isoline/dap/detail/Output.hpp>
#include <isoline/dap/detail/ShownName.hpp>

namespace isoline::dap::detail
{

std::expected<LogMessage, std::string> LogMessage::read(std::string_view text)
{
    auto message = LogMessage {};
    auto part = Part {};
    auto at = std::size_t { 0 };
    while (at < text.size())
    {
        if (text.substr(at).starts_with("\\{"))
        {
            part.text += '{';
            at += 2;
            continue;
        }
        if (text[at] != '{')
        {
            part.text += text[at++];
            continue;
        }
        ++at;
        auto expression = symbols::Expression::parseBraced(text.substr(at));
        if (!expression.has_value())
        {
            auto error = std::move(expression).error();
            error.offset += static_cast<uint32_t>(at);
            return std::unexpected { symbols::describe(error, text) };
        }
        at += expression->text().size() + 1;
        part.expression = *std::move(expression);
        message._parts.push_back(std::exchange(part, {}));
    }
    message._parts.push_back(std::move(part));
    return message;
}

std::string LogMessage::written(IHitFrame& frame, symbols::SourcePosition const& line, std::size_t most) const
{
    auto text = std::string {};
    for (auto const& part: _parts)
    {
        text += part.text;
        // What follows is cut off anyway.
        if (text.size() > most)
            break;
        if (!part.expression.has_value())
            continue;
        auto const result = frame.evaluate(*part.expression, line);
        text += result.has_value() ? shownName(result->text(), most) : '{' + result.error() + '}';
        if (result.has_value() && !result->doubt().empty())
            text += " {" + result->doubt() + '}';
    }
    if (text.size() <= most)
        return text;
    text.resize(endOfCharacters(std::string_view { text }.substr(0, most)));
    return text + "...";
}

} // namespace isoline::dap::detail
