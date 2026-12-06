// SPDX-License-Identifier: Apache-2.0
#include <isoline/reference/Atomics.hpp>

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <ranges>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/AtomicAccess.hpp>

namespace isoline::reference
{

namespace
{
    /// The low @p widthBytes bytes of a value: what an access of that width reads and writes.
    [[nodiscard]] constexpr uint64_t widthMask(uint32_t widthBytes) noexcept
    {
        return widthBytes == 8 ? ~uint64_t { 0 } : (uint64_t { 1 } << (8U * widthBytes)) - 1;
    }

    /// Whether an atomic access may be @p widthBytes bytes wide: 1, 2, 4 or 8.
    [[nodiscard]] constexpr bool isAtomicWidth(uint32_t widthBytes) noexcept
    {
        return widthBytes == 1 || widthBytes == 2 || widthBytes == 4 || widthBytes == 8;
    }

    /// What @p operation pushes, having read @p old: nothing for a store, whose result is 0, else @p old.
    [[nodiscard]] constexpr uint64_t resultOf(binary::AtomicOperation operation, uint64_t old) noexcept
    {
        return operation == binary::AtomicOperation::Store ? 0 : old;
    }

    /// Whether @p operation leaves the bytes it read as they were: a load, or a compare-exchange whose
    /// expected value, wrapped to @p widthBytes, differs from @p old.
    [[nodiscard]] bool leavesBytes(binary::AtomicOperation operation,
                                   uint32_t widthBytes,
                                   uint64_t old,
                                   runtime::AtomicOperands const& operands) noexcept
    {
        using enum binary::AtomicOperation;
        return operation == Load
               || (operation == CompareExchange && old != (operands[0] & widthMask(widthBytes)));
    }

    /// The little-endian @p width bytes at @p address, read a byte at a time: a plain read of an unshared
    /// memory.
    [[nodiscard]] uint64_t readPlain(std::byte const* address, uint32_t width) noexcept
    {
        auto value = uint64_t { 0 };
        for (auto const index: std::views::iota(0U, width))
            value |= uint64_t { std::to_integer<uint8_t>(address[index]) } << (8U * index);
        return value;
    }

    /// Writes the low @p width bytes of @p value at @p address, little-endian, a byte at a time.
    void writePlain(std::byte* address, uint32_t width, uint64_t value) noexcept
    {
        for (auto const index: std::views::iota(0U, width))
            address[index] = static_cast<std::byte>(value >> (8U * index));
    }

    /// The WebAssembly value of the host's T @p native, which is little-endian in memory.
    template <runtime::AtomicWidth T>
    [[nodiscard]] constexpr T fromHost(T native) noexcept
    {
        if constexpr (std::endian::native == std::endian::big)
            return std::byteswap(native);
        else
            return native;
    }

    /// The step of @p row on a shared memory's T at @p address: a sequentially consistent read, then, where
    /// the operation writes, a compare-exchange of what it read for what the operation makes of it, retried
    /// with what the bytes held instead until no other agent wrote in between.
    template <runtime::AtomicWidth T>
    [[nodiscard]] AtomicStep sharedStep(binary::AtomicAccessRow const& row,
                                        std::byte* address,
                                        runtime::AtomicOperands const& operands) noexcept
    {
        using Cell = runtime::AtomicCell;
        auto observed = Cell::load<std::memory_order_seq_cst, T>(address);
        while (true)
        {
            auto const old = uint64_t { fromHost(observed) };
            if (leavesBytes(row.operation, row.widthBytes, old, operands))
                return AtomicStep { .result = old, .write = AtomicWrite::None };
            auto const next =
                fromHost(static_cast<T>(atomicNextValue(row.operation, row.widthBytes, old, operands)));
            auto const seen = Cell::compareExchange<T>(address, observed, next);
            if (seen == observed)
                return AtomicStep { .result = resultOf(row.operation, old), .write = AtomicWrite::Written };
            observed = seen;
        }
    }
} // namespace

uint64_t atomicNextValue(binary::AtomicOperation operation,
                         uint32_t widthBytes,
                         uint64_t old,
                         runtime::AtomicOperands const& operands) noexcept
{
    ISOLINE_PRECONDITION(isAtomicWidth(widthBytes));
    auto const mask = widthMask(widthBytes);
    auto const operand = operands[0] & mask;
    using enum binary::AtomicOperation;
    switch (operation)
    {
        case Load: return old;
        case Store: return operand;
        case Add: return (old + operand) & mask;
        case Sub: return (old - operand) & mask;
        case And: return old & operand;
        case Or: return old | operand;
        case Xor: return old ^ operand;
        case Exchange: return operand;
        case CompareExchange: return old == operand ? operands[1] & mask : old;
    }
    return old; // uncovered(exhaustive-switch)
}

AtomicStep executeAtomicStep(binary::AtomicAccessRow const& row,
                             runtime::AtomicMemory const& memory,
                             uint64_t effective,
                             runtime::AtomicOperands const& operands) noexcept
{
    ISOLINE_PRECONDITION(isAtomicWidth(row.widthBytes));
    auto* const address = memory.base + effective;
    if (memory.sharing == binary::Sharing::Shared)
    {
        switch (row.widthBytes)
        {
            case 1: return sharedStep<uint8_t>(row, address, operands);
            case 2: return sharedStep<uint16_t>(row, address, operands);
            case 4: return sharedStep<uint32_t>(row, address, operands);
            default: return sharedStep<uint64_t>(row, address, operands);
        }
    }
    auto const old = readPlain(address, row.widthBytes);
    if (leavesBytes(row.operation, row.widthBytes, old, operands))
        return AtomicStep { .result = old, .write = AtomicWrite::None };
    writePlain(address, row.widthBytes, atomicNextValue(row.operation, row.widthBytes, old, operands));
    return AtomicStep { .result = resultOf(row.operation, old), .write = AtomicWrite::Written };
}

} // namespace isoline::reference
