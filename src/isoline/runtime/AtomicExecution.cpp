// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/AtomicExecution.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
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
    template <AtomicWidth T>
    [[nodiscard]] T loadLittleEndian(std::byte const* address) noexcept
    {
        auto value = T {};
        for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
            value |= static_cast<T>(T { std::to_integer<uint8_t>(address[index]) } << (8U * index));
        return value;
    }

    /// Writes @p value at @p address as little-endian bytes, a byte at a time.
    template <AtomicWidth T>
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
            return atomicLoad<T>(address);
        else if constexpr (Row.operation == Store)
        {
            atomicStore<T>(address, operands[0]);
            return 0;
        }
        else if constexpr (Row.operation == CompareExchange)
            return atomicCompareExchange<T>(address, operands[0], operands[1]);
        else
            return atomicReadModifyWrite<Row.operation, T>(address, operands[0]);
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
            storeLittleEndian<T>(address,
                                 applyAtomicOperation<Row.operation, T>(old, static_cast<T>(operands[0])));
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
    template <AtomicWidth T>
    void readShared(std::byte const* address, std::span<std::byte> bytes) noexcept
    {
        storeLittleEndian<T>(bytes.data(), sharedPlainLoad<T>(address));
    }

    /// The relaxed store of @p bytes, a little-endian T, to a shared memory at @p address.
    template <AtomicWidth T>
    void writeShared(std::byte* address, std::span<std::byte const> bytes) noexcept
    {
        sharedPlainStore<T>(address, loadLittleEndian<T>(bytes.data()));
    }
} // namespace

std::expected<uint64_t, Trap> checkAtomicAddress(AtomicAddressUse use,
                                                 AtomicMemory const& memory,
                                                 uint64_t address,
                                                 uint64_t offset,
                                                 uint32_t width) noexcept
{
    // Wrapping: a memory64 address and offset may overflow, which only bounds fail on. The low bits, and
    // with them the alignment, are the true sum's.
    auto const effective = address + offset;
    auto const overflows = effective < address;
    auto const fails = [&](AtomicCheck check) {
        switch (check)
        {
            case AtomicCheck::Alignment: return (effective & (uint64_t { width } - 1)) != 0;
            case AtomicCheck::Sharing: return memory.sharing != binary::Sharing::Shared;
            case AtomicCheck::Bounds:
                return overflows || effective > memory.length || memory.length - effective < width;
        }
        return true; // uncovered(exhaustive-switch)
    };
    if (auto const failed = firstFailedAtomicCheck(use, fails))
        return trap(*failed);
    return effective;
}

AtomicMemory atomicMemoryOf(MemoryInstance& memory) noexcept
{
    if (auto const& shared = memory.shared())
        return AtomicMemory { .base = shared->base(),
                              .length = shared->sizeBytes(),
                              .sharing = binary::Sharing::Shared };
    auto const bytes = memory.bytes();
    return AtomicMemory { .base = bytes.data(),
                          .length = bytes.size(),
                          .sharing = binary::Sharing::Unshared };
}

uint64_t executeAtomicAccess(binary::AtomicAccessRow const& row,
                             AtomicMemory const& memory,
                             uint64_t effective,
                             AtomicOperands const& operands) noexcept
{
    auto const index = static_cast<std::size_t>(&row - binary::AtomicAccessTable.data());
    auto const& kernels = memory.sharing == binary::Sharing::Shared ? SharedKernels : PlainKernels;
    ISOLINE_PRECONDITION(index < kernels.size());
    return kernels[index](memory.base + effective, operands);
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
    // A v128: two 8-byte accesses where aligned (sharedVectorLoad()).
    ISOLINE_PRECONDITION(bytes.size() == 16);
    std::ranges::copy(v128ToBytes(sharedVectorLoad(address)), bytes.begin());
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
    // A v128.
    ISOLINE_PRECONDITION(bytes.size() == 16);
    sharedVectorStore(address, v128FromBytes(bytes.first<16>()));
}

} // namespace isoline::runtime
