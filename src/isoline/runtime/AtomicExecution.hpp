// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/AtomicKernels.hpp>
#include <isoline/runtime/AtomicTrapOrder.hpp>
#include <isoline/runtime/Segment.hpp>
#include <isoline/runtime/Trap.hpp>

// The threads instructions and the accesses to a shared memory's bytes every engine executes, the spec's
// semantics executed plainly: an atomic access on a shared memory through the sequentially consistent
// primitives (runtime/AtomicAccess.hpp), on an unshared one as a plain access of the same width
// (binary::UnsharedLowering::Plain), since no other agent can observe it; a plain access to a shared memory
// through the relaxed primitives (D5).

namespace isoline::runtime
{

/// A memory's bytes as a threads instruction sees them at that instruction: where they start, how many
/// there are (a shared memory's length, read sequentially consistently and afresh, D4), and whether they are
/// shared.
struct AtomicMemory
{
    std::byte* base;         ///< The first byte.
    uint64_t length;         ///< The bytes there are.
    binary::Sharing sharing; ///< Whether other agents reach them.
};

class MemoryInstance;

/// The bytes of @p memory as a threads instruction sees them at that instruction (AtomicMemory): a shared
/// memory's length is read sequentially consistently and afresh at every call (D4).
/// @param memory The memory the instruction accesses.
/// @return Its bytes now.
[[nodiscard]] AtomicMemory atomicMemoryOf(MemoryInstance& memory) noexcept;

/// The bytes of @p memory as a relaxed bulk operation sees them now (D5): an unshared memory's span, a
/// shared one's base up to its length, read relaxed and afresh at every call. What memory.fill, copy and
/// init reach through the relaxed primitives, in every executor.
/// @param memory The memory the operation reaches.
/// @return Its bytes now.
[[nodiscard]] std::span<std::byte> bytesNowOf(MemoryInstance& memory) noexcept;

/// The effective address @p effective of an atomic access, wait or notify of @p width bytes that
/// checkAtomicAddress() let through into @p memory, masked as a plain access's offset is (Spectre, D9):
/// the check runs out of line, so the mask is computed from the length, not from its outcome, and code
/// ahead of a mispredicted check reaches the memory's first bytes, not past them. Every executor's wait,
/// notify and atomic access runs at this address.
/// @param effective The checked effective address.
/// @param memory The memory accessed, its length as the check read it.
/// @param width The bytes accessed.
/// @return The address the access runs at: @p effective wherever the check passed.
[[nodiscard]] constexpr uint64_t maskedAtomicAddress(uint64_t effective,
                                                     AtomicMemory const& memory,
                                                     uint64_t width) noexcept
{
    return effective & rangeMask<uint64_t>(effective, width, memory.length);
}

/// maskedAtomicAddress() of a memory whose length the check read as @p length: for a caller that carries the
/// checked address to where the access runs, and masks it there, next to its use.
/// @param effective The checked effective address.
/// @param length The memory's length as the check read it.
/// @param width The bytes accessed.
/// @return The address the access runs at: @p effective wherever the check passed.
[[nodiscard]] constexpr uint64_t maskedAtomicAddress(uint64_t effective,
                                                     uint64_t length,
                                                     uint64_t width) noexcept
{
    return effective & rangeMask<uint64_t>(effective, width, length);
}

/// The effective address of a threads instruction of @p width bytes at @p address + @p offset in @p memory,
/// checked in @p use's AtomicTrapOrderTable order: alignment on the effective address (base plus offset, as
/// the spec text and Wasmtime check it), sharing where @p use checks it, and bounds.
/// Inline, so that a caller naming its @p use by a constant folds the AtomicTrapOrderTable row into its
/// checks: a wait or notify stub then makes them in a few instructions, not by walking the table.
/// @param use The kind of instruction.
/// @param memory The memory it accesses.
/// @param address The operand address.
/// @param offset The memory argument's offset.
/// @param width The bytes it accesses, a power of two.
/// @return The effective address, or the trap of the first check that fails.
[[nodiscard]] constexpr std::expected<uint64_t, Trap> checkAtomicAddress(AtomicAddressUse use,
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

/// The operands of an atomic access after its address, bottom first, as raw bits of its value type: none for
/// a load, the value for a store or a read-modify-write, expected then replacement for a compare-exchange.
using AtomicOperands = std::array<uint64_t, 2>;

/// Executes the atomic access @p row at the checked effective address @p effective of @p memory: on a shared
/// memory through the sequentially consistent primitives, on an unshared one plainly, in little-endian bytes.
/// Operands wrap to the access's width, and what it reads is zero-extended to its value type.
/// @param row The access, a row of binary::AtomicAccessTable (checked).
/// @param memory The memory; @p effective is aligned to the row's width and within its length.
/// @param effective The effective address.
/// @param operands Its operands (AtomicOperands).
/// @return What it pushes, as raw bits of its value type: what the bytes held; 0 for a store.
[[nodiscard]] uint64_t executeAtomicAccess(binary::AtomicAccessRow const& row,
                                           AtomicMemory const& memory,
                                           uint64_t effective,
                                           AtomicOperands const& operands) noexcept;

/// The @p bytes.size() bytes of a shared memory at @p address, read in relaxed steps (D5): one access of that
/// width where it is 1, 2, 4 or 8 bytes, two 8-byte ones for a v128.
/// @param address The first byte; any alignment.
/// @param bytes Where the bytes go; 1, 2, 4, 8 or 16 of them (checked).
void readSharedBytes(std::byte const* address, std::span<std::byte> bytes) noexcept;

/// Writes @p bytes to a shared memory at @p address in relaxed steps, as readSharedBytes() reads them.
/// @param address The first byte; any alignment.
/// @param bytes The bytes; 1, 2, 4, 8 or 16 of them (checked).
void writeSharedBytes(std::byte* address, std::span<std::byte const> bytes) noexcept;

} // namespace isoline::runtime
