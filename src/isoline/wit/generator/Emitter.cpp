// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/generator/Emitter.hpp>

#include <string>
#include <string_view>
#include <utility>

namespace isoline::wit::generator
{

void Emitter::line(std::string_view text)
{
    if (!text.empty())
        _text.append(_depth * 4, ' ');
    _text.append(text);
    _text.push_back('\n');
}

void Emitter::open(std::string_view head)
{
    if (!head.empty())
        line(head);
    line("{");
    ++_depth;
}

void Emitter::close(std::string_view tail)
{
    if (_depth > 0)
        --_depth;
    line(tail);
}

std::string Emitter::take()
{
    _depth = 0;
    return std::exchange(_text, std::string {});
}

} // namespace isoline::wit::generator
