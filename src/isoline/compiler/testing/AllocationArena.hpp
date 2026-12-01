// SPDX-License-Identifier: Apache-2.0
#pragma once

// A function arena for the tests that run the register allocator alone, as a function's compile gives it one
// (IRegisterAllocator::allocate() takes a FunctionArena, which gives its memory back whole). Test support,
// linked into no shipped binary.

#include <memory_resource>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/FunctionArena.hpp>

namespace isoline::compiler::testing
{

/// A FunctionArena over a test's memory, with a cancellation of its own that is never cancelled (what
/// cancels a test's allocation is the interruption it is given).
class AllocationArena
{
  public:
    /// An empty arena over @p upstream, which must outlive it.
    explicit AllocationArena(std::pmr::memory_resource& upstream): _arena { upstream, _cancellation } {}

    AllocationArena(AllocationArena const&) = delete;
    AllocationArena(AllocationArena&&) = delete;
    AllocationArena& operator=(AllocationArena const&) = delete;
    AllocationArena& operator=(AllocationArena&&) = delete;
    ~AllocationArena() = default;

    /// The arena.
    /// @return It.
    [[nodiscard]] FunctionArena& operator*() noexcept { return _arena; }

  private:
    CompileCancellation _cancellation;
    FunctionArena _arena;
};

} // namespace isoline::compiler::testing
