// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <utility>

namespace isoline::garbagecollection
{

/// Why the GC heap could not reserve a region.
enum class HeapRefusal : uint8_t
{
    Limit,      ///< Past the heap's bound: maxGcHeapBytes for both halves together, or a half's offsets (D4).
    HostMemory, ///< The host ran out of memory.
    Embedder,   ///< The embedder's IHeapMemory refused it.
};

/// The last HeapRefusal enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastHeapRefusal = HeapRefusal::Embedder;

/// One row of HeapRefusalTable: a refusal and how it reads.
struct HeapRefusalRow
{
    HeapRefusal refusal;   ///< The refusal; equal to the row's index.
    std::string_view text; ///< How it reads.
};

/// Every heap refusal, one row each, in HeapRefusal order.
inline constexpr auto HeapRefusalTable = std::to_array<HeapRefusalRow>({
    { .refusal = HeapRefusal::Limit, .text = "above the GC heap's limit" },
    { .refusal = HeapRefusal::HostMemory, .text = "out of host memory" },
    { .refusal = HeapRefusal::Embedder, .text = "refused by the embedder" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: HeapRefusalTable)
            if (std::to_underlying(row.refusal) != index++)
                return false;
        return index == std::to_underlying(LastHeapRefusal) + std::size_t { 1 };
    }(),
    "HeapRefusalTable must hold one row per HeapRefusal, at the index of its enumerator");

/// How @p refusal reads.
/// @param refusal The refusal.
/// @return Its row's text in HeapRefusalTable.
[[nodiscard]] constexpr std::string_view describe(HeapRefusal refusal) noexcept
{
    return HeapRefusalTable[std::to_underlying(refusal)].text;
}

/// Why the GC heap did not grow: nothing was reserved, and the heap is as it was.
struct AllocationFailure
{
    HeapRefusal reason = HeapRefusal::Limit; ///< Why.

    /// Equal when both name the same reason.
    [[nodiscard]] bool operator==(AllocationFailure const&) const = default;
};

/// Where the GC heap's semispaces come from: the seam an embedder provides their storage through (D4).
///
/// A Heap reserves one region per semispace at its current size and releases it when the half is given up,
/// so at most two regions are held at once, and a third only while a half moves to a larger region.
class IHeapMemory
{
  public:
    virtual ~IHeapMemory(); ///< Defined in HeapMemory.cpp, which anchors the vtable.

    /// Reserves a region of @p bytes, aligned to at least 8. Its contents are unspecified: every object the
    /// heap allocates in it is written whole before it is read.
    /// @param bytes Its size: a positive multiple of 8, at most 2^31 (checked by the heap, not here).
    /// @return The region; or why it was refused: HostMemory when the host has no memory for it, Embedder
    ///         when the embedder declines it. Limit is the heap's alone to decide.
    [[nodiscard]] virtual std::expected<std::span<std::byte>, AllocationFailure> reserve(uint64_t bytes) = 0;

    /// Gives back a region reserve() returned, whole.
    /// @param region The region.
    virtual void release(std::span<std::byte> region) noexcept = 0;
};

/// The default heap memory: each region from the host's allocator (::operator new, nothrow), so its pages
/// are touched only as objects are allocated in them. A region the allocator cannot provide, or one past
/// what the host can address, is refused with HostMemory.
class HostHeapMemory final: public IHeapMemory
{
  public:
    /// @copydoc IHeapMemory::reserve
    [[nodiscard]] std::expected<std::span<std::byte>, AllocationFailure> reserve(uint64_t bytes) override;

    /// @copydoc IHeapMemory::release
    void release(std::span<std::byte> region) noexcept override;
};

/// The host's heap memory: one stateless HostHeapMemory, what a store reserves its heap from unless a host or
/// a test injects another (runtime::StoreServices::heapMemory).
/// @return It, alive as long as the program.
[[nodiscard]] IHeapMemory& hostHeapMemory() noexcept;

} // namespace isoline::garbagecollection
