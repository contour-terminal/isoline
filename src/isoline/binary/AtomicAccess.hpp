// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>

#include <isoline/Features.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/meta/EnumRows.hpp>

// The threads proposal's atomic memory accesses, one row each: what every engine part (validator,
// interpreters, compilers) needs to know about an atomic load, store or read-modify-write, so that a
// new form is a row here and not a case in each of them.

namespace isoline::binary
{

/// What an atomic memory instruction does to the bytes it accesses.
enum class AtomicOperation : uint8_t
{
    Load,            ///< [address] -> [value]: reads the bytes.
    Store,           ///< [address value] -> []: writes the bytes.
    Add,             ///< [address value] -> [old]: writes old + value.
    Sub,             ///< [address value] -> [old]: writes old - value.
    And,             ///< [address value] -> [old]: writes old & value.
    Or,              ///< [address value] -> [old]: writes old | value.
    Xor,             ///< [address value] -> [old]: writes old ^ value.
    Exchange,        ///< [address value] -> [old]: writes value.
    CompareExchange, ///< [address expected replacement] -> [old]: writes replacement if old == expected.
};

/// The last AtomicOperation enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastAtomicOperation = AtomicOperation::CompareExchange;

/// How an atomic operation runs on a host whose byte order is not WebAssembly's little-endian (D6).
enum class ByteOrderRule : uint8_t
{
    /// The operation commutes with a byte swap: the operands are swapped, and one native atomic runs.
    CommutesWithSwap,
    /// It does not (a carry crosses bytes): a compare-exchange loop loads, swaps, operates, swaps and
    /// stores.
    NeedsCompareExchangeLoop,
};

/// How an atomic access lowers on a memory that is not shared (D3).
enum class UnsharedLowering : uint8_t
{
    Atomic, ///< As an atomic access, as on a shared memory.
    Plain,  ///< As a plain access: no other agent can observe an unshared memory. The alignment trap stays.
};

/// One atomic operation: how it runs on a big-endian host and how the text format names it.
struct AtomicOperationRow
{
    AtomicOperation operation; ///< The operation this row describes; equal to the row's index.
    ByteOrderRule byteOrder;   ///< How it runs on a big-endian host.
    /// Its name in the instruction's text: a load or store's after "atomic.", a read-modify-write's
    /// after "rmw<width>." (i32.atomic.rmw8.cmpxchg_u).
    std::string_view textStem;
};

/// Every atomic operation, one row per AtomicOperation enumerator, in enumerator order.
///
/// Loads, stores, the bitwise operations and both exchanges commute with a byte swap; add and sub do
/// not, as a carry runs from the least significant byte up.
inline constexpr auto AtomicOperationTable = std::to_array<AtomicOperationRow>({
    { .operation = AtomicOperation::Load, .byteOrder = ByteOrderRule::CommutesWithSwap, .textStem = "load" },
    { .operation = AtomicOperation::Store,
      .byteOrder = ByteOrderRule::CommutesWithSwap,
      .textStem = "store" },
    { .operation = AtomicOperation::Add,
      .byteOrder = ByteOrderRule::NeedsCompareExchangeLoop,
      .textStem = "add" },
    { .operation = AtomicOperation::Sub,
      .byteOrder = ByteOrderRule::NeedsCompareExchangeLoop,
      .textStem = "sub" },
    { .operation = AtomicOperation::And, .byteOrder = ByteOrderRule::CommutesWithSwap, .textStem = "and" },
    { .operation = AtomicOperation::Or, .byteOrder = ByteOrderRule::CommutesWithSwap, .textStem = "or" },
    { .operation = AtomicOperation::Xor, .byteOrder = ByteOrderRule::CommutesWithSwap, .textStem = "xor" },
    { .operation = AtomicOperation::Exchange,
      .byteOrder = ByteOrderRule::CommutesWithSwap,
      .textStem = "xchg" },
    { .operation = AtomicOperation::CompareExchange,
      .byteOrder = ByteOrderRule::CommutesWithSwap,
      .textStem = "cmpxchg" },
});

static_assert(meta::firstMisplacedRow<LastAtomicOperation>(AtomicOperationTable,
                                                           &AtomicOperationRow::operation)
                  == meta::NoMisplacedRow,
              "AtomicOperationTable must hold one row per AtomicOperation, at the index of its enumerator");

/// The table row describing @p operation.
/// @param operation The operation to look up.
/// @return Its row of AtomicOperationTable.
[[nodiscard]] constexpr AtomicOperationRow const& atomicOperationRow(AtomicOperation operation) noexcept
{
    return AtomicOperationTable[static_cast<std::size_t>(operation)];
}

/// One atomic load, store or read-modify-write instruction.
///
/// A narrow access (widthBytes below its value type's size) zero-extends the bytes it reads to the
/// value type, and wraps the operands it writes to its width; the threads proposal has no signed form.
struct AtomicAccessRow
{
    Opcode opcode;             ///< The instruction.
    AtomicOperation operation; ///< What it does to the bytes.
    uint8_t widthBytes;        ///< The bytes accessed: 1, 2, 4 or 8.
    ValueType value;           ///< The type of its operands and result: i32 or i64.
    UnsharedLowering unshared; ///< How it lowers on an unshared memory.

    /// The only alignment exponent the access may declare: log2 of its width. An atomic access must
    /// be naturally aligned exactly, never less.
    /// @return The exponent of its natural alignment.
    [[nodiscard]] constexpr uint32_t naturalAlignment() const noexcept
    {
        return static_cast<uint32_t>(std::countr_zero(widthBytes));
    }
};

namespace detail
{
    /// The row of an atomic @p operation on @p widthBytes bytes of a @p value operand. Every atomic
    /// lowers as a plain access on an unshared memory (D3).
    [[nodiscard]] consteval AtomicAccessRow atomicRow(Opcode opcode,
                                                      AtomicOperation operation,
                                                      uint8_t widthBytes,
                                                      ValueType value) noexcept
    {
        return AtomicAccessRow { .opcode = opcode,
                                 .operation = operation,
                                 .widthBytes = widthBytes,
                                 .value = value,
                                 .unshared = UnsharedLowering::Plain };
    }
} // namespace detail

/// Every atomic load, store and read-modify-write, one row per instruction, in Opcodes.def's order.
inline constexpr auto AtomicAccessTable = std::to_array<AtomicAccessRow>({
    detail::atomicRow(Opcode::I32AtomicLoad, AtomicOperation::Load, 4, I32),
    detail::atomicRow(Opcode::I64AtomicLoad, AtomicOperation::Load, 8, I64),
    detail::atomicRow(Opcode::I32AtomicLoad8U, AtomicOperation::Load, 1, I32),
    detail::atomicRow(Opcode::I32AtomicLoad16U, AtomicOperation::Load, 2, I32),
    detail::atomicRow(Opcode::I64AtomicLoad8U, AtomicOperation::Load, 1, I64),
    detail::atomicRow(Opcode::I64AtomicLoad16U, AtomicOperation::Load, 2, I64),
    detail::atomicRow(Opcode::I64AtomicLoad32U, AtomicOperation::Load, 4, I64),
    detail::atomicRow(Opcode::I32AtomicStore, AtomicOperation::Store, 4, I32),
    detail::atomicRow(Opcode::I64AtomicStore, AtomicOperation::Store, 8, I64),
    detail::atomicRow(Opcode::I32AtomicStore8, AtomicOperation::Store, 1, I32),
    detail::atomicRow(Opcode::I32AtomicStore16, AtomicOperation::Store, 2, I32),
    detail::atomicRow(Opcode::I64AtomicStore8, AtomicOperation::Store, 1, I64),
    detail::atomicRow(Opcode::I64AtomicStore16, AtomicOperation::Store, 2, I64),
    detail::atomicRow(Opcode::I64AtomicStore32, AtomicOperation::Store, 4, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWriteAdd, AtomicOperation::Add, 4, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWriteAdd, AtomicOperation::Add, 8, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite8AddU, AtomicOperation::Add, 1, I32),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite16AddU, AtomicOperation::Add, 2, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite8AddU, AtomicOperation::Add, 1, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite16AddU, AtomicOperation::Add, 2, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite32AddU, AtomicOperation::Add, 4, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWriteSub, AtomicOperation::Sub, 4, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWriteSub, AtomicOperation::Sub, 8, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite8SubU, AtomicOperation::Sub, 1, I32),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite16SubU, AtomicOperation::Sub, 2, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite8SubU, AtomicOperation::Sub, 1, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite16SubU, AtomicOperation::Sub, 2, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite32SubU, AtomicOperation::Sub, 4, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWriteAnd, AtomicOperation::And, 4, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWriteAnd, AtomicOperation::And, 8, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite8AndU, AtomicOperation::And, 1, I32),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite16AndU, AtomicOperation::And, 2, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite8AndU, AtomicOperation::And, 1, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite16AndU, AtomicOperation::And, 2, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite32AndU, AtomicOperation::And, 4, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWriteOr, AtomicOperation::Or, 4, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWriteOr, AtomicOperation::Or, 8, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite8OrU, AtomicOperation::Or, 1, I32),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite16OrU, AtomicOperation::Or, 2, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite8OrU, AtomicOperation::Or, 1, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite16OrU, AtomicOperation::Or, 2, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite32OrU, AtomicOperation::Or, 4, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWriteXor, AtomicOperation::Xor, 4, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWriteXor, AtomicOperation::Xor, 8, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite8XorU, AtomicOperation::Xor, 1, I32),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite16XorU, AtomicOperation::Xor, 2, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite8XorU, AtomicOperation::Xor, 1, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite16XorU, AtomicOperation::Xor, 2, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite32XorU, AtomicOperation::Xor, 4, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWriteExchange, AtomicOperation::Exchange, 4, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWriteExchange, AtomicOperation::Exchange, 8, I64),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite8ExchangeU, AtomicOperation::Exchange, 1, I32),
    detail::atomicRow(Opcode::I32AtomicReadModifyWrite16ExchangeU, AtomicOperation::Exchange, 2, I32),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite8ExchangeU, AtomicOperation::Exchange, 1, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite16ExchangeU, AtomicOperation::Exchange, 2, I64),
    detail::atomicRow(Opcode::I64AtomicReadModifyWrite32ExchangeU, AtomicOperation::Exchange, 4, I64),
    detail::atomicRow(
        Opcode::I32AtomicReadModifyWriteCompareExchange, AtomicOperation::CompareExchange, 4, I32),
    detail::atomicRow(
        Opcode::I64AtomicReadModifyWriteCompareExchange, AtomicOperation::CompareExchange, 8, I64),
    detail::atomicRow(
        Opcode::I32AtomicReadModifyWrite8CompareExchangeU, AtomicOperation::CompareExchange, 1, I32),
    detail::atomicRow(
        Opcode::I32AtomicReadModifyWrite16CompareExchangeU, AtomicOperation::CompareExchange, 2, I32),
    detail::atomicRow(
        Opcode::I64AtomicReadModifyWrite8CompareExchangeU, AtomicOperation::CompareExchange, 1, I64),
    detail::atomicRow(
        Opcode::I64AtomicReadModifyWrite16CompareExchangeU, AtomicOperation::CompareExchange, 2, I64),
    detail::atomicRow(
        Opcode::I64AtomicReadModifyWrite32CompareExchangeU, AtomicOperation::CompareExchange, 4, I64),
});

/// A threads instruction that is no atomic load, store or read-modify-write: wait, notify or the fence.
struct AtomicSynchronizationRow
{
    Opcode opcode; ///< The instruction.
    /// The bytes at its address it reads (4 or 8), naturally aligned; none for the fence, which takes no
    /// address.
    std::optional<uint8_t> widthBytes;
};

/// The threads instructions that have no AtomicAccessTable row, one row each: wait and notify, which
/// validation and execution type by code, and the fence, which accesses no memory.
inline constexpr auto AtomicSynchronizationTable = std::to_array<AtomicSynchronizationRow>({
    { .opcode = Opcode::MemoryAtomicNotify, .widthBytes = 4 },
    { .opcode = Opcode::MemoryAtomicWait32, .widthBytes = 4 },
    { .opcode = Opcode::MemoryAtomicWait64, .widthBytes = 8 },
    { .opcode = Opcode::AtomicFence, .widthBytes = std::nullopt },
});

namespace detail
{
    /// The size in bytes of an atomic access's value type, i32 or i64.
    [[nodiscard]] constexpr uint8_t atomicValueBytes(ValueType const& value) noexcept
    {
        return value.kind == ValueKind::I64 ? 8 : 4;
    }

    /// Whether every threads instruction has exactly one AtomicAccessTable row or is one of
    /// AtomicSynchronizationTable, which have none, and every row names a threads instruction.
    [[nodiscard]] consteval bool everyAtomicOpcodeHasOneRow() noexcept
    {
        for (auto const& row: OpcodeTable)
        {
            if (row.proposal != Feature::Threads)
                continue;
            auto const rows = std::ranges::count(AtomicAccessTable, row.opcode, &AtomicAccessRow::opcode);
            auto const synchronizes =
                std::ranges::find(AtomicSynchronizationTable, row.opcode, &AtomicSynchronizationRow::opcode)
                != AtomicSynchronizationTable.end();
            if (rows != (synchronizes ? 0 : 1))
                return false;
        }
        return std::ranges::all_of(AtomicAccessTable, [](AtomicAccessRow const& row) {
            return OpcodeTable[static_cast<std::size_t>(row.opcode)].proposal == Feature::Threads;
        });
    }

    /// Whether every row accesses 1, 2, 4 or 8 bytes of an i32 or i64, no more than its value type
    /// holds.
    [[nodiscard]] consteval bool everyAtomicWidthFits() noexcept
    {
        return std::ranges::all_of(AtomicAccessTable, [](AtomicAccessRow const& row) {
            return (row.value == I32 || row.value == I64) && std::has_single_bit(row.widthBytes)
                   && row.widthBytes <= atomicValueBytes(row.value);
        });
    }
} // namespace detail

static_assert(detail::everyAtomicOpcodeHasOneRow(),
              "every threads instruction but wait, notify and the fence has one AtomicAccessTable row");
static_assert(detail::everyAtomicWidthFits(),
              "AtomicAccessTable widths are 1, 2, 4 or 8 bytes of an i32 or i64, and fit their value type");

namespace detail
{
    /// One more than the AtomicAccessTable row of each opcode, by opcode; 0 for an opcode that is no
    /// atomic access.
    inline constexpr auto AtomicAccessRowByOpcode = [] {
        auto rows = std::array<uint8_t, OpcodeCount> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, AtomicAccessTable.size()))
            rows.at(static_cast<std::size_t>(AtomicAccessTable[index].opcode)) =
                static_cast<uint8_t>(index + 1);
        return rows;
    }();
} // namespace detail

/// The atomic load, store or read-modify-write @p opcode is, in constant time.
/// @param opcode The instruction.
/// @return Its row of AtomicAccessTable, or nullptr when it is no atomic access.
[[nodiscard]] constexpr AtomicAccessRow const* atomicAccessOf(Opcode opcode) noexcept
{
    auto const row = detail::AtomicAccessRowByOpcode[static_cast<std::size_t>(opcode)];
    return row == 0 ? nullptr : &AtomicAccessTable[row - 1U];
}

/// The only alignment exponent a text memory argument leaves implicit: log2 of the bytes @p opcode
/// accesses, for a plain load or store (MemoryAccessTable), an atomic access (AtomicAccessTable), or wait
/// and notify (AtomicSynchronizationTable).
/// @param opcode The instruction.
/// @return The exponent, or nullopt when the instruction takes no memory argument.
[[nodiscard]] constexpr std::optional<uint32_t> naturalAlignmentOf(Opcode opcode) noexcept
{
    if (auto const* access = memoryAccessOf(opcode))
        return access->naturalAlignment();
    if (auto const* atomic = atomicAccessOf(opcode))
        return atomic->naturalAlignment();
    auto const synchronization =
        std::ranges::find(AtomicSynchronizationTable, opcode, &AtomicSynchronizationRow::opcode);
    if (synchronization == AtomicSynchronizationTable.end())
        return std::nullopt;
    return synchronization->widthBytes.transform(
        [](uint8_t width) { return static_cast<uint32_t>(std::countr_zero(width)); });
}

} // namespace isoline::binary
