// SPDX-License-Identifier: Apache-2.0
//
// The website's example of an embedder that declines to grow a guest's memory: the store asks the embedder's
// allocator for every memory and every grow, and a refusal reaches the guest as memory.grow's -1.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <iostream>
#include <memory>
#include <span>
#include <utility>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

namespace
{

// --8<-- [start:memory]
/// A memory that never grows past where it began: it keeps the heap allocator's memory, and declines
/// every grow.
class FixedMemory final: public api::ILinearMemory
{
  public:
    /// Keeps @p memory, the heap allocator's.
    explicit FixedMemory(std::unique_ptr<api::ILinearMemory> memory) noexcept: _memory { std::move(memory) }
    {
    }

    /// @copydoc isoline::api::ILinearMemory::bytes()
    [[nodiscard]] std::span<std::byte> bytes() noexcept override { return _memory->bytes(); }
    /// @copydoc isoline::api::ILinearMemory::bytes()
    [[nodiscard]] std::span<std::byte const> bytes() const noexcept override
    {
        return std::as_const(*_memory).bytes();
    }
    /// @copydoc isoline::api::ILinearMemory::guardBytes()
    [[nodiscard]] uint64_t guardBytes() const noexcept override { return _memory->guardBytes(); }
    /// @copydoc isoline::api::ILinearMemory::tailBytes()
    [[nodiscard]] uint64_t tailBytes() const noexcept override { return _memory->tailBytes(); }

    /// @copydoc isoline::api::ILinearMemory::grow()
    [[nodiscard]] std::expected<void, api::Refusal> grow(
        api::GrowRequest const& /*request*/) noexcept override
    {
        return std::unexpected { api::Refusal::Embedder };
    }

  private:
    std::unique_ptr<api::ILinearMemory> _memory;
};

/// Hands out FixedMemory: the memories of the heap allocator, which never grow.
class FixedMemoryAllocator final: public api::IMemoryAllocator
{
  public:
    /// @copydoc isoline::api::IMemoryAllocator::allocate()
    [[nodiscard]] std::expected<std::unique_ptr<api::ILinearMemory>, api::Refusal> allocate(
        api::MemoryRequest const& request) noexcept override
    {
        return _heap.allocate(request).transform([](std::unique_ptr<api::ILinearMemory> memory) {
            return std::unique_ptr<api::ILinearMemory> { std::make_unique<FixedMemory>(std::move(memory)) };
        });
    }

  private:
    api::HeapMemoryAllocator _heap;
};
// --8<-- [end:memory]

} // namespace

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    // --8<-- [start:guard]
    // What an allocator must leave inaccessible past each memory's end for this engine's code: nothing, where
    // every access is bounds-checked, as the interpreter's are.
    std::cout << std::format("guard bytes this engine needs: {}\n", engine.requiredGuardBytes());
    // --8<-- [end:guard]

    auto memory = FixedMemoryAllocator {};
    auto const module = website::load(engine, R"(
        (module
          (memory 1)
          (func (export "grow") (param $pages i32) (result i32)
            (memory.grow (local.get $pages))))
    )");
    auto const store = website::makeStore(engine, memory);
    auto const instance = website::start(*store, module);
    auto const grow = instance.typed<int32_t(int32_t)>("grow");
    if (!grow)
        website::fail("the guest has no function grow(i32) -> i32");

    // --8<-- [start:grow]
    auto const invocation = store->openInvocation();
    auto const previous = grow->call(*store, 1);
    if (!previous)
        website::fail("grow() failed");
    std::cout << std::format("grow(1) = {}\n", *previous);
    if (auto const refusal = invocation.refusedGrowth().memory())
        std::cout << std::format("refused: {}\n", api::describe(*refusal));
    // --8<-- [end:grow]
    return EXIT_SUCCESS;
}
