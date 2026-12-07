// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace isoline::runtime
{

/// A memory's bytes as generated code reads them: where they start and how many there are. Laid out
/// for generated code, which loads both fields at fixed offsets. Each memory instance keeps its own at a
/// stable address (MemoryInstance::view()), which Store::growMemory() updates in the same step that moves
/// Store::memoryGeneration(): while the generation is unchanged, so is every view, so a reader that
/// copied one may keep the copy until the generation moves. A shared memory's view is embedded in its
/// SharedLinearMemory, the same for every store that shares it: its `bytes` is the memory's length, which
/// C++ reads and writes only atomically (SharedLinearMemory::sizeBytes()), and which no generation counts
/// (D4).
struct MemoryView
{
    std::byte* base = nullptr; ///< The first byte.
    uint64_t bytes = 0;        ///< How many bytes there are: a whole number of pages.
};
static_assert(std::is_standard_layout_v<MemoryView> && std::is_trivially_copyable_v<MemoryView>);
static_assert(offsetof(MemoryView, base) == 0);
static_assert(offsetof(MemoryView, bytes) == sizeof(std::byte*));
static_assert(sizeof(MemoryView) == sizeof(std::byte*) + sizeof(uint64_t));

} // namespace isoline::runtime
