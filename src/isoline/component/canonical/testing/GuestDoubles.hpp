// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/component/canonical/GuestMemory.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::canonical::testing
{

/// One read or write a FakeGuestMemory saw.
struct MemoryAccess
{
    uint64_t address = 0; ///< Its first byte.
    uint64_t length = 0;  ///< Its bytes.

    /// Two accesses are equal when both members are.
    bool operator==(MemoryAccess const&) const = default;
};

/// One reallocate() a FakeGuestMemory saw.
struct Reallocation
{
    uint64_t old = 0;       ///< The block resized.
    uint64_t oldSize = 0;   ///< Its size.
    uint64_t alignment = 0; ///< The alignment asked.
    uint64_t newSize = 0;   ///< The size asked.
    uint64_t result = 0;    ///< The address returned.

    /// Two reallocations are equal when every member is.
    bool operator==(Reallocation const&) const = default;
};

/// How a FakeGuestMemory behaves.
struct FakeGuestMemoryOptions
{
    std::size_t size = 4096; ///< The memory's bytes at first.
    /// Where reallocate() starts handing out blocks: each is the next free address aligned as asked.
    uint64_t heapStart = 1024;
    /// The poll() that returns Interrupted, counting from 1; never when empty.
    std::optional<uint32_t> interruptAtPoll {};
    /// What the first reallocate() calls return, in order, instead of a block: a misbehaving `realloc`.
    std::vector<uint64_t> forcedResults {};
    /// The reallocate() that returns 0xffff'fff0, past every end, counting from 1; never when empty.
    std::optional<uint32_t> misbehaveAtReallocation {};
    /// The read() that fails OutOfBounds, counting from 1: a memory that errs; never when empty.
    std::optional<uint32_t> failAtRead {};
    /// The write() that fails OutOfBounds, counting from 1; never when empty.
    std::optional<uint32_t> failAtWrite {};
};

/// An IGuestMemoryAccess over a std::vector<std::byte>, recording every access. Its reallocate() is a
/// bump allocator that grows the memory when a block passes its end, by moving it into a new, larger
/// vector: a view of the old memory kept past a reallocate() reads freed storage, which ASan reports.
/// Every block is new, and a resized block's bytes are copied into it, as a `realloc` keeps them.
class FakeGuestMemory final: public IGuestMemoryAccess
{
  public:
    /// A memory as @p options describe it, zero-filled.
    explicit FakeGuestMemory(FakeGuestMemoryOptions options = {}):
        _bytes(options.size),
        _next { options.heapStart },
        _interruptAtPoll { options.interruptAtPoll },
        _forcedResults { std::move(options.forcedResults) },
        _misbehaveAtReallocation { options.misbehaveAtReallocation },
        _failAtRead { options.failAtRead },
        _failAtWrite { options.failAtWrite }
    {
    }

  protected:
    [[nodiscard]] std::expected<void, Trap> readAccess(uint64_t address, std::span<std::byte> out) override
    {
        if (auto inRange = checkRange(address, out.size(), 1, _bytes.size()); !inRange)
            return inRange;
        if (++_readCalls == _failAtRead)
            return std::unexpected { outOfBounds(address, out.size(), _bytes.size()) };
        _reads.push_back(MemoryAccess { .address = address, .length = out.size() });
        std::ranges::copy(std::span { _bytes }.subspan(address, out.size()), out.begin());
        return {};
    }

    [[nodiscard]] std::expected<void, Trap> writeAccess(uint64_t address,
                                                        std::span<std::byte const> bytes) override
    {
        if (auto inRange = checkRange(address, bytes.size(), 1, _bytes.size()); !inRange)
            return inRange;
        if (++_writeCalls == _failAtWrite)
            return std::unexpected { outOfBounds(address, bytes.size(), _bytes.size()) };
        _writes.push_back(MemoryAccess { .address = address, .length = bytes.size() });
        std::ranges::copy(bytes, std::span { _bytes }.subspan(address).begin());
        return {};
    }

  public:
    [[nodiscard]] std::expected<uint64_t, Trap> reallocate(uint64_t old,
                                                           uint64_t oldSize,
                                                           uint64_t alignment,
                                                           uint64_t newSize) override
    {
        auto const misbehaves = _misbehaveAtReallocation == _reallocations.size() + 1;
        if (_reallocations.size() < _forcedResults.size() || misbehaves)
        {
            auto const forced = misbehaves ? uint64_t { 0xffff'fff0 } : _forcedResults[_reallocations.size()];
            _reallocations.push_back(Reallocation { .old = old,
                                                    .oldSize = oldSize,
                                                    .alignment = alignment,
                                                    .newSize = newSize,
                                                    .result = forced });
            return forced;
        }
        auto const result = (_next + alignment - 1) / alignment * alignment;
        auto const end = result + newSize;
        if (end > _bytes.size())
        {
            // A new vector, so the old storage is freed: what memory.grow may do to a real memory.
            auto grown = std::vector<std::byte>(end);
            std::ranges::copy(_bytes, grown.begin());
            _bytes = std::move(grown);
        }
        if (old != 0)
        {
            auto const kept = std::min(oldSize, newSize);
            std::ranges::copy(std::span { _bytes }.subspan(old, kept),
                              _bytes.begin() + static_cast<std::ptrdiff_t>(result));
        }
        _next = end;
        _reallocations.push_back(Reallocation {
            .old = old, .oldSize = oldSize, .alignment = alignment, .newSize = newSize, .result = result });
        return result;
    }

    [[nodiscard]] std::expected<void, Trap> poll() override
    {
        ++_polls;
        if (_interruptAtPoll && _polls == *_interruptAtPoll)
            return std::unexpected { trapOf(TrapCode::Interrupted) };
        return {};
    }

  protected:
    [[nodiscard]] uint64_t sizeAccess() override { return _bytes.size(); }

  public:
    /// The memory's bytes.
    [[nodiscard]] std::span<std::byte> bytes() noexcept { return _bytes; }

    /// Copies @p bytes to @p address, recording nothing: a test's setup.
    void put(uint64_t address, std::span<std::byte const> bytes)
    {
        std::ranges::copy(bytes, std::span { _bytes }.subspan(address).begin());
    }

    /// The reads so far.
    [[nodiscard]] std::vector<MemoryAccess> const& reads() const noexcept { return _reads; }

    /// The writes so far.
    [[nodiscard]] std::vector<MemoryAccess> const& writes() const noexcept { return _writes; }

    /// The reallocations so far.
    [[nodiscard]] std::vector<Reallocation> const& reallocations() const noexcept { return _reallocations; }

    /// The polls so far.
    [[nodiscard]] uint32_t polls() const noexcept { return _polls; }

  private:
    std::vector<std::byte> _bytes;
    uint64_t _next;
    std::optional<uint32_t> _interruptAtPoll;
    std::vector<uint64_t> _forcedResults;
    std::optional<uint32_t> _misbehaveAtReallocation;
    std::optional<uint32_t> _failAtRead;
    std::optional<uint32_t> _failAtWrite;
    uint32_t _readCalls = 0;
    uint32_t _writeCalls = 0;
    std::vector<MemoryAccess> _reads {};
    std::vector<MemoryAccess> _writes {};
    std::vector<Reallocation> _reallocations {};
    uint32_t _polls = 0;
};

/// A large IGuestMemoryAccess that holds only its first bytes: every byte past them reads as zero and
/// takes no host memory, so a test can lie about lengths in a memory of a gibibyte, or address one past
/// 4 GiB, and see what the host allocates for them. Its reallocate() hands out blocks from a heap start,
/// past the bytes held by default; writes there are recorded and dropped.
class ZeroGuestMemory final: public IGuestMemoryAccess
{
  public:
    /// A memory of @p size bytes whose first @p held bytes are kept, zero-filled.
    ZeroGuestMemory(uint64_t size, std::size_t held): ZeroGuestMemory { size, held, held } {}

    /// A memory of @p size bytes whose first @p held bytes are kept, zero-filled, whose reallocate() hands
    /// out blocks from @p heapStart on.
    ZeroGuestMemory(uint64_t size, std::size_t held, uint64_t heapStart):
        _size { size }, _held(held), _next { heapStart }
    {
    }

  protected:
    [[nodiscard]] std::expected<void, Trap> readAccess(uint64_t address, std::span<std::byte> out) override
    {
        if (auto inRange = checkRange(address, out.size(), 1, _size); !inRange)
            return inRange;
        _readBytes += out.size();
        for (auto const index: std::views::iota(std::size_t { 0 }, out.size()))
            out[index] = address + index < _held.size() ? _held[address + index] : std::byte {};
        return {};
    }

    [[nodiscard]] std::expected<void, Trap> writeAccess(uint64_t address,
                                                        std::span<std::byte const> bytes) override
    {
        if (auto inRange = checkRange(address, bytes.size(), 1, _size); !inRange)
            return inRange;
        _writes.push_back(MemoryAccess { .address = address, .length = bytes.size() });
        for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
            if (address + index < _held.size())
                _held[address + index] = bytes[index];
        return {};
    }

  public:
    [[nodiscard]] std::expected<uint64_t, Trap> reallocate(uint64_t old,
                                                           uint64_t oldSize,
                                                           uint64_t alignment,
                                                           uint64_t newSize) override
    {
        auto const result = (_next + alignment - 1) / alignment * alignment;
        _next = result + newSize;
        _reallocations.push_back(Reallocation {
            .old = old, .oldSize = oldSize, .alignment = alignment, .newSize = newSize, .result = result });
        return result;
    }

    [[nodiscard]] std::expected<void, Trap> poll() override
    {
        ++_polls;
        return {};
    }

  protected:
    [[nodiscard]] uint64_t sizeAccess() override { return _size; }

  public:
    /// Copies @p bytes to @p address, inside the bytes held: a test's setup.
    void put(uint64_t address, std::span<std::byte const> bytes)
    {
        std::ranges::copy(bytes, std::span { _held }.subspan(address).begin());
    }

    /// The writes so far.
    [[nodiscard]] std::vector<MemoryAccess> const& writes() const noexcept { return _writes; }

    /// The reallocations so far.
    [[nodiscard]] std::vector<Reallocation> const& reallocations() const noexcept { return _reallocations; }

    /// The bytes read so far.
    [[nodiscard]] uint64_t readBytes() const noexcept { return _readBytes; }

    /// The polls so far.
    [[nodiscard]] uint32_t polls() const noexcept { return _polls; }

  private:
    uint64_t _size;
    std::vector<std::byte> _held;
    uint64_t _next;
    uint64_t _readBytes = 0;
    uint32_t _polls = 0;
    std::vector<MemoryAccess> _writes {};
    std::vector<Reallocation> _reallocations {};
};

/// A HandleOps over one table of handles, as definitions.py's Table holds them (slot 0 unused, every
/// new handle appended), each resource type mapped to the ResourceTypeIndex of the same number.
class FakeHandleOps final: public HandleOps
{
  public:
    [[nodiscard]] std::expected<ResourceValue, Trap> liftOwn(types::ResourceTypeId type,
                                                             uint32_t index) override
    {
        auto entry = find(type, index);
        if (entry)
            _handles[index].reset();
        return entry;
    }

    [[nodiscard]] std::expected<ResourceValue, Trap> liftBorrow(types::ResourceTypeId type,
                                                                uint32_t index) override
    {
        return find(type, index).transform([](ResourceValue value) {
            value.ownership = Ownership::Borrow;
            return value;
        });
    }

    [[nodiscard]] std::expected<uint32_t, Trap> lowerOwn(types::ResourceTypeId type,
                                                         ResourceValue value) override
    {
        if (_lowerTrap)
            return std::unexpected { *_lowerTrap };
        return add(type, value, Ownership::Own);
    }

    [[nodiscard]] std::expected<uint64_t, Trap> lowerBorrow(types::ResourceTypeId type,
                                                            ResourceValue value) override
    {
        return add(type, value, Ownership::Borrow);
    }

    /// An end operation asked for: the type it names, and the handle index it lifts or made.
    struct EndOperation
    {
        types::TypeId type;                                   ///< The stream or future type.
        uint32_t index = 0;                                   ///< The handle index.
        bool operator==(EndOperation const&) const = default; ///< Equal when every member is.
    };

    [[nodiscard]] std::expected<EndValue, Trap> liftEnd(types::TypeArena const&,
                                                        types::TypeId type,
                                                        uint32_t index) override
    {
        if (index >= _ends.size() || !_ends[index])
            return std::unexpected { trapOf(TrapCode::UnknownHandle, index) };
        _endLifts.push_back(EndOperation { .type = type, .index = index });
        return *std::exchange(_ends[index], std::nullopt);
    }

    [[nodiscard]] std::expected<uint32_t, Trap> lowerEnd(types::TypeArena const&,
                                                         types::TypeId type,
                                                         EndValue value) override
    {
        if (_lowerTrap)
            return std::unexpected { *_lowerTrap };
        auto const index = putEnd(value);
        _endLowers.push_back(EndOperation { .type = type, .index = index });
        return index;
    }

    /// Adds a stream's or a future's end, in a table of their own: a test's setup.
    /// @return Its index.
    uint32_t putEnd(EndValue value)
    {
        _ends.emplace_back(value);
        return static_cast<uint32_t>(_ends.size() - 1);
    }

    /// The end at @p index, if any.
    [[nodiscard]] std::optional<EndValue> endAt(uint32_t index) const
    {
        return index < _ends.size() ? _ends[index] : std::nullopt;
    }

    /// The lifts liftEnd() made, in order.
    [[nodiscard]] std::vector<EndOperation> const& endLifts() const noexcept { return _endLifts; }

    /// The lowerings lowerEnd() made, in order.
    [[nodiscard]] std::vector<EndOperation> const& endLowers() const noexcept { return _endLowers; }

    /// Makes every later lowerOwn() and lowerEnd() fail with @p trap, as a table with no room left does.
    void refuseLowering(Trap trap) { _lowerTrap = std::move(trap); }

    /// Adds a handle: a test's setup.
    /// @return Its index.
    uint32_t put(ResourceValue value)
    {
        _handles.emplace_back(value);
        return static_cast<uint32_t>(_handles.size() - 1);
    }

    /// The handle at @p index, if any.
    [[nodiscard]] std::optional<ResourceValue> at(uint32_t index) const
    {
        return index < _handles.size() ? _handles[index] : std::nullopt;
    }

  private:
    [[nodiscard]] std::expected<ResourceValue, Trap> find(types::ResourceTypeId type, uint32_t index) const
    {
        if (index >= _handles.size() || !_handles[index])
            return std::unexpected { trapOf(TrapCode::UnknownHandle, index) };
        if (_handles[index]->type.value != type.value)
            return std::unexpected { trapOf(
                TrapCode::WrongHandleType, index, type.value, _handles[index]->type.value) };
        return *_handles[index];
    }

    [[nodiscard]] std::expected<uint32_t, Trap> add(types::ResourceTypeId type,
                                                    ResourceValue value,
                                                    Ownership ownership)
    {
        _handles.emplace_back(ResourceValue {
            .type = ResourceTypeIndex { type.value }, .rep = value.rep, .ownership = ownership });
        return static_cast<uint32_t>(_handles.size() - 1);
    }

    /// The handles by index; slot 0 is never one.
    std::vector<std::optional<ResourceValue>> _handles = std::vector<std::optional<ResourceValue>>(1);
    /// The ends by index; slot 0 is never one.
    std::vector<std::optional<EndValue>> _ends = std::vector<std::optional<EndValue>>(1);
    std::vector<EndOperation> _endLifts {};
    std::vector<EndOperation> _endLowers {};
    std::optional<Trap> _lowerTrap {};
};

} // namespace isoline::component::canonical::testing
