// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/TypedValue.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

std::optional<uint64_t> elementIndexIn(std::string_view name)
{
    if (name.size() < 3 || !name.starts_with('[') || !name.ends_with(']'))
        return std::nullopt;
    auto const digits = name.substr(1, name.size() - 2);
    if (digits.size() > 1 && digits.starts_with('0'))
        return std::nullopt;
    auto const number = Wide::parse(digits, 10);
    return number.has_value() && number->high == 0 ? std::optional { number->low } : std::nullopt;
}

TypedValuePtr ITypedValue::childNamed(std::string_view name)
{
    if (isPointer())
        return name == "*" ? target() : nullptr;
    if (auto const index = elementIndexIn(name))
        return element(*index);
    return member(name);
}

} // namespace isoline::symbols::detail
