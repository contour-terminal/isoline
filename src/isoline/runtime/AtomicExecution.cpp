// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/AtomicExecution.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/AtomicKernels.hpp>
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

    /// What one AtomicAccessTable row does at an address, aligned and in bounds.
    using AccessKernel = uint64_t (*)(std::byte* address, AtomicOperands const& operands) noexcept;

    /// Row @p Index of AtomicAccessTable on a shared memory: one sequentially consistent primitive.
    template <std::size_t Index>
    [[nodiscard]] uint64_t sharedKernel(std::byte* address, AtomicOperands const& operands) noexcept
    {
        constexpr auto Row = binary::AtomicAccessTable[Index];
        using T = UnsignedOf<Row.widthBytes>;
        return sharedAtomicKernel<Row.operation, T>(
            address, static_cast<T>(operands[0]), static_cast<T>(operands[1]));
    }

    /// Row @p Index of AtomicAccessTable on an unshared memory: a plain read, then a plain write
    /// (binary::UnsharedLowering::Plain).
    template <std::size_t Index>
    [[nodiscard]] uint64_t plainKernel(std::byte* address, AtomicOperands const& operands) noexcept
    {
        constexpr auto Row = binary::AtomicAccessTable[Index];
        using T = UnsignedOf<Row.widthBytes>;
        return plainAtomicKernel<Row.operation, T>(
            address, static_cast<T>(operands[0]), static_cast<T>(operands[1]));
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
    static_assert(SharedKernels.size() == binary::AtomicAccessTable.size()
                      && PlainKernels.size() == SharedKernels.size(),
                  "a kernel per AtomicAccessTable row, at its index");

    /// The relaxed load of a shared memory's T at @p address into @p bytes, little-endian.
    template <AtomicWidth T>
    void readShared(std::byte const* address, std::span<std::byte> bytes) noexcept
    {
        plainStore<T>(bytes.data(), sharedPlainLoad<T>(address));
    }

    /// The relaxed store of @p bytes, a little-endian T, to a shared memory at @p address.
    template <AtomicWidth T>
    void writeShared(std::byte* address, std::span<std::byte const> bytes) noexcept
    {
        sharedPlainStore<T>(address, plainLoad<T>(bytes.data()));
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
    auto const beyond = effective < address || effective > memory.length || memory.length - effective < width;
    if (auto const failed = firstFailedAtomicCheck(
            use,
            AtomicAddressFacts { .effective = effective,
                                 .width = width,
                                 .sharing = memory.sharing,
                                 .extent = beyond ? AtomicExtent::Beyond : AtomicExtent::Within }))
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

std::span<std::byte> bytesNowOf(MemoryInstance& memory) noexcept
{
    if (auto const& shared = memory.shared())
        return { shared->base(), static_cast<std::size_t>(shared->relaxedSizeBytes()) };
    return memory.unsharedBytes();
}

uint64_t executeAtomicAccess(binary::AtomicAccessRow const& row,
                             AtomicMemory const& memory,
                             uint64_t effective,
                             AtomicOperands const& operands) noexcept
{
    // The row is one of AtomicAccessTable's, checked before the subtraction, which is defined only then:
    // std::less orders unrelated pointers too, and a row at or past the table's start is inside it exactly
    // where it is before the table's end (one comparison, not two that short-circuit).
    auto const* const table = binary::AtomicAccessTable.data();
    ISOLINE_PRECONDITION(std::less<> {}(&row, table)
                         != std::less<> {}(&row, table + binary::AtomicAccessTable.size()));
    auto const index = static_cast<std::size_t>(&row - table);
    auto const& kernels = memory.sharing == binary::Sharing::Shared ? SharedKernels : PlainKernels;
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
