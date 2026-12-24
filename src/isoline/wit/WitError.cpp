// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/WitError.hpp>

#include <format>
#include <string>

namespace isoline::wit
{

std::string describe(WitError const& error)
{
    auto line = std::string {};
    if (!error.file.empty())
        line = std::format("{}:{}:{}: ", error.file, error.position.line, error.position.column);
    line += messageOf(error.code);
    if (!error.subject.empty())
        line += std::format(": {}", error.subject);
    return line;
}

} // namespace isoline::wit
