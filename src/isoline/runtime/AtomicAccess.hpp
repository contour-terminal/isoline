// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <type_traits>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/runtime/AtomicSupport.hpp>
#include <isoline/runtime/Value.hpp>

#if ISOLINE_HAS_INTERLOCKED_INTRINSICS && !ISOLINE_HAS_STD_ATOMIC_REF && !ISOLINE_HAS_GNU_ATOMIC_BUILTINS
    #include <intrin.h>
#endif

// The primitives every access to a shared linear memory's bytes goes through (plan D3, D5, D6): the atomic
// instructions, sequentially consistent, and the plain accesses, relaxed, so that a racing guest is never a
// data race in Isoline's own code. Each access is an atomic of a width that is always lock-free (1, 2, 4 or 8
// bytes), naturally aligned. WebAssembly memory is little-endian on every host: each typed primitive takes
// the host's byte order as a parameter, so that tests run a big-endian host's path on every host.

namespace isoline::runtime
{

/// The widths an atomic access to linear memory has: the unsigned integers of 1, 2, 4 and 8 bytes.
template <typename T>
concept AtomicWidth = std::same_as<T, uint8_t> || std::same_as<T, uint16_t> || std::same_as<T, uint32_t>
                      || std::same_as<T, uint64_t>;

/// A byte order a host can have: the order of an access's template, never a mixed one.
template <std::endian Order>
concept AtomicHostOrder = Order == std::endian::little || Order == std::endian::big;

/// What a cell's operations do, the only memory orders the primitives use: relaxed for a plain access to
/// shared bytes, sequentially consistent for an atomic instruction (D3).
template <std::memory_order Order>
concept AccessOrder = Order == std::memory_order_relaxed || Order == std::memory_order_seq_cst;

/// One way to reach naturally aligned bytes atomically, as static operations on a width T at an address
/// aligned to sizeof(T). Every operation but a load and a store is sequentially consistent, and each returns
/// what the bytes held before; none swaps bytes: the cell sees the host's own order.
template <typename Cell>
concept AtomicCellOperations = requires(std::byte* address, std::byte const* constAddress, uint32_t value) {
    { Cell::template load<std::memory_order_relaxed, uint32_t>(constAddress) } -> std::same_as<uint32_t>;
    Cell::template store<std::memory_order_relaxed, uint32_t>(address, value);
    { Cell::template exchange<uint32_t>(address, value) } -> std::same_as<uint32_t>;
    { Cell::template compareExchange<uint32_t>(address, value, value) } -> std::same_as<uint32_t>;
    { Cell::template fetchAdd<uint32_t>(address, value) } -> std::same_as<uint32_t>;
    { Cell::template fetchSub<uint32_t>(address, value) } -> std::same_as<uint32_t>;
    { Cell::template fetchAnd<uint32_t>(address, value) } -> std::same_as<uint32_t>;
    { Cell::template fetchOr<uint32_t>(address, value) } -> std::same_as<uint32_t>;
    { Cell::template fetchXor<uint32_t>(address, value) } -> std::same_as<uint32_t>;
};

namespace detail
{
    /// The T at @p address, which the bytes of linear memory implicitly hold.
    template <AtomicWidth T>
    [[nodiscard]] T* cellAt(std::byte const* address) noexcept
    {
        return reinterpret_cast<T*>(const_cast<std::byte*>(address));
    }
} // namespace detail

#if ISOLINE_HAS_STD_ATOMIC_REF
/// The cell of std::atomic_ref, the path every compiler whose probe passes takes.
struct StandardAtomicCell
{
    /// Whether an atomic of T is lock-free on every host of the build's target.
    template <AtomicWidth T>
    static constexpr bool IsAlwaysLockFree = std::atomic_ref<T>::is_always_lock_free;

    /// The T at @p address, read with @p Order.
    template <std::memory_order Order, AtomicWidth T>
        requires AccessOrder<Order>
    [[nodiscard]] static T load(std::byte const* address) noexcept
    {
        return std::atomic_ref<T> { *detail::cellAt<T>(address) }.load(Order);
    }

    /// Writes @p value at @p address with @p Order.
    template <std::memory_order Order, AtomicWidth T>
        requires AccessOrder<Order>
    static void store(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        std::atomic_ref<T> { *detail::cellAt<T>(address) }.store(value, Order);
    }

    /// Writes @p value at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T exchange(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return std::atomic_ref<T> { *detail::cellAt<T>(address) }.exchange(value);
    }

    /// Writes @p replacement at @p address where it holds @p expected; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T compareExchange(std::byte* address,
                                           std::type_identity_t<T> expected,
                                           std::type_identity_t<T> replacement) noexcept
    {
        std::atomic_ref<T> { *detail::cellAt<T>(address) }.compare_exchange_strong(expected, replacement);
        return expected;
    }

    /// Adds @p value to the T at @p address, wrapping; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchAdd(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return std::atomic_ref<T> { *detail::cellAt<T>(address) }.fetch_add(value);
    }

    /// Subtracts @p value from the T at @p address, wrapping; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchSub(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return std::atomic_ref<T> { *detail::cellAt<T>(address) }.fetch_sub(value);
    }

    /// Ands @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchAnd(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return std::atomic_ref<T> { *detail::cellAt<T>(address) }.fetch_and(value);
    }

    /// Ors @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchOr(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return std::atomic_ref<T> { *detail::cellAt<T>(address) }.fetch_or(value);
    }

    /// Xors @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchXor(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return std::atomic_ref<T> { *detail::cellAt<T>(address) }.fetch_xor(value);
    }
};
#endif

#if ISOLINE_HAS_GNU_ATOMIC_BUILTINS
/// The cell of the GNU __atomic builtins: the fallback of a GNU-compatible compiler without std::atomic_ref,
/// and tested beside it wherever both exist. The builtins' orders are std::memory_order's values.
struct BuiltinAtomicCell
{
    /// Whether an atomic of T is lock-free on every host of the build's target.
    template <AtomicWidth T>
    static constexpr bool IsAlwaysLockFree = __atomic_always_lock_free(sizeof(T), nullptr);

    /// The T at @p address, read with @p Order.
    template <std::memory_order Order, AtomicWidth T>
        requires AccessOrder<Order>
    [[nodiscard]] static T load(std::byte const* address) noexcept
    {
        return __atomic_load_n(detail::cellAt<T>(address), static_cast<int>(Order));
    }

    /// Writes @p value at @p address with @p Order.
    template <std::memory_order Order, AtomicWidth T>
        requires AccessOrder<Order>
    static void store(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        __atomic_store_n(detail::cellAt<T>(address), value, static_cast<int>(Order));
    }

    /// Writes @p value at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T exchange(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return __atomic_exchange_n(detail::cellAt<T>(address), value, __ATOMIC_SEQ_CST);
    }

    /// Writes @p replacement at @p address where it holds @p expected; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T compareExchange(std::byte* address,
                                           std::type_identity_t<T> expected,
                                           std::type_identity_t<T> replacement) noexcept
    {
        __atomic_compare_exchange_n(
            detail::cellAt<T>(address), &expected, replacement, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        return expected;
    }

    /// Adds @p value to the T at @p address, wrapping; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchAdd(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return __atomic_fetch_add(detail::cellAt<T>(address), value, __ATOMIC_SEQ_CST);
    }

    /// Subtracts @p value from the T at @p address, wrapping; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchSub(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return __atomic_fetch_sub(detail::cellAt<T>(address), value, __ATOMIC_SEQ_CST);
    }

    /// Ands @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchAnd(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return __atomic_fetch_and(detail::cellAt<T>(address), value, __ATOMIC_SEQ_CST);
    }

    /// Ors @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchOr(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return __atomic_fetch_or(detail::cellAt<T>(address), value, __ATOMIC_SEQ_CST);
    }

    /// Xors @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchXor(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return __atomic_fetch_xor(detail::cellAt<T>(address), value, __ATOMIC_SEQ_CST);
    }
};
#endif

#if ISOLINE_HAS_INTERLOCKED_INTRINSICS && !ISOLINE_HAS_STD_ATOMIC_REF && !ISOLINE_HAS_GNU_ATOMIC_BUILTINS
/// The cell of MSVC's _Interlocked intrinsics: the fallback of an MSVC-compatible compiler without
/// std::atomic_ref. Every interlocked intrinsic is a full barrier, so the sequentially consistent operations
/// are one each; a relaxed access is a volatile one (__iso_volatile_*), which MSVC never tears at its natural
/// alignment, and a sequentially consistent load is a compare-exchange that writes nothing new.
struct InterlockedAtomicCell
{
    /// Whether an atomic of T is lock-free on every host of the build's target: every width has an
    /// interlocked intrinsic on x86-64 and arm64.
    template <AtomicWidth T>
    static constexpr bool IsAlwaysLockFree = true;

  private:
    /// The integer MSVC's intrinsics of T's width take.
    template <AtomicWidth T>
    using Native = std::conditional_t<
        sizeof(T) == 1,
        char,
        std::conditional_t<sizeof(T) == 2, short, std::conditional_t<sizeof(T) == 4, long, __int64>>>;

    template <AtomicWidth T>
    [[nodiscard]] static Native<T> volatile* nativeAt(std::byte const* address) noexcept
    {
        return reinterpret_cast<Native<T> volatile*>(const_cast<std::byte*>(address));
    }

    template <AtomicWidth T>
    [[nodiscard]] static Native<T> native(T value) noexcept
    {
        return std::bit_cast<Native<T>>(value);
    }

    template <AtomicWidth T>
    [[nodiscard]] static T unsignedOf(Native<T> value) noexcept
    {
        return std::bit_cast<T>(value);
    }

  public:
    /// The T at @p address, read with @p Order.
    template <std::memory_order Order, AtomicWidth T>
        requires AccessOrder<Order>
    [[nodiscard]] static T load(std::byte const* address) noexcept
    {
        if constexpr (Order == std::memory_order_seq_cst)
            return compareExchange<T>(const_cast<std::byte*>(address), 0, 0);
        else if constexpr (sizeof(T) == 1)
            return unsignedOf<T>(__iso_volatile_load8(nativeAt<T>(address)));
        else if constexpr (sizeof(T) == 2)
            return unsignedOf<T>(__iso_volatile_load16(nativeAt<T>(address)));
        else if constexpr (sizeof(T) == 4)
            return std::bit_cast<T>(__iso_volatile_load32(reinterpret_cast<int const volatile*>(address)));
        else
            return unsignedOf<T>(__iso_volatile_load64(nativeAt<T>(address)));
    }

    /// Writes @p value at @p address with @p Order.
    template <std::memory_order Order, AtomicWidth T>
        requires AccessOrder<Order>
    static void store(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        if constexpr (Order == std::memory_order_seq_cst)
            static_cast<void>(exchange<T>(address, value));
        else if constexpr (sizeof(T) == 1)
            __iso_volatile_store8(nativeAt<T>(address), native<T>(value));
        else if constexpr (sizeof(T) == 2)
            __iso_volatile_store16(nativeAt<T>(address), native<T>(value));
        else if constexpr (sizeof(T) == 4)
            __iso_volatile_store32(reinterpret_cast<int volatile*>(address), std::bit_cast<int>(value));
        else
            __iso_volatile_store64(nativeAt<T>(address), native<T>(value));
    }

    /// Writes @p value at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T exchange(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        if constexpr (sizeof(T) == 1)
            return unsignedOf<T>(_InterlockedExchange8(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 2)
            return unsignedOf<T>(_InterlockedExchange16(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 4)
            return unsignedOf<T>(_InterlockedExchange(nativeAt<T>(address), native<T>(value)));
        else
            return unsignedOf<T>(_InterlockedExchange64(nativeAt<T>(address), native<T>(value)));
    }

    /// Writes @p replacement at @p address where it holds @p expected; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T compareExchange(std::byte* address,
                                           std::type_identity_t<T> expected,
                                           std::type_identity_t<T> replacement) noexcept
    {
        auto* const cell = nativeAt<T>(address);
        if constexpr (sizeof(T) == 1)
            return unsignedOf<T>(
                _InterlockedCompareExchange8(cell, native<T>(replacement), native<T>(expected)));
        else if constexpr (sizeof(T) == 2)
            return unsignedOf<T>(
                _InterlockedCompareExchange16(cell, native<T>(replacement), native<T>(expected)));
        else if constexpr (sizeof(T) == 4)
            return unsignedOf<T>(
                _InterlockedCompareExchange(cell, native<T>(replacement), native<T>(expected)));
        else
            return unsignedOf<T>(
                _InterlockedCompareExchange64(cell, native<T>(replacement), native<T>(expected)));
    }

    /// Adds @p value to the T at @p address, wrapping; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchAdd(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        if constexpr (sizeof(T) == 1)
            return unsignedOf<T>(_InterlockedExchangeAdd8(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 2)
            return unsignedOf<T>(_InterlockedExchangeAdd16(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 4)
            return unsignedOf<T>(_InterlockedExchangeAdd(nativeAt<T>(address), native<T>(value)));
        else
            return unsignedOf<T>(_InterlockedExchangeAdd64(nativeAt<T>(address), native<T>(value)));
    }

    /// Subtracts @p value from the T at @p address, wrapping; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchSub(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        return fetchAdd<T>(address, static_cast<T>(T { 0 } - value));
    }

    /// Ands @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchAnd(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        if constexpr (sizeof(T) == 1)
            return unsignedOf<T>(_InterlockedAnd8(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 2)
            return unsignedOf<T>(_InterlockedAnd16(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 4)
            return unsignedOf<T>(_InterlockedAnd(nativeAt<T>(address), native<T>(value)));
        else
            return unsignedOf<T>(_InterlockedAnd64(nativeAt<T>(address), native<T>(value)));
    }

    /// Ors @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchOr(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        if constexpr (sizeof(T) == 1)
            return unsignedOf<T>(_InterlockedOr8(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 2)
            return unsignedOf<T>(_InterlockedOr16(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 4)
            return unsignedOf<T>(_InterlockedOr(nativeAt<T>(address), native<T>(value)));
        else
            return unsignedOf<T>(_InterlockedOr64(nativeAt<T>(address), native<T>(value)));
    }

    /// Xors @p value into the T at @p address; returns what it held.
    template <AtomicWidth T>
    [[nodiscard]] static T fetchXor(std::byte* address, std::type_identity_t<T> value) noexcept
    {
        if constexpr (sizeof(T) == 1)
            return unsignedOf<T>(_InterlockedXor8(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 2)
            return unsignedOf<T>(_InterlockedXor16(nativeAt<T>(address), native<T>(value)));
        else if constexpr (sizeof(T) == 4)
            return unsignedOf<T>(_InterlockedXor(nativeAt<T>(address), native<T>(value)));
        else
            return unsignedOf<T>(_InterlockedXor64(nativeAt<T>(address), native<T>(value)));
    }
};
#endif

/// The cell this build reaches shared bytes through: std::atomic_ref where the probe passes, else the
/// compiler's own builtins (src/isoline/CMakeLists.txt, runtime/AtomicSupport.hpp).
#if ISOLINE_HAS_STD_ATOMIC_REF
using AtomicCell = StandardAtomicCell;
#elif ISOLINE_HAS_GNU_ATOMIC_BUILTINS
using AtomicCell = BuiltinAtomicCell;
#elif ISOLINE_HAS_INTERLOCKED_INTRINSICS
using AtomicCell = InterlockedAtomicCell;
#else
    #error \
        "no way to reach shared memory atomically: neither std::atomic_ref, the GNU builtins nor _Interlocked*"
#endif

static_assert(AtomicCellOperations<AtomicCell>);
static_assert(
    AtomicCell::IsAlwaysLockFree<uint8_t> && AtomicCell::IsAlwaysLockFree<uint16_t>
        && AtomicCell::IsAlwaysLockFree<uint32_t> && AtomicCell::IsAlwaysLockFree<uint64_t>,
    "every access to shared bytes is an atomic of 1, 2, 4 or 8 bytes that is always lock-free (D5)");

/// The bytes of @p value in the other order where @p HostOrder is big-endian: how a little-endian
/// WebAssembly value and the host's view of its bytes convert, both ways.
template <AtomicWidth T, std::endian HostOrder>
    requires AtomicHostOrder<HostOrder>
[[nodiscard]] constexpr T littleEndianOnHost(T value) noexcept
{
    if constexpr (HostOrder == std::endian::big)
        return std::byteswap(value);
    else
        return value;
}

/// What a read-modify-write @p Operation writes, given what the bytes held and the operand: the scalar
/// kernel of its AtomicOperationTable row, on WebAssembly's values.
template <binary::AtomicOperation Operation, AtomicWidth T>
[[nodiscard]] constexpr T applyAtomicOperation(T old, T operand) noexcept
{
    using enum binary::AtomicOperation;
    if constexpr (Operation == Add)
        return static_cast<T>(old + operand);
    else if constexpr (Operation == Sub)
        return static_cast<T>(old - operand);
    else if constexpr (Operation == And)
        return static_cast<T>(old & operand);
    else if constexpr (Operation == Or)
        return static_cast<T>(old | operand);
    else if constexpr (Operation == Xor)
        return static_cast<T>(old ^ operand);
    else
    {
        static_assert(Operation == Exchange, "a read-modify-write of one operand");
        return operand;
    }
}

namespace detail
{
    /// The cell's native read-modify-write of @p Operation on what the host stores.
    template <binary::AtomicOperation Operation, AtomicWidth T, typename Cell>
    [[nodiscard]] T nativeReadModifyWrite(std::byte* address, T operand) noexcept
    {
        using enum binary::AtomicOperation;
        if constexpr (Operation == Add)
            return Cell::template fetchAdd<T>(address, operand);
        else if constexpr (Operation == Sub)
            return Cell::template fetchSub<T>(address, operand);
        else if constexpr (Operation == And)
            return Cell::template fetchAnd<T>(address, operand);
        else if constexpr (Operation == Or)
            return Cell::template fetchOr<T>(address, operand);
        else if constexpr (Operation == Xor)
            return Cell::template fetchXor<T>(address, operand);
        else
            return Cell::template exchange<T>(address, operand);
    }

    /// Whether @p address is aligned to @p bytes, a power of two.
    [[nodiscard]] inline bool isAligned(std::byte const* address, std::size_t bytes) noexcept
    {
        return (reinterpret_cast<std::uintptr_t>(address) & (bytes - 1)) == 0;
    }
} // namespace detail

/// A sequentially consistent atomic load of the little-endian WebAssembly value at @p address.
/// @tparam T The access's width.
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param address The first byte, aligned to sizeof(T).
/// @return The value, zero-extended by the caller to its value type.
template <AtomicWidth T, std::endian HostOrder = std::endian::native, typename Cell = AtomicCell>
    requires AtomicHostOrder<HostOrder>
[[nodiscard]] T atomicLoad(std::byte const* address) noexcept
{
    return littleEndianOnHost<T, HostOrder>(Cell::template load<std::memory_order_seq_cst, T>(address));
}

/// A sequentially consistent atomic store of @p value, wrapped to T, as little-endian bytes at @p address.
/// @tparam T The access's width.
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param address The first byte, aligned to sizeof(T).
/// @param value The value; an i64 operand of a narrower store wraps.
template <AtomicWidth T,
          std::endian HostOrder = std::endian::native,
          typename Cell = AtomicCell,
          std::unsigned_integral Operand>
    requires AtomicHostOrder<HostOrder> && (sizeof(Operand) >= sizeof(T))
void atomicStore(std::byte* address, Operand value) noexcept
{
    Cell::template store<std::memory_order_seq_cst, T>(
        address, littleEndianOnHost<T, HostOrder>(static_cast<T>(value)));
}

/// A sequentially consistent atomic read-modify-write @p Operation of the little-endian WebAssembly value at
/// @p address: add, sub, and, or, xor or xchg (an AtomicOperationTable row of one operand and one result).
///
/// An operation that commutes with a byte swap runs as one native atomic on swapped operands; one that does
/// not (a carry crosses bytes) runs, where the host is big-endian, as a compare-exchange loop that swaps,
/// operates and swaps back (D6, the row's byteOrder column).
/// @tparam Operation The operation.
/// @tparam T The access's width.
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param address The first byte, aligned to sizeof(T).
/// @param operand The operand, wrapped to T.
/// @return What the bytes held before, as a WebAssembly value.
template <binary::AtomicOperation Operation,
          AtomicWidth T,
          std::endian HostOrder = std::endian::native,
          typename Cell = AtomicCell,
          std::unsigned_integral Operand>
    requires AtomicHostOrder<HostOrder> && (sizeof(Operand) >= sizeof(T))
             && (binary::atomicOperationRow(Operation).valueOperands == 1)
             && (binary::atomicOperationRow(Operation).valueResults == 1)
[[nodiscard]] T atomicReadModifyWrite(std::byte* address, Operand operand) noexcept
{
    auto const value = static_cast<T>(operand);
    if constexpr (HostOrder == std::endian::big
                  && binary::atomicOperationRow(Operation).byteOrder
                         == binary::ByteOrderRule::NeedsCompareExchangeLoop)
    {
        auto observed = Cell::template load<std::memory_order_relaxed, T>(address);
        while (true)
        {
            auto const next = littleEndianOnHost<T, HostOrder>(
                applyAtomicOperation<Operation, T>(littleEndianOnHost<T, HostOrder>(observed), value));
            auto const old = Cell::template compareExchange<T>(address, observed, next);
            if (old == observed)
                return littleEndianOnHost<T, HostOrder>(old);
            observed = old;
        }
    }
    else
        return littleEndianOnHost<T, HostOrder>(detail::nativeReadModifyWrite<Operation, T, Cell>(
            address, littleEndianOnHost<T, HostOrder>(value)));
}

/// A sequentially consistent atomic compare-exchange of the little-endian WebAssembly value at @p address:
/// writes @p replacement where the bytes hold @p expected. Both operands wrap to T first, so an i64 operand
/// of a narrower access compares by its low bytes only, as the threads proposal says.
/// @tparam T The access's width.
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param address The first byte, aligned to sizeof(T).
/// @param expected What the bytes must hold.
/// @param replacement What they then hold.
/// @return What the bytes held before, as a WebAssembly value.
template <AtomicWidth T,
          std::endian HostOrder = std::endian::native,
          typename Cell = AtomicCell,
          std::unsigned_integral Operand>
    requires AtomicHostOrder<HostOrder> && (sizeof(Operand) >= sizeof(T))
[[nodiscard]] T atomicCompareExchange(std::byte* address, Operand expected, Operand replacement) noexcept
{
    return littleEndianOnHost<T, HostOrder>(
        Cell::template compareExchange<T>(address,
                                          littleEndianOnHost<T, HostOrder>(static_cast<T>(expected)),
                                          littleEndianOnHost<T, HostOrder>(static_cast<T>(replacement))));
}

/// The steps a plain access to shared bytes, or a bulk operation, is made of: relaxed atomic loads and stores
/// of naturally aligned widths, in the host's own byte order. A test counts them through a double of its own.
struct RelaxedSharedSteps
{
    /// The T at @p address, aligned to sizeof(T), read relaxed.
    template <AtomicWidth T>
    [[nodiscard]] T load(std::byte const* address) const noexcept
    {
        return AtomicCell::load<std::memory_order_relaxed, T>(address);
    }

    /// Writes @p value at @p address, aligned to sizeof(T), relaxed.
    template <AtomicWidth T>
    void store(std::byte* address, std::type_identity_t<T> value) const noexcept
    {
        AtomicCell::store<std::memory_order_relaxed, T>(address, value);
    }
};

/// A relaxed plain load of the little-endian WebAssembly value at @p address in a shared memory: one access
/// where @p address is aligned to sizeof(T), else one per byte, composed in WebAssembly's order (D5).
/// @tparam T The access's width.
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param address The first byte; any alignment.
/// @param steps The steps it is made of.
/// @return The value.
template <AtomicWidth T, std::endian HostOrder = std::endian::native, typename Steps = RelaxedSharedSteps>
    requires AtomicHostOrder<HostOrder>
[[nodiscard]] T sharedPlainLoad(std::byte const* address, Steps const& steps = {}) noexcept
{
    if (detail::isAligned(address, sizeof(T)))
        return littleEndianOnHost<T, HostOrder>(steps.template load<T>(address));
    auto value = T {};
    for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
        value |= static_cast<T>(T { steps.template load<uint8_t>(address + index) } << (8U * index));
    return value;
}

/// A relaxed plain store of @p value, wrapped to T, as little-endian bytes at @p address in a shared memory:
/// one access where @p address is aligned to sizeof(T), else one per byte (D5).
/// @tparam T The access's width.
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param address The first byte; any alignment.
/// @param value The value.
/// @param steps The steps it is made of.
template <AtomicWidth T, std::endian HostOrder = std::endian::native, typename Steps = RelaxedSharedSteps>
    requires AtomicHostOrder<HostOrder>
void sharedPlainStore(std::byte* address, std::type_identity_t<T> value, Steps const& steps = {}) noexcept
{
    if (detail::isAligned(address, sizeof(T)))
    {
        steps.template store<T>(address, littleEndianOnHost<T, HostOrder>(value));
        return;
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
        steps.template store<uint8_t>(address + index, static_cast<uint8_t>(value >> (8U * index)));
}

/// A relaxed v128 load from a shared memory: two 8-byte accesses where @p address is 8-aligned, else one per
/// byte, as no portable lock-free 16-byte atomic exists (D5).
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param address The first byte; any alignment.
/// @param steps The steps it is made of.
/// @return The vector, byte 0 the lowest byte of lane 0.
template <std::endian HostOrder = std::endian::native, typename Steps = RelaxedSharedSteps>
    requires AtomicHostOrder<HostOrder>
[[nodiscard]] V128 sharedVectorLoadWith(std::byte const* address, Steps const& steps) noexcept
{
    return V128 { .lanes = { sharedPlainLoad<uint64_t, HostOrder>(address, steps),
                             sharedPlainLoad<uint64_t, HostOrder>(address + 8, steps) } };
}

/// A relaxed v128 store to a shared memory: two 8-byte accesses where @p address is 8-aligned, else one per
/// byte (D5).
/// @tparam HostOrder The host's byte order; native unless a test simulates the other.
/// @param address The first byte; any alignment.
/// @param value The vector.
/// @param steps The steps it is made of.
template <std::endian HostOrder = std::endian::native, typename Steps = RelaxedSharedSteps>
    requires AtomicHostOrder<HostOrder>
void sharedVectorStoreWith(std::byte* address, V128 value, Steps const& steps) noexcept
{
    sharedPlainStore<uint64_t, HostOrder>(address, value.lanes[0], steps);
    sharedPlainStore<uint64_t, HostOrder>(address + 8, value.lanes[1], steps);
}

/// A relaxed v128 load from a shared memory (sharedVectorLoadWith()) through the relaxed steps.
/// @param address The first byte; any alignment.
/// @return The vector.
[[nodiscard]] V128 sharedVectorLoad(std::byte const* address) noexcept;

/// A relaxed v128 store to a shared memory (sharedVectorStoreWith()) through the relaxed steps.
/// @param address The first byte; any alignment.
/// @param value The vector.
void sharedVectorStore(std::byte* address, V128 value) noexcept;

} // namespace isoline::runtime
