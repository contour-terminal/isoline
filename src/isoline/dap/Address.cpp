// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/Address.hpp>

#include <charconv>
#include <format>
#include <limits>
#include <memory>
#include <system_error>

namespace isoline::dap
{

namespace
{
    /// The bit that tells an address of data from one of code.
    constexpr auto DataBit = uint64_t { 1 } << 52U;

    /// The number of a reference, in hexadecimal digits behind `0x` or in decimal ones.
    std::optional<uint64_t> numberOf(std::string_view reference)
    {
        auto const isHexadecimal = reference.starts_with("0x") || reference.starts_with("0X");
        auto const digits = reference.substr(isHexadecimal ? 2 : 0);
        auto number = uint64_t { 0 };
        auto const* const end = std::to_address(digits.end());
        auto const read =
            std::from_chars(std::to_address(digits.begin()), end, number, isHexadecimal ? 16 : 10);
        return read.ec == std::errc {} && read.ptr == end ? std::optional { number } : std::nullopt;
    }
} // namespace

std::optional<std::string> referenceTo(CodeAddress const& address)
{
    if (address.module == 0 || address.module > MostAddressedModules)
        return std::nullopt;
    return std::format("0x{:x}", (uint64_t { address.module } << 32U) | address.offset);
}

std::optional<std::string> referenceTo(DataAddress const& address)
{
    if (address.memory >= DataAddress::MostMemories || address.address >= DataAddress::MostAddresses)
        return std::nullopt;
    return std::format("0x{:x}", DataBit | (uint64_t { address.memory } << 44U) | address.address);
}

std::optional<CodeAddress> codeAddressOf(std::string_view reference, int64_t offset)
{
    auto const number = numberOf(reference);
    if (!number.has_value())
        return std::nullopt;
    auto const module = *number >> 32U;
    constexpr auto Most = int64_t { std::numeric_limits<uint32_t>::max() };
    if (module == 0 || module > MostAddressedModules || offset < -Most || offset > Most)
        return std::nullopt;
    auto const sum =
        static_cast<int64_t>(*number & uint64_t { std::numeric_limits<uint32_t>::max() }) + offset;
    if (sum < 0 || sum > Most)
        return std::nullopt;
    return CodeAddress { .module = static_cast<uint32_t>(module), .offset = static_cast<uint32_t>(sum) };
}

std::optional<DataAddress> dataAddressOf(std::string_view reference)
{
    auto const number = numberOf(reference);
    if (!number.has_value() || (*number & ~(DataBit - 1)) != DataBit)
        return std::nullopt;
    auto const rest = *number & (DataBit - 1);
    return DataAddress { .memory = static_cast<uint32_t>(rest >> 44U),
                         .address = rest & (DataAddress::MostAddresses - 1) };
}

} // namespace isoline::dap
