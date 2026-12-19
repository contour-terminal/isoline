// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/AtomicTrapOrder.hpp>
#include <isoline/runtime/Trap.hpp>

// What an atomic access does once its address is checked, and how its address is checked, each once for every
// engine that runs it out of line (runtime::executeAtomicAccess(), runtime::checkAtomicAddress()) and inline
// (the interpreter's InlineAtomics operations): one template per (binary::AtomicOperation, width), so that an
// inline caller instantiates exactly its own access.

namespace isoline::runtime
{

/// Where a threads instruction's access lies, against its memory's length, as its caller works it out for
/// its address type.
enum class AtomicExtent : uint8_t
{
    Within, ///< Every byte it accesses lies below the length.
    Beyond, ///< A byte it accesses lies at or past the length, or its effective address overflowed.
};

/// What AtomicTrapOrderTable's checks read of a threads instruction's effective address.
struct AtomicAddressFacts
{
    uint64_t effective;      ///< The effective address, its low bits the true sum's.
    uint32_t width;          ///< The bytes it accesses, a power of two.
    binary::Sharing sharing; ///< Whether its memory is shared.
    AtomicExtent extent;     ///< Whether the access lies within its memory's length.
};

/// The trap of the first check of @p use's AtomicTrapOrderTable row that @p facts fail.
/// @param use The kind of instruction.
/// @param facts Its effective address, width, memory's sharing and extent.
/// @return The trap code of the first check that fails, or nullopt when every check passes.
[[nodiscard]] constexpr std::optional<TrapCode> firstFailedAtomicCheck(
    AtomicAddressUse use, AtomicAddressFacts const& facts) noexcept
{
    return firstFailedAtomicCheck(use, [&facts](AtomicCheck check) {
        switch (check)
        {
            case AtomicCheck::Alignment: return (facts.effective & (uint64_t { facts.width } - 1)) != 0;
            case AtomicCheck::Sharing: return facts.sharing != binary::Sharing::Shared;
            case AtomicCheck::Bounds: return facts.extent == AtomicExtent::Beyond;
        }
        return true; // uncovered(exhaustive-switch)
    });
}

/// The little-endian T at @p address, read plainly: an access to an unshared memory, which no other agent
/// reaches (binary::UnsharedLowering::Plain).
/// @param address The first byte; any alignment.
/// @return The integer.
template <AtomicWidth T>
[[nodiscard]] T plainLoad(std::byte const* address) noexcept
{
    auto value = T {};
    std::memcpy(&value, address, sizeof(T));
    return littleEndianOnHost<T, std::endian::native>(value);
}

/// Writes @p value at @p address as little-endian bytes, plainly, as plainLoad() reads them.
/// @param address The first byte; any alignment.
/// @param value The integer.
template <AtomicWidth T>
void plainStore(std::byte* address, std::type_identity_t<T> value) noexcept
{
    value = littleEndianOnHost<T, std::endian::native>(value);
    std::memcpy(address, &value, sizeof(T));
}

/// Atomic access @p Operation of a T on a shared memory at @p address, aligned and in bounds: one
/// sequentially consistent primitive.
/// @param address The first byte.
/// @param operand What a store or a read-modify-write writes, or what a compare-exchange expects; a load
///                reads none.
/// @param replacement What a compare-exchange writes; every other access reads none.
/// @return What the bytes held; 0 for a store.
template <binary::AtomicOperation Operation, AtomicWidth T>
[[nodiscard]] T sharedAtomicKernel(std::byte* address, T operand, T replacement) noexcept
{
    using enum binary::AtomicOperation;
    if constexpr (Operation == Load)
        return atomicLoad<T>(address);
    else if constexpr (Operation == Store)
    {
        atomicStore<T>(address, operand);
        return T {};
    }
    else if constexpr (Operation == CompareExchange)
        return atomicCompareExchange<T>(address, operand, replacement);
    else
        return atomicReadModifyWrite<Operation, T>(address, operand);
}

/// Atomic access @p Operation of a T on an unshared memory at @p address, aligned and in bounds: a plain
/// read, then a plain write of what the operation's scalar kernel makes of it
/// (binary::UnsharedLowering::Plain).
/// @param address The first byte.
/// @param operand As sharedAtomicKernel()'s.
/// @param replacement As sharedAtomicKernel()'s.
/// @return What the bytes held; 0 for a store.
template <binary::AtomicOperation Operation, AtomicWidth T>
[[nodiscard]] T plainAtomicKernel(std::byte* address, T operand, T replacement) noexcept
{
    using enum binary::AtomicOperation;
    if constexpr (Operation == Store)
    {
        plainStore<T>(address, operand);
        return T {};
    }
    else
    {
        auto const old = plainLoad<T>(address);
        if constexpr (Operation == CompareExchange)
        {
            // Both operands wrap to the width first, so a narrow access compares by the low bytes only.
            if (old == operand)
                plainStore<T>(address, replacement);
        }
        else if constexpr (Operation != Load)
            plainStore<T>(address, applyAtomicOperation<Operation, T>(old, operand));
        return old;
    }
}

} // namespace isoline::runtime
