// SPDX-License-Identifier: Apache-2.0
#include <isoline/json/ReadError.hpp>

#include <format>
#include <string>

namespace isoline::json
{

std::string describe(ReadError const& error)
{
    return std::format("line {}, column {}: {}", error.line, error.column, messageOf(error.code));
}

} // namespace isoline::json
