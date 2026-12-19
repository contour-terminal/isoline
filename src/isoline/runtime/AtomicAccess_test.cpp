// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <ranges>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/AtomicExecution.hpp>

using isoline::binary::AtomicAccessTable;
using isoline::binary::AtomicOperation;
using isoline::binary::atomicOperationRow;
using isoline::binary::I64;
using isoline::runtime::applyAtomicOperation;
using isoline::runtime::AtomicCell;
using isoline::runtime::AtomicCellOperations;
using isoline::runtime::atomicCompareExchange;
using isoline::runtime::atomicLoad;
using isoline::runtime::atomicReadModifyWrite;
using isoline::runtime::atomicStore;
using isoline::runtime::AtomicWidth;

namespace
{

/// Every cell this build has: the one it uses, and each other the compiler offers, so that a fallback is
/// tested wherever it compiles, not only where it is selected.
using Cells = decltype(std::tuple_cat(
#if ISOLINE_HAS_STD_ATOMIC_REF
    std::tuple<isoline::runtime::StandardAtomicCell> {},
#endif
#if ISOLINE_HAS_GNU_ATOMIC_BUILTINS
    std::tuple<isoline::runtime::BuiltinAtomicCell> {},
#endif
#if ISOLINE_HAS_INTERLOCKED_INTRINSICS && !ISOLINE_HAS_STD_ATOMIC_REF && !ISOLINE_HAS_GNU_ATOMIC_BUILTINS
    std::tuple<isoline::runtime::InterlockedAtomicCell> {},
#endif
    std::tuple<> {}));

/// The name of a cell, for a section.
template <typename Cell>
constexpr std::string_view cellName() noexcept
{
    // One return: MSVC reports the code after a discarded `if constexpr` return as unreachable (C4702).
    auto name = std::string_view { "_Interlocked intrinsics" };
#if ISOLINE_HAS_STD_ATOMIC_REF
    if constexpr (std::is_same_v<Cell, isoline::runtime::StandardAtomicCell>)
        name = "std::atomic_ref";
#endif
#if ISOLINE_HAS_GNU_ATOMIC_BUILTINS
    if constexpr (std::is_same_v<Cell, isoline::runtime::BuiltinAtomicCell>)
        name = "__atomic builtins";
#endif
    return name;
}

/// Calls @p body with each cell as a type tag.
template <typename Body>
void forEachCell(Body const& body)
{
    [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        (body(std::type_identity<std::tuple_element_t<Index, Cells>> {}), ...);
    }(std::make_index_sequence<std::tuple_size_v<Cells>> {});
}

/// Calls @p body with both host byte orders, as constants: the host's own, and the one a test simulates.
template <typename Body>
void forEachHostOrder(Body const& body)
{
    body(std::integral_constant<std::endian, std::endian::little> {});
    body(std::integral_constant<std::endian, std::endian::big> {});
}

/// The unsigned integer of @p Bytes bytes.
template <std::size_t Bytes>
using UnsignedOf = std::conditional_t<
    Bytes == 1,
    uint8_t,
    std::conditional_t<Bytes == 2, uint16_t, std::conditional_t<Bytes == 4, uint32_t, uint64_t>>>;

/// Eight naturally aligned bytes of memory.
struct Cell8
{
    alignas(8) std::array<std::byte, 8> bytes {};
};

/// The bytes of @p value as a host of @p HostOrder holds the little-endian WebAssembly value: its
/// little-endian bytes where @p HostOrder is this host's, reversed where it is not. Composed byte by byte, so
/// that the expectation does not depend on the primitives under test.
template <AtomicWidth T, std::endian HostOrder>
std::array<std::byte, sizeof(T)> bytesAsHostHolds(T value) noexcept
{
    auto bytes = std::array<std::byte, sizeof(T)> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
        bytes[index] = static_cast<std::byte>(value >> (8U * index));
    if constexpr (HostOrder != std::endian::native)
        std::ranges::reverse(bytes);
    return bytes;
}

/// Puts @p value in @p cell as a host of @p HostOrder holds it.
template <AtomicWidth T, std::endian HostOrder>
void place(Cell8& cell, T value) noexcept
{
    auto const bytes = bytesAsHostHolds<T, HostOrder>(value);
    std::ranges::copy(bytes, cell.bytes.begin());
}

/// The value @p cell holds, read as a host of @p HostOrder reads it.
template <AtomicWidth T, std::endian HostOrder>
T valueIn(Cell8 const& cell) noexcept
{
    auto value = T {};
    for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
    {
        auto const position = HostOrder == std::endian::native ? index : sizeof(T) - 1 - index;
        value |= static_cast<T>(T { std::to_integer<uint8_t>(cell.bytes[position]) } << (8U * index));
    }
    return value;
}

/// What a read-modify-write of @p operation writes, written out here apart from the primitives' own kernel.
template <AtomicWidth T>
T expectedAfter(AtomicOperation operation, T old, T operand) noexcept
{
    switch (operation)
    {
        case AtomicOperation::Add: return static_cast<T>(old + operand);
        case AtomicOperation::Sub: return static_cast<T>(old - operand);
        case AtomicOperation::And: return static_cast<T>(old & operand);
        case AtomicOperation::Or: return static_cast<T>(old | operand);
        case AtomicOperation::Xor: return static_cast<T>(old ^ operand);
        case AtomicOperation::Exchange: return operand;
        case AtomicOperation::Load:
        case AtomicOperation::Store:
        case AtomicOperation::CompareExchange: break;
    }
    return old;
}

/// The values each row is run with: carries and borrows across every byte, the extremes, and patterns.
constexpr auto SampleValues = std::to_array<uint64_t>({
    0x0000'0000'0000'0000,
    0x0000'0000'0000'0001,
    0x0000'0000'0000'00FF,
    0x0000'0000'0000'FFFF,
    0x0000'0000'FFFF'FFFF,
    0x8000'0000'0000'0000,
    0xFFFF'FFFF'FFFF'FFFF,
    0x0123'4567'89AB'CDEF,
    0xF0E1'D2C3'B4A5'9687,
});

/// Runs the AtomicAccessTable row at @p Index on @p Cell as a host of @p HostOrder: every sample pair, its
/// result against what the bytes held, and the bytes against expectedAfter().
template <std::size_t Index, typename Cell, std::endian HostOrder>
void checkRow()
{
    constexpr auto Row = AtomicAccessTable[Index];
    using T = UnsignedOf<Row.widthBytes>;
    using Operand = std::conditional_t<Row.value == I64, uint64_t, uint32_t>;
    for (auto const initial: SampleValues)
        for (auto const sample: SampleValues)
        {
            auto cell = Cell8 {};
            auto const old = static_cast<T>(initial);
            auto const operand = static_cast<Operand>(sample);
            place<T, HostOrder>(cell, old);
            INFO(std::format("initial {:#x}, operand {:#x}", initial, sample));
            if constexpr (Row.operation == AtomicOperation::Load)
            {
                CHECK(atomicLoad<T, HostOrder, Cell>(cell.bytes.data()) == old);
                CHECK(valueIn<T, HostOrder>(cell) == old);
            }
            else if constexpr (Row.operation == AtomicOperation::Store)
            {
                atomicStore<T, HostOrder, Cell>(cell.bytes.data(), operand);
                CHECK(valueIn<T, HostOrder>(cell) == static_cast<T>(operand));
            }
            else if constexpr (Row.operation == AtomicOperation::CompareExchange)
            {
                CHECK(atomicCompareExchange<T, HostOrder, Cell>(cell.bytes.data(), operand, Operand { 0x5A })
                      == old);
                CHECK(valueIn<T, HostOrder>(cell) == (static_cast<T>(operand) == old ? T { 0x5A } : old));
            }
            else
            {
                auto const wrapped = static_cast<T>(operand);
                CHECK(applyAtomicOperation<Row.operation, T>(old, wrapped)
                      == expectedAfter(Row.operation, old, wrapped));
                CHECK(atomicReadModifyWrite<Row.operation, T, HostOrder, Cell>(cell.bytes.data(), operand)
                      == old);
                CHECK(valueIn<T, HostOrder>(cell) == expectedAfter(Row.operation, old, wrapped));
            }
            // The bytes past the access are never touched.
            CHECK(std::ranges::all_of(cell.bytes | std::views::drop(sizeof(T)),
                                      [](std::byte value) { return value == std::byte { 0 }; }));
        }
}

/// A cell whose first compare-exchange loses a race: another agent writes RacingValue to the bytes just
/// before it, so a compare-exchange loop must reload and retry. Every other operation is AtomicCell's.
struct RacedOnceCell: AtomicCell
{
    static constexpr auto RacingValue = uint16_t { 0x0102 };
    static inline auto RacesLeft = 0;

    template <AtomicWidth T>
    [[nodiscard]] static T compareExchange(std::byte* address,
                                           std::type_identity_t<T> expected,
                                           std::type_identity_t<T> replacement) noexcept
    {
        if (RacesLeft > 0)
        {
            --RacesLeft;
            AtomicCell::store<std::memory_order_seq_cst, T>(address,
                                                            std::byteswap(static_cast<T>(RacingValue)));
        }
        return AtomicCell::compareExchange<T>(address, expected, replacement);
    }
};

} // namespace

TEST_CASE("AtomicAccess.addIsLittleEndianOnEveryHost", "[atomics]")
{
    // Add and sub carry across bytes, so they do not commute with a byte swap: on a big-endian host they run
    // as a compare-exchange loop. Both host orders run on every host, the one that is not this host's
    // simulated, and the bytes are checked as each host holds the little-endian value: a carry runs from byte
    // 0 up.
    forEachCell([&]<typename Cell>(std::type_identity<Cell>) {
        forEachHostOrder([&]<std::endian HostOrder>(std::integral_constant<std::endian, HostOrder>) {
            DYNAMIC_SECTION(cellName<Cell>()
                            << (HostOrder == std::endian::big ? ", big-endian" : ", little-endian"))
            {
                auto cell = Cell8 {};
                place<uint16_t, HostOrder>(cell, 0x00FF);
                CHECK(atomicReadModifyWrite<AtomicOperation::Add, uint16_t, HostOrder, Cell>(
                          cell.bytes.data(), uint32_t { 1 })
                      == 0x00FF);
                CHECK(std::ranges::equal(cell.bytes | std::views::take(2),
                                         bytesAsHostHolds<uint16_t, HostOrder>(0x0100)));
                CHECK(atomicReadModifyWrite<AtomicOperation::Sub, uint16_t, HostOrder, Cell>(
                          cell.bytes.data(), uint32_t { 1 })
                      == 0x0100);
                CHECK(std::ranges::equal(cell.bytes | std::views::take(2),
                                         bytesAsHostHolds<uint16_t, HostOrder>(0x00FF)));

                place<uint64_t, HostOrder>(cell, 0x0000'0000'FFFF'FFFF);
                CHECK(atomicReadModifyWrite<AtomicOperation::Add, uint64_t, HostOrder, Cell>(
                          cell.bytes.data(), uint64_t { 1 })
                      == 0x0000'0000'FFFF'FFFF);
                CHECK(cell.bytes == bytesAsHostHolds<uint64_t, HostOrder>(0x0000'0001'0000'0000));
                CHECK(atomicReadModifyWrite<AtomicOperation::Sub, uint64_t, HostOrder, Cell>(
                          cell.bytes.data(), uint64_t { 1 })
                      == 0x0000'0001'0000'0000);
                CHECK(cell.bytes == bytesAsHostHolds<uint64_t, HostOrder>(0x0000'0000'FFFF'FFFF));
            }
        });
    });
}

TEST_CASE("AtomicAccess.everyRowAgreesWithItsScalarKernel", "[atomics]")
{
    // Every AtomicAccessTable row, at its width and with its value type's operand, on every cell and both
    // host orders: a load reads, a store writes the wrapped operand, a compare-exchange writes where the
    // wrapped expected value matches, and a read-modify-write returns what the bytes held and writes its
    // kernel's result.
    forEachCell([&]<typename Cell>(std::type_identity<Cell>) {
        forEachHostOrder([&]<std::endian HostOrder>(std::integral_constant<std::endian, HostOrder>) {
            [&]<std::size_t... Index>(std::index_sequence<Index...>) {
                (
                    [&] {
                        constexpr auto Row = AtomicAccessTable[Index];
                        DYNAMIC_SECTION(
                            std::format("{}, {}, {} {} bytes",
                                        cellName<Cell>(),
                                        HostOrder == std::endian::big ? "big-endian" : "little-endian",
                                        atomicOperationRow(Row.operation).textStem,
                                        Row.widthBytes))
                        {
                            checkRow<Index, Cell, HostOrder>();
                        }
                    }(),
                    ...);
            }(std::make_index_sequence<AtomicAccessTable.size()> {});
        });
    });
}

TEST_CASE("AtomicAccess.cmpxchgWrapsExpected", "[atomics]")
{
    // A narrow compare-exchange wraps its expected value to its width before it compares (atomic.wast: an
    // expected 0x11111111 matches the byte 0x11 of i32.atomic.rmw8.cmpxchg_u), and its replacement too.
    forEachCell([&]<typename Cell>(std::type_identity<Cell>) {
        DYNAMIC_SECTION(cellName<Cell>())
        {
            auto cell = Cell8 {};
            place<uint64_t, std::endian::native>(cell, 0x1111'1111'1111'1111);
            CHECK(atomicCompareExchange<uint8_t, std::endian::native, Cell>(
                      cell.bytes.data(), uint32_t { 0x1111'1111 }, uint32_t { 0xCDCD'CDCD })
                  == 0x11);
            CHECK(valueIn<uint64_t, std::endian::native>(cell) == 0x1111'1111'1111'11CD);
            CHECK(
                atomicCompareExchange<uint32_t, std::endian::native, Cell>(
                    cell.bytes.data(), uint64_t { 0xFFFF'FFFF'1111'11CD }, uint64_t { 0xCABB'A6E5'CABB'A6E5 })
                == 0x1111'11CD);
            CHECK(valueIn<uint64_t, std::endian::native>(cell) == 0x1111'1111'CABB'A6E5);
            // An expected value that differs in the wrapped bytes does not match.
            CHECK(atomicCompareExchange<uint16_t, std::endian::native, Cell>(
                      cell.bytes.data(), uint64_t { 0xA6E6 }, uint64_t { 0 })
                  == 0xA6E5);
            CHECK(valueIn<uint64_t, std::endian::native>(cell) == 0x1111'1111'CABB'A6E5);
        }
    });
}

TEST_CASE("AtomicAccess.compareExchangeLoopRetriesAfterARace", "[atomics]")
{
    // On a big-endian host, add and sub are a compare-exchange loop: when another agent writes between its
    // load and its compare-exchange, it reloads and applies the operation to what that agent wrote, and
    // returns that.
    auto cell = Cell8 {};
    place<uint16_t, std::endian::big>(cell, 0x00FF);
    RacedOnceCell::RacesLeft = 1;
    CHECK(atomicReadModifyWrite<AtomicOperation::Add, uint16_t, std::endian::big, RacedOnceCell>(
              cell.bytes.data(), uint32_t { 1 })
          == RacedOnceCell::RacingValue);
    CHECK(RacedOnceCell::RacesLeft == 0);
    CHECK(valueIn<uint16_t, std::endian::big>(cell) == static_cast<uint16_t>(RacedOnceCell::RacingValue + 1));
}

TEST_CASE("AtomicAccess.isAlwaysLockFree", "[atomics]")
{
    // Every access to shared bytes is an atomic of 1, 2, 4 or 8 bytes that is always lock-free (D5), on the
    // cell this build uses and on every other it has.
    forEachCell([&]<typename Cell>(std::type_identity<Cell>) {
        static_assert(AtomicCellOperations<Cell>);
        static_assert(Cell::template IsAlwaysLockFree<uint8_t>);
        static_assert(Cell::template IsAlwaysLockFree<uint16_t>);
        static_assert(Cell::template IsAlwaysLockFree<uint32_t>);
        static_assert(Cell::template IsAlwaysLockFree<uint64_t>);
    });
    STATIC_CHECK(AtomicCell::IsAlwaysLockFree<uint64_t>);
}

TEST_CASE("AtomicAccess.maskedAddressIsZeroPastTheMemory")
{
    // The Spectre mask of an atomic's checked address (D9): an access past the memory's length runs at 0, a
    // speculative one included, and one within it at its own address, at either width.
    auto bytes = std::array<std::byte, 64> {};
    auto const memory = isoline::runtime::AtomicMemory { .base = bytes.data(),
                                                         .length = bytes.size(),
                                                         .sharing = isoline::binary::Sharing::Shared };
    for (auto const width: { uint64_t { 4 }, uint64_t { 8 } })
    {
        CAPTURE(width);
        CHECK(isoline::runtime::maskedAtomicAddress(0, memory, width) == 0);
        CHECK(isoline::runtime::maskedAtomicAddress(16, memory, width) == 16);
        CHECK(isoline::runtime::maskedAtomicAddress(bytes.size() - width, memory, width)
              == bytes.size() - width);
        CHECK(isoline::runtime::maskedAtomicAddress(bytes.size() - width + 1, memory, width) == 0);
        CHECK(isoline::runtime::maskedAtomicAddress(bytes.size(), memory, width) == 0);
        CHECK(isoline::runtime::maskedAtomicAddress(uint64_t { 1 } << 40, memory, width) == 0);
        CHECK(isoline::runtime::maskedAtomicAddress(~uint64_t { 0 } - 1, memory, width) == 0);
    }
}
