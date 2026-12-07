// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/AtomicExecution.hpp>
#include <isoline/runtime/Value.hpp>

// What the threads tests of every engine share: the module of one binary::AtomicAccessTable row, in the text
// format, over a memory whose bytes start known, and what each row makes of them, so that an engine's result
// is checked against the kernels and not only against another engine.
namespace isoline::runtime::testing
{

/// Both sharings a memory has.
inline constexpr auto Sharings = std::array { binary::Sharing::Shared, binary::Sharing::Unshared };

/// How a test's INFO names @p sharing.
[[nodiscard]] inline std::string_view nameOf(binary::Sharing sharing) noexcept
{
    return sharing == binary::Sharing::Shared ? "shared" : "unshared";
}

/// The text format's name of the value type of an address of @p addressType.
[[nodiscard]] inline std::string_view addressTypeText(binary::AddressType addressType) noexcept
{
    return addressType == binary::AddressType::I64 ? "i64" : "i32";
}

/// The declaration of a memory of one page, of @p addressType addresses, shared or not.
[[nodiscard]] inline std::string memoryOf(binary::Sharing sharing,
                                          binary::AddressType addressType = binary::AddressType::I32)
{
    return std::format("(memory {}1 1{})",
                       addressType == binary::AddressType::I64 ? "i64 " : "",
                       sharing == binary::Sharing::Shared ? " shared" : "");
}

/// The 32 bytes every row's memory starts with at address 0: 0xA0, 0xA1, ...
inline constexpr auto InitialBytes = std::string_view {
    R"(\a0\a1\a2\a3\a4\a5\a6\a7\a8\a9\aa\ab\ac\ad\ae\af\b0\b1\b2\b3\b4\b5\b6\b7\b8\b9\ba\bb\bc\bd\be\bf)"
};

/// The initial little-endian value of @p width bytes at @p offset.
[[nodiscard]] inline uint64_t initialValue(uint64_t offset, uint32_t width)
{
    auto value = uint64_t { 0 };
    for (auto const index: std::views::iota(0U, width))
        value |= (0xA0U + offset + index) << (8U * index);
    return value;
}

/// The module of one AtomicAccessTable row: function 0 takes the address and the row's operands and runs it.
/// @param row The row.
/// @param memory The memory's declaration (memoryOf()).
/// @param addressType What the memory's addresses are, as @p memory declares them.
[[nodiscard]] inline std::string moduleOfRow(binary::AtomicAccessRow const& row,
                                             std::string_view memory,
                                             binary::AddressType addressType = binary::AddressType::I32)
{
    auto const& operation = binary::atomicOperationRow(row.operation);
    auto const type = row.value == binary::I64 ? "i64" : "i32";
    auto const address = addressTypeText(addressType);
    auto params = std::string { address };
    auto body = std::string { "local.get 0" };
    for (auto const index: std::views::iota(0U, uint32_t { operation.valueOperands }))
    {
        params += std::format(" {}", type);
        body += std::format(" local.get {}", index + 1);
    }
    auto const result = operation.valueResults == 0 ? std::string {} : std::format("(result {})", type);
    return std::format(R"((module {} (data ({}.const 0) "{}") (func (param {}) {} {} {})))",
                       memory,
                       address,
                       InitialBytes,
                       params,
                       result,
                       body,
                       binary::opcodeInfo(row.opcode).text);
}

/// The unsigned integer of @p Width bytes.
template <uint8_t Width>
using UnsignedOf = std::conditional_t<
    Width == 1,
    uint8_t,
    std::conditional_t<Width == 2, uint16_t, std::conditional_t<Width == 4, uint32_t, uint64_t>>>;

/// What row @p Index leaves in its bytes, given what they held: the AtomicAccess scalar kernels.
template <std::size_t Index>
[[nodiscard]] uint64_t writtenBy(uint64_t old, AtomicOperands const& operands)
{
    constexpr auto Row = binary::AtomicAccessTable[Index];
    using T = UnsignedOf<Row.widthBytes>;
    if constexpr (Row.operation == binary::AtomicOperation::Load)
        return old;
    else if constexpr (Row.operation == binary::AtomicOperation::Store)
        return static_cast<T>(operands[0]);
    else if constexpr (Row.operation == binary::AtomicOperation::CompareExchange)
        return static_cast<T>(old) == static_cast<T>(operands[0]) ? static_cast<T>(operands[1]) : old;
    else
        return applyAtomicOperation<Row.operation, T>(static_cast<T>(old), static_cast<T>(operands[0]));
}

/// writtenBy() of every AtomicAccessTable row, by row index.
inline constexpr auto WrittenBy = []<std::size_t... Indices>(std::index_sequence<Indices...> /*indices*/) {
    return std::array<uint64_t (*)(uint64_t, AtomicOperands const&), sizeof...(Indices)> {
        &writtenBy<Indices>...
    };
}(std::make_index_sequence<binary::AtomicAccessTable.size()> {});

/// The argument of a value of @p row's value type.
[[nodiscard]] inline Value valueOf(binary::AtomicAccessRow const& row, uint64_t bits)
{
    if (row.value == binary::I64)
        return I64 { bits };
    return I32 { static_cast<uint32_t>(bits) };
}

} // namespace isoline::runtime::testing
