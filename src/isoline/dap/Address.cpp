// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/Address.hpp>

#include <charconv>
#include <format>
#include <limits>
#include <memory>
#include <system_error>

namespace isoline::dap
{

std::optional<std::string> referenceTo(CodeAddress const& address)
{
    if (address.module == 0 || address.module > MostAddressedModules)
        return std::nullopt;
    return std::format("0x{:x}", (uint64_t { address.module } << 32U) | address.offset);
}

std::optional<CodeAddress> codeAddressOf(std::string_view reference)
{
    auto const isHexadecimal = reference.starts_with("0x") || reference.starts_with("0X");
    auto const digits = reference.substr(isHexadecimal ? 2 : 0);
    auto number = uint64_t { 0 };
    auto const* const end = std::to_address(digits.end());
    auto const read = std::from_chars(std::to_address(digits.begin()), end, number, isHexadecimal ? 16 : 10);
    auto const module = number >> 32U;
    if (read.ec != std::errc {} || read.ptr != end || module == 0 || module > MostAddressedModules)
        return std::nullopt;
    return CodeAddress { .module = static_cast<uint32_t>(module),
                         .offset = static_cast<uint32_t>(number & std::numeric_limits<uint32_t>::max()) };
}

} // namespace isoline::dap
