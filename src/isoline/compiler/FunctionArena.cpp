// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/FunctionArena.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <ranges>
#include <span>
#include <tuple>

#include <isoline/meta/Check.hpp>

namespace isoline::compiler
{

namespace
{
    /// The smallest first chunk, and the smallest size past which blocks are their own.
    constexpr auto SmallestBytes = std::size_t { 64 };

    /// A small allocation's size class: its size rounded up to 16 bytes up to 64, and to a quarter of its
    /// power of two past that.
    struct SizeClass
    {
        std::size_t index = 0; ///< Its free list.
        std::size_t bytes = 0; ///< The block size every allocation of it takes.
    };

    /// The size class of @p bytes (Require: from 1 to FunctionArena::MaximumClassBytes).
    [[nodiscard]] constexpr SizeClass classOf(std::size_t bytes) noexcept
    {
        constexpr auto Granule = std::size_t { 16 };
        if (bytes <= 4 * Granule)
        {
            auto const granules = std::max((bytes + Granule - 1) / Granule, std::size_t { 1 });
            return SizeClass { .index = granules - 1, .bytes = granules * Granule };
        }
        // bytes lies in (2^power, 2^(power + 1)], a run of four classes a quarter of 2^power apart.
        auto const power = static_cast<std::size_t>(std::bit_width(bytes - 1)) - 1;
        auto const step = std::size_t { 1 } << (power - 2);
        auto const quarters = (bytes - (std::size_t { 1 } << power) + step - 1) / step;
        return SizeClass { .index = 4 + ((power - 6) * 4) + (quarters - 1),
                           .bytes = (std::size_t { 1 } << power) + (quarters * step) };
    }

    static_assert(classOf(1).bytes == 16 && classOf(64).index == 3 && classOf(65).bytes == 80
                  && classOf(65).index == 4 && classOf(128).index == 7 && classOf(129).index == 8);
} // namespace

FunctionArena::FunctionArena(std::pmr::memory_resource& upstream,
                             CompileCancellation const& cancellation,
                             FunctionArenaSizes sizes) noexcept:
    _upstream { &upstream },
    _cancellation { &cancellation },
    _sizes { sizes },
    _chunks { &upstream },
    _blocks { &upstream },
    _nextChunkBytes { sizes.firstChunkBytes }
{
    ISOLINE_PRECONDITION(
        sizes.firstChunkBytes >= SmallestBytes && sizes.largestChunkBytes >= sizes.firstChunkBytes
        && sizes.ownBlockPastBytes >= SmallestBytes && sizes.ownBlockPastBytes <= sizes.largestChunkBytes
        && sizes.ownBlockPastBytes <= MaximumClassBytes);
    static_assert(classOf(MaximumClassBytes).index + 1 == ClassCount);
}

FunctionArena::~FunctionArena()
{
    for (auto const& pieces: { std::span<Piece const> { _blocks }, std::span<Piece const> { _chunks } })
        for (auto const& piece: pieces)
            _upstream->deallocate(piece.memory, piece.bytes, piece.alignment);
}

void* FunctionArena::do_allocate(std::size_t bytes, std::size_t alignment)
{
    if (bytes > _sizes.ownBlockPastBytes)
    {
        _blocks.reserve(_blocks.size() + 1); // so that the push below cannot throw past the block
        auto* const memory = _upstream->allocate(bytes, alignment);
        _blocks.push_back(Piece { .memory = memory, .bytes = bytes, .alignment = alignment });
        return memory;
    }
    // An alignment past the granule's is never kept for reuse (no container of a compile asks for one).
    if (alignment > Granule)
        return bump(bytes, alignment);
    auto const sizeClass = classOf(bytes);
    if (auto* const reused = _free[sizeClass.index]; reused != nullptr)
    {
        _free[sizeClass.index] = reused->next;
        std::destroy_at(reused);
        return reused;
    }
    return bump(sizeClass.bytes, Granule);
}

void FunctionArena::do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment)
{
    if (bytes <= _sizes.ownBlockPastBytes)
    {
        // Given back with its chunk; kept for reuse until nothing will reuse it.
        if (alignment > Granule || _cancellation->state() == CancellationState::Cancelled)
            return;
        auto const sizeClass = classOf(bytes);
        _free[sizeClass.index] =
            std::construct_at(static_cast<FreeBlock*>(pointer), FreeBlock { .next = _free[sizeClass.index] });
        return;
    }
    // A container frees its newest buffer first, as it grows: search from the back.
    auto const found = std::ranges::find(std::views::reverse(_blocks), pointer, &Piece::memory);
    Require(found != std::views::reverse(_blocks).end()); // a block of this arena's
    auto const position = std::prev(found.base());
    _upstream->deallocate(pointer, bytes, alignment);
    *position = _blocks.back();
    _blocks.pop_back();
}

bool FunctionArena::do_is_equal(std::pmr::memory_resource const& other) const noexcept
{
    return this == &other;
}

void* FunctionArena::bump(std::size_t bytes, std::size_t alignment)
{
    auto space = static_cast<std::size_t>(_end - _next);
    void* free = _next;
    if (_next == nullptr || std::align(alignment, bytes, free, space) == nullptr)
    {
        startChunk(bytes, alignment);
        space = static_cast<std::size_t>(_end - _next);
        free = _next;
        std::ignore = std::align(alignment, bytes, free, space);
        Require(free != nullptr); // a new chunk holds what it was started for
    }
    _next = static_cast<std::byte*>(free) + bytes;
    return free;
}

void FunctionArena::startChunk(std::size_t bytes, std::size_t alignment)
{
    // An allocation that takes a chunk of its own is never past ownBlockPastBytes, so never past the largest
    // chunk; its alignment may pad it.
    auto const chunkBytes = std::max(_nextChunkBytes, bytes + alignment);
    auto const chunkAlignment = std::max(alignof(std::max_align_t), Granule);
    _chunks.reserve(_chunks.size() + 1);
    auto* const memory = _upstream->allocate(chunkBytes, chunkAlignment);
    _chunks.push_back(Piece { .memory = memory, .bytes = chunkBytes, .alignment = chunkAlignment });
    _next = static_cast<std::byte*>(memory);
    _end = _next + chunkBytes;
    _nextChunkBytes = std::min(_nextChunkBytes * 2, _sizes.largestChunkBytes);
}

} // namespace isoline::compiler
