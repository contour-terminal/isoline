// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/ShownName.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/detail/Output.hpp>

namespace isoline::dap::detail
{

namespace
{
    constexpr bool isControl(char character) noexcept
    {
        return static_cast<unsigned char>(character) < 0x20 || character == 0x7F;
    }
} // namespace

std::string shownName(std::string_view name, std::size_t most)
{
    auto shown = std::string { name.substr(0, endOfCharacters(name.substr(0, most))) };
    std::ranges::replace_if(shown, isControl, '?');
    if (shown.size() < name.size())
        shown += "...";
    return shown;
}

std::string shownThreadName(ThreadEntry const& thread, std::size_t most)
{
    auto name = shownName(thread.name, most);
    if (thread.name.size() > most)
        name += std::format(", thread {}", thread.id);
    return name;
}

} // namespace isoline::dap::detail
