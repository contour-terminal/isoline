// SPDX-License-Identifier: Apache-2.0
#include <isoline/reference/Atomics.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::reference
{

namespace
{
    /// The unsigned integer of @p Width bytes: what an access of that width reads and writes.
    template <uint8_t Width>
    using UnsignedOf = std::conditional_t<
        Width == 1,
        uint8_t,
        std::conditional_t<Width == 2, uint16_t, std::conditional_t<Width == 4, uint32_t, uint64_t>>>;

    /// The little-endian T at @p address, read a byte at a time: a plain access to an unshared memory.
    template <runtime::AtomicWidth T>
    [[nodiscard]] T loadLittleEndian(std::byte const* address) noexcept
    {
        auto value = T {};
        for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
            value |= static_cast<T>(T { std::to_integer<uint8_t>(address[index]) } << (8U * index));
        return value;
    }

    /// Writes @p value at @p address as little-endian bytes, a byte at a time.
    template <runtime::AtomicWidth T>
    void storeLittleEndian(std::byte* address, T value) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
            address[index] = static_cast<std::byte>(value >> (8U * index));
    }

    /// What one AtomicAccessTable row does at an address, aligned and in bounds.
    using AccessKernel = uint64_t (*)(std::byte* address, AtomicOperands const& operands) noexcept;

    /// Row @p Index of AtomicAccessTable on a shared memory: one sequentially consistent primitive.
    template <std::size_t Index>
    [[nodiscard]] uint64_t sharedKernel(std::byte* address, AtomicOperands const& operands) noexcept
    {
        constexpr auto Row = binary::AtomicAccessTable[Index];
        using T = UnsignedOf<Row.widthBytes>;
        using enum binary::AtomicOperation;
        if constexpr (Row.operation == Load)
            return runtime::atomicLoad<T>(address);
        else if constexpr (Row.operation == Store)
        {
            runtime::atomicStore<T>(address, operands[0]);
            return 0;
        }
        else if constexpr (Row.operation == CompareExchange)
            return runtime::atomicCompareExchange<T>(address, operands[0], operands[1]);
        else
            return runtime::atomicReadModifyWrite<Row.operation, T>(address, operands[0]);
    }

    /// Row @p Index of AtomicAccessTable on an unshared memory: a plain read, then a plain write of what the
    /// operation's scalar kernel makes of it (binary::UnsharedLowering::Plain).
    template <std::size_t Index>
    [[nodiscard]] uint64_t plainKernel(std::byte* address, AtomicOperands const& operands) noexcept
    {
        constexpr auto Row = binary::AtomicAccessTable[Index];
        using T = UnsignedOf<Row.widthBytes>;
        using enum binary::AtomicOperation;
        auto const old = loadLittleEndian<T>(address);
        if constexpr (Row.operation == Load)
            return old;
        else if constexpr (Row.operation == Store)
        {
            storeLittleEndian<T>(address, static_cast<T>(operands[0]));
            return 0;
        }
        else if constexpr (Row.operation == CompareExchange)
        {
            // Both operands wrap to the width first, so a narrow access compares by the low bytes only.
            if (old == static_cast<T>(operands[0]))
                storeLittleEndian<T>(address, static_cast<T>(operands[1]));
            return old;
        }
        else
        {
            storeLittleEndian<T>(
                address, runtime::applyAtomicOperation<Row.operation, T>(old, static_cast<T>(operands[0])));
            return old;
        }
    }

    /// The kernel of every AtomicAccessTable row on a shared memory, by row index.
    template <std::size_t... Indices>
    [[nodiscard]] consteval std::array<AccessKernel, sizeof...(Indices)> sharedKernels(
        std::index_sequence<Indices...> /*indices*/) noexcept
    {
        return { &sharedKernel<Indices>... };
    }

    /// The kernel of every AtomicAccessTable row on an unshared memory, by row index.
    template <std::size_t... Indices>
    [[nodiscard]] consteval std::array<AccessKernel, sizeof...(Indices)> plainKernels(
        std::index_sequence<Indices...> /*indices*/) noexcept
    {
        return { &plainKernel<Indices>... };
    }

    /// The kernel of each AtomicAccessTable row on a shared memory, and on an unshared one, by row index.
    constexpr auto SharedKernels =
        sharedKernels(std::make_index_sequence<binary::AtomicAccessTable.size()> {});
    constexpr auto PlainKernels = plainKernels(std::make_index_sequence<binary::AtomicAccessTable.size()> {});

    /// The relaxed load of a shared memory's T at @p address into @p bytes, little-endian.
    template <runtime::AtomicWidth T>
    void readShared(std::byte const* address, std::span<std::byte> bytes) noexcept
    {
        storeLittleEndian<T>(bytes.data(), runtime::sharedPlainLoad<T>(address));
    }

    /// The relaxed store of @p bytes, a little-endian T, to a shared memory at @p address.
    template <runtime::AtomicWidth T>
    void writeShared(std::byte* address, std::span<std::byte const> bytes) noexcept
    {
        runtime::sharedPlainStore<T>(address, loadLittleEndian<T>(bytes.data()));
    }
} // namespace

std::expected<uint64_t, runtime::Trap> checkAtomicAddress(runtime::AtomicAddressUse use,
                                                          AtomicMemory const& memory,
                                                          uint64_t address,
                                                          uint64_t offset,
                                                          uint32_t width) noexcept
{
    // Wrapping: a memory64 address and offset may overflow, which only bounds fail on. The low bits, and
    // with them the alignment, are the true sum's.
    auto const effective = address + offset;
    auto const overflows = effective < address;
    auto const fails = [&](runtime::AtomicCheck check) {
        switch (check)
        {
            case runtime::AtomicCheck::Alignment: return (effective & (uint64_t { width } - 1)) != 0;
            case runtime::AtomicCheck::Sharing: return memory.sharing != binary::Sharing::Shared;
            case runtime::AtomicCheck::Bounds:
                return overflows || effective > memory.length || memory.length - effective < width;
        }
        return true; // uncovered(exhaustive-switch)
    };
    if (auto const failed = runtime::firstFailedAtomicCheck(use, fails))
        return runtime::trap(*failed);
    return effective;
}

uint64_t executeAtomicAccess(binary::AtomicAccessRow const& row,
                             AtomicMemory const& memory,
                             uint64_t effective,
                             AtomicOperands const& operands) noexcept
{
    auto const index = static_cast<std::size_t>(&row - binary::AtomicAccessTable.data());
    auto const& kernels = memory.sharing == binary::Sharing::Shared ? SharedKernels : PlainKernels;
    return kernels.at(index)(memory.base + effective, operands);
}

void readSharedBytes(std::byte const* address, std::span<std::byte> bytes) noexcept
{
    switch (bytes.size())
    {
        case 1: readShared<uint8_t>(address, bytes); return;
        case 2: readShared<uint16_t>(address, bytes); return;
        case 4: readShared<uint32_t>(address, bytes); return;
        case 8: readShared<uint64_t>(address, bytes); return;
        default: break;
    }
    // A v128: two 8-byte accesses where aligned (runtime::sharedVectorLoad()).
    std::ranges::copy(runtime::v128ToBytes(runtime::sharedVectorLoad(address)), bytes.begin());
}

void writeSharedBytes(std::byte* address, std::span<std::byte const> bytes) noexcept
{
    switch (bytes.size())
    {
        case 1: writeShared<uint8_t>(address, bytes); return;
        case 2: writeShared<uint16_t>(address, bytes); return;
        case 4: writeShared<uint32_t>(address, bytes); return;
        case 8: writeShared<uint64_t>(address, bytes); return;
        default: break;
    }
    runtime::sharedVectorStore(address, runtime::v128FromBytes(bytes.first<16>()));
}

} // namespace isoline::reference
