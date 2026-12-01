// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>

namespace isoline::compiler
{

/// The sizes a FunctionArena works in: one row, so that what a function's compile charges, and so what the
/// compile memory a function reserves is measured against (Compiler.hpp's CompileWeights), is the same with
/// every standard library (a std::pmr pool or monotonic resource grows its buffers by a factor of its own).
struct FunctionArenaSizes
{
    std::size_t firstChunkBytes = 0;   ///< The first chunk's size.
    std::size_t largestChunkBytes = 0; ///< The size the chunks double up to, and stay at.
    /// An allocation past this many bytes takes a block of its own, which goes back upstream as soon as it is
    /// freed: a container that grows by doubling then holds its last buffer, not every one it outgrew.
    std::size_t ownBlockPastBytes = 0;
};

/// The sizes of every function's arena: 4 KiB doubling to 64 KiB, and a block of its own past 16 KiB (a chunk
/// wastes at most a quarter of itself on an allocation that does not fit what is left of it). The largest
/// chunk bounds what a function has charged and not yet used past its last allocation, which its
/// reservation's overhead covers (CompileFunctionOverheadBytes): so it is small.
inline constexpr auto DefaultFunctionArenaSizes = FunctionArenaSizes {
    .firstChunkBytes = std::size_t { 4 } * 1024,
    .largestChunkBytes = std::size_t { 64 } * 1024,
    .ownBlockPastBytes = std::size_t { 16 } * 1024,
};

/// The memory one function's compile allocates its temporaries from (P5 Task 18): chunks over the compile's
/// counting arena, given back all at once when the function's compile ends, so that a function of millions of
/// allocations ends in as many frees as it has chunks. An allocation is a bump in the current chunk, or a
/// block of its size class freed before (each class a quarter of a power of two wide, so a reused block
/// wastes at most a quarter of itself): a function's temporaries, freed as it goes, are reused as on the
/// heap. Once the compile is cancelled, a small free is not kept for reuse any more, since nothing will reuse
/// it: what unwinds a cancelled compile frees nothing one by one. A large allocation (ownBlockPastBytes) has
/// a block of its own, freed upstream when it is. Not safe to use from two threads at once, as no compile is.
class FunctionArena final: public std::pmr::memory_resource
{
  public:
    /// An empty arena over @p upstream, in @p sizes.
    /// @param upstream Where its chunks and blocks come from: the compile's counting arena, which must
    ///                 outlive it.
    /// @param cancellation The compile's; once it is cancelled, small frees are not kept. Must outlive it.
    /// @param sizes Its chunk and block sizes (Require: a first chunk of at least 64 bytes, the largest no
    ///              smaller, and blocks of their own past no more than the largest chunk, from 64 bytes).
    FunctionArena(std::pmr::memory_resource& upstream,
                  CompileCancellation const& cancellation,
                  FunctionArenaSizes sizes = DefaultFunctionArenaSizes) noexcept;

    FunctionArena(FunctionArena const&) = delete;
    FunctionArena(FunctionArena&&) = delete;
    FunctionArena& operator=(FunctionArena const&) = delete;
    FunctionArena& operator=(FunctionArena&&) = delete;

    /// Gives every chunk and every block back upstream.
    ~FunctionArena() override;

    /// How many chunks it holds.
    /// @return The count.
    [[nodiscard]] std::size_t chunkCount() const noexcept { return _chunks.size(); }

    /// How many blocks of their own it holds: large allocations not yet freed.
    /// @return The count.
    [[nodiscard]] std::size_t ownBlockCount() const noexcept { return _blocks.size(); }

    /// The most bytes a small allocation's block may take: what the free lists' classes cover.
    static constexpr auto MaximumClassBytes = std::size_t { 64 } * 1024;

  private:
    /// A chunk or a block, as upstream gave it.
    struct Piece
    {
        void* memory = nullptr;    ///< Its memory, which the arena owns until it gives it back.
        std::size_t bytes = 0;     ///< Its size.
        std::size_t alignment = 0; ///< The alignment upstream gave it with.
    };

    /// A freed small block, kept for its class's next allocation: a link written into the block itself.
    struct FreeBlock
    {
        FreeBlock* next = nullptr; ///< The class's next freed block, or none.
    };

    /// The alignment of every small block, and the smallest size class.
    static constexpr auto Granule = std::size_t { 16 };

    /// How many size classes the free lists keep: four per doubling from 64 bytes, after 16, 32, 48 and 64.
    static constexpr auto ClassCount = std::size_t { 44 };

    void* do_allocate(std::size_t bytes, std::size_t alignment) override;
    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override;
    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override;

    /// @p bytes from the current chunk, at @p alignment, starting a new one when it does not hold them.
    [[nodiscard]] void* bump(std::size_t bytes, std::size_t alignment);

    /// Starts a chunk that holds at least @p bytes at @p alignment.
    void startChunk(std::size_t bytes, std::size_t alignment);

    std::pmr::memory_resource* _upstream;
    CompileCancellation const* _cancellation;
    FunctionArenaSizes _sizes;
    std::pmr::vector<Piece> _chunks;
    std::pmr::vector<Piece> _blocks;
    std::array<FreeBlock*, ClassCount> _free {}; ///< Per size class, its freed blocks.
    std::byte* _next = nullptr;                  ///< Where the current chunk's free part starts.
    std::byte* _end = nullptr;                   ///< Where the current chunk ends.
    std::size_t _nextChunkBytes;                 ///< The size of the next chunk.
};

} // namespace isoline::compiler
