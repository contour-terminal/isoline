// SPDX-License-Identifier: Apache-2.0
//
// The website's example of an allocator of its own: every byte of a guest's memory comes from the embedder's
// IMemoryAllocator, which can count it, take it from a pool, or refuse it.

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

// --8<-- [start:allocator]
/// A memory of the heap allocator whose growth is added to a count.
class CountedMemory final: public api::ILinearMemory
{
  public:
    /// Keeps @p memory, the heap allocator's, and adds its growth to @p counted.
    CountedMemory(std::unique_ptr<api::ILinearMemory> memory, uint64_t& counted) noexcept:
        _memory { std::move(memory) }, _counted { counted }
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
    [[nodiscard]] std::expected<void, api::Refusal> grow(api::GrowRequest const& request) noexcept override
    {
        auto const before = _memory->bytes().size();
        return _memory->grow(request).transform([&] { _counted += request.newBytes - before; });
    }

  private:
    std::unique_ptr<api::ILinearMemory> _memory;
    uint64_t& _counted;
};

/// Counts the bytes of every memory it hands out, as they are allocated and as they grow.
class CountingAllocator final: public api::IMemoryAllocator
{
  public:
    /// @copydoc isoline::api::IMemoryAllocator::allocate()
    [[nodiscard]] std::expected<std::unique_ptr<api::ILinearMemory>, api::Refusal> allocate(
        api::MemoryRequest const& request) noexcept override
    {
        return _heap.allocate(request).transform([&](std::unique_ptr<api::ILinearMemory> memory) {
            _counted += request.initialBytes;
            return std::unique_ptr<api::ILinearMemory> { std::make_unique<CountedMemory>(std::move(memory),
                                                                                         _counted) };
        });
    }

    /// The bytes counted so far.
    [[nodiscard]] uint64_t counted() const noexcept { return _counted; }

  private:
    api::HeapMemoryAllocator _heap;
    uint64_t _counted = 0;
};
// --8<-- [end:allocator]

} // namespace

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    // --8<-- [start:use]
    auto memory = CountingAllocator {};
    auto const module = website::load(engine, R"(
        (module
          (memory 1)
          (func (export "grow") (param $pages i32) (result i32)
            (memory.grow (local.get $pages))))
    )");
    auto const store = website::makeStore(engine, memory);
    auto const instance = website::start(*store, module);
    std::cout << std::format("after instantiation: {} bytes\n", memory.counted());
    if (auto const grow = instance.typed<int32_t(int32_t)>("grow"); !grow || !grow->call(*store, 2))
        website::fail("grow(2) failed");
    std::cout << std::format("after grow(2): {} bytes\n", memory.counted());
    // --8<-- [end:use]
    return EXIT_SUCCESS;
}
