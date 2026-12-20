// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <map>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>

/// Test-only: heap-shape fixtures for the collectors' tests: object types, a heap with its roots, an
/// exception space, polls and heap memories that refuse or keep what they are given.
namespace isoline::garbagecollection::testing::shapes
{

/// The object types of the fixtures, by TypeId.
enum class Shape : uint8_t
{
    Pair,      ///< struct { ref, ref }: 24 bytes.
    Leaf,      ///< struct { i32 }: 16 bytes, its value at LeafValueOffset.
    RefArray,  ///< array of ref.
    ByteArray, ///< array of i8.
    Box,       ///< struct { ref }: 16 bytes.
    Wide,      ///< struct { ref x 8 }: 72 bytes, two granules, its last field at WideLastField.
};

/// Where a Leaf holds its value.
inline constexpr uint32_t LeafValueOffset = 8;

/// The offset of a Box's field, and of a Pair's first.
inline constexpr uint32_t FirstField = 8;

/// The offset of a Pair's second field.
inline constexpr uint32_t SecondField = 16;

/// The offset of a Wide's last field: the first byte of its second granule.
inline constexpr uint32_t WideLastField = 64;

/// The offset of a RefArray's element @p index.
[[nodiscard]] constexpr uint32_t elementAt(uint32_t index) noexcept
{
    return ArrayHeaderBytes + (index * 8);
}

/// The fixtures' layouts, built by layoutOf() from their types.
class ShapeLayouts final: public IObjectLayouts
{
  public:
    ShapeLayouts()
    {
        auto const reference =
            binary::FieldType { .storage = binary::StorageType { .value = binary::FuncRef } };
        auto const i32 = binary::FieldType {
            .storage = binary::StorageType { .value = binary::ValueType { .kind = binary::ValueKind::I32 } }
        };
        auto const i8 =
            binary::FieldType { .storage = binary::StorageType { .packed = binary::PackedType::I8 } };
        _layouts.push_back(
            garbagecollection::layoutOf(binary::StructType { .fields = { reference, reference } }));
        _layouts.push_back(garbagecollection::layoutOf(binary::StructType { .fields = { i32 } }));
        _layouts.push_back(garbagecollection::layoutOf(binary::ArrayType { .element = reference }));
        _layouts.push_back(garbagecollection::layoutOf(binary::ArrayType { .element = i8 }));
        _layouts.push_back(garbagecollection::layoutOf(binary::StructType { .fields = { reference } }));
        _layouts.push_back(garbagecollection::layoutOf(
            binary::StructType { .fields = std::vector<binary::FieldType>(8, reference) }));
    }

    [[nodiscard]] ObjectLayout const& layoutOf(uint32_t typeId) const noexcept override
    {
        return _layouts[typeId];
    }

    /// The layout of @p shape.
    [[nodiscard]] ObjectLayout const& of(Shape shape) const noexcept
    {
        return _layouts[static_cast<std::size_t>(shape)];
    }

  private:
    std::vector<ObjectLayout> _layouts;
};

/// A reference to the struct at @p offset, in @p view.
[[nodiscard]] constexpr runtime::Ref structRef(HeapOffset offset,
                                               binary::AbstractHeapType view = binary::AbstractHeapType::Any)
{
    return runtime::Ref { .kind = runtime::RefKind::Struct, .heap = { .kind = view }, .address = offset };
}

/// A reference to the array at @p offset, in @p view.
[[nodiscard]] constexpr runtime::Ref arrayRef(HeapOffset offset,
                                              binary::AbstractHeapType view = binary::AbstractHeapType::Any)
{
    return runtime::Ref { .kind = runtime::RefKind::Array, .heap = { .kind = view }, .address = offset };
}

/// The i31 of @p payload.
[[nodiscard]] constexpr runtime::Ref i31Ref(uint32_t payload)
{
    return runtime::Ref { .kind = runtime::RefKind::I31,
                          .heap = { .kind = binary::AbstractHeapType::Any },
                          .address = payload };
}

/// The exception at @p address.
[[nodiscard]] constexpr runtime::Ref exnRef(uint32_t address)
{
    return runtime::Ref { .kind = runtime::RefKind::Exn,
                          .heap = { .kind = binary::AbstractHeapType::Exn },
                          .address = address };
}

/// The reference a value holds.
[[nodiscard]] inline runtime::Ref refOf(runtime::Value const& value)
{
    auto const* const reference = std::get_if<runtime::Ref>(&value);
    REQUIRE(reference != nullptr);
    return *reference;
}

/// A root source of value cells it owns, visited in order, or in the order of visits when given: so that it
/// can report one cell more than once (D18).
class CellSource final: public IRootSource
{
  public:
    [[nodiscard]] RootWalk visitRoots(RootVisitor& visitor) override
    {
        ++walks;
        auto const visitCell = [&](std::size_t index) {
            if (visitor.visit(RootEncoding::ValueCell, &cells.at(index)) == RootWalk::Stop)
                return RootWalk::Stop;
            ++continued;
            return RootWalk::Continue;
        };
        if (visits.empty())
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, cells.size()))
                if (visitCell(index) == RootWalk::Stop)
                    return RootWalk::Stop;
            return RootWalk::Continue;
        }
        for (auto const index: visits)
            if (visitCell(index) == RootWalk::Stop)
                return RootWalk::Stop;
        return RootWalk::Continue;
    }

    std::vector<runtime::Value> cells; ///< The cells.
    std::vector<std::size_t> visits;   ///< The cells' indices in the order visited; each once when empty.
    uint64_t continued = 0;            ///< The visits that answered Continue.
    uint64_t walks = 0;                ///< The walks that visited it, each call of visitRoots().
};

/// The most exceptions an ExceptionArena holds.
inline constexpr std::size_t ArenaSlots = 64;

/// An exception space of a few exceptions with payloads, some escaped.
class ExceptionArena final: public IExceptionSpace
{
  public:
    [[nodiscard]] ExceptionReach reach(uint32_t address) noexcept override
    {
        if (_reached[address])
            return ExceptionReach::Again;
        _reached[address] = true;
        return ExceptionReach::First;
    }

    [[nodiscard]] RootWalk reachEscaped(RootVisitor& visitor) override
    {
        for (auto const address: escaped)
            if (visitor.visitException(address) == RootWalk::Stop)
                return RootWalk::Stop;
        return RootWalk::Continue;
    }

    [[nodiscard]] RootWalk visitPayload(uint32_t address, RootVisitor& visitor) override
    {
        for (auto& value: payloads.at(address))
            if (visitor.visit(RootEncoding::ValueCell, &value) == RootWalk::Stop)
                return RootWalk::Stop;
        return RootWalk::Continue;
    }

    [[nodiscard]] std::size_t slotCount() const noexcept override { return ArenaSlots; }

    void reclaimUnreached() noexcept override
    {
        for (auto const& [address, payload]: payloads)
            if (!_reached[address])
                reclaimed[address] = true;
        _reached.reset();
        ++collections;
    }

    void forgetReached() noexcept override
    {
        _reached.reset();
        ++abandoned;
    }

    std::map<uint32_t, std::vector<runtime::Value>> payloads; ///< Every live exception's payload.
    std::vector<uint32_t> escaped;                            ///< The exceptions that escaped to the host.
    std::bitset<ArenaSlots> reclaimed;                        ///< The exceptions reclaimed.
    uint64_t collections = 0;                                 ///< The collections that ended.
    uint64_t abandoned = 0;                                   ///< The collections abandoned.

  private:
    std::bitset<ArenaSlots> _reached;
};

/// A poll that counts its calls, and answers @p stop at one of them, or at every one from it on.
class ScriptedPoll final: public ICollectionPoll
{
  public:
    /// Whether a ScriptedPoll stops once or at every poll from its first stop on.
    enum class Repeat : uint8_t
    {
        Once,   ///< Only the poll numbered stopAt stops.
        Always, ///< Every poll from stopAt on stops.
    };

    ScriptedPoll() = default;

    /// A poll whose call numbered @p stopAt (from 1) answers @p stop.
    ScriptedPoll(uint64_t stopAt, Repeat repeat, CollectionStop stop = CollectionStop::Interrupted):
        _stopAt { stopAt }, _repeat { repeat }, _stop { stop }
    {
    }

    [[nodiscard]] std::expected<void, CollectionStop> poll() override
    {
        ++calls;
        if (_stopAt != 0 && (calls == _stopAt || (_repeat == Repeat::Always && calls > _stopAt)))
            return std::unexpected { _stop };
        return {};
    }

    uint64_t calls = 0; ///< How many polls ran.

  private:
    uint64_t _stopAt = 0;
    Repeat _repeat = Repeat::Once;
    CollectionStop _stop = CollectionStop::Interrupted;
};

/// A heap memory that keeps what it is given back, unfreed, until it is destroyed, so that a stale read of a
/// released region reads what was left there; that refuses every reservation once told to; and that records
/// the most bytes it held at once and the reservations it granted.
class KeepingHeapMemory final: public IHeapMemory
{
  public:
    KeepingHeapMemory() = default;

    ~KeepingHeapMemory() override
    {
        for (auto const region: _kept)
            _host.release(region);
    }

    KeepingHeapMemory(KeepingHeapMemory const&) = delete;
    KeepingHeapMemory(KeepingHeapMemory&&) = delete;
    KeepingHeapMemory& operator=(KeepingHeapMemory const&) = delete;
    KeepingHeapMemory& operator=(KeepingHeapMemory&&) = delete;

    [[nodiscard]] std::expected<std::span<std::byte>, AllocationFailure> reserve(uint64_t bytes) override
    {
        if (_reservations == Reservations::Refused)
            return std::unexpected { AllocationFailure { .reason = HeapRefusal::Embedder } };
        auto region = _host.reserve(bytes);
        if (region)
        {
            held += bytes;
            peak = std::max(peak, held);
            ++reservations;
        }
        return region;
    }

    void release(std::span<std::byte> region) noexcept override
    {
        held -= region.size();
        _kept.push_back(region);
    }

    /// Refuses every reservation from now on.
    void refuse() noexcept { _reservations = Reservations::Refused; }

    uint64_t held = 0;         ///< The bytes held now.
    uint64_t peak = 0;         ///< The most bytes held at once.
    uint64_t reservations = 0; ///< The reservations granted.

  private:
    HostHeapMemory _host;
    /// Whether it grants reservations.
    enum class Reservations : uint8_t
    {
        Granted, ///< It grants them, as the host's allocator does.
        Refused, ///< It refuses them, as an embedder past its budget does.
    };

    Reservations _reservations = Reservations::Granted;
    std::vector<std::span<std::byte>> _kept;
};

/// A heap with the fixtures' types, its roots by category, and an exception arena.
struct World
{
    /// A world whose heap reserves at most @p maxBytes from @p memory.
    explicit World(IHeapMemory& memory, uint64_t maxBytes = 64 * MinimumHalfBytes): heap { memory, maxBytes }
    {
    }

    /// What one collection works on, polling through @p poll.
    [[nodiscard]] CollectionContext context(ICollectionPoll& poll)
    {
        return CollectionContext {
            .heap = heap,
            .layouts = layouts,
            .exceptions = exceptions,
            .roots =
                RootSources {
                    .store = store, .registrations = registrations, .host = host, .pending = pending },
            .poll = poll,
            .pendingBytes = 0,
        };
    }

    /// A new object of @p shape, of @p length elements if an array, zeroed but for its header.
    [[nodiscard]] HeapOffset allocate(Shape shape, uint32_t length = 0)
    {
        auto const& layout = layouts.of(shape);
        auto const bytes = arrayBytes(layout, length);
        auto offset = heap.tryBump(bytes);
        if (!offset)
        {
            REQUIRE(heap.grow(bytes));
            offset = heap.tryBump(bytes);
        }
        REQUIRE(offset.has_value());
        initialize(*offset, shape, length);
        return *offset;
    }

    /// Writes a new object of @p shape at @p offset, of @p length elements if an array: zeroed but for its
    /// header.
    void initialize(HeapOffset offset, Shape shape, uint32_t length = 0)
    {
        auto const& layout = layouts.of(shape);
        auto* const object = heap.at(offset);
        std::memset(object, 0, static_cast<std::size_t>(arrayBytes(layout, length)));
        auto const typeId = static_cast<uint32_t>(shape);
        std::memcpy(object + ObjectTypeIdOffset, &typeId, sizeof(typeId));
        if (layout.elementBytes != 0)
            std::memcpy(object + ArrayLengthOffset, &length, sizeof(length));
    }

    /// A new Leaf holding @p value.
    [[nodiscard]] HeapOffset leaf(uint32_t value)
    {
        auto const offset = allocate(Shape::Leaf);
        std::memcpy(heap.at(offset) + LeafValueOffset, &value, sizeof(value));
        return offset;
    }

    /// The value of the Leaf at @p offset.
    [[nodiscard]] uint32_t leafValue(HeapOffset offset)
    {
        auto value = uint32_t { 0 };
        std::memcpy(&value, heap.at(offset) + LeafValueOffset, sizeof(value));
        return value;
    }

    /// Stores @p reference into the field at @p field of the object at @p object.
    void setField(HeapOffset object, uint32_t field, runtime::Ref const& reference)
    {
        auto const word = runtime::referenceWord(reference);
        std::memcpy(heap.at(object) + field, &word, sizeof(word));
    }

    /// The reference the field at @p field of the object at @p object holds.
    [[nodiscard]] runtime::Ref field(HeapOffset object, uint32_t field)
    {
        auto word = uint64_t { 0 };
        std::memcpy(&word, heap.at(object) + field, sizeof(word));
        return runtime::referenceOfWord(word);
    }

    /// The bytes of the active half's objects.
    [[nodiscard]] std::vector<std::byte> activeBytes()
    {
        auto const bytes = std::span(heap.base(), static_cast<std::size_t>(heap.usedBytes()));
        return { bytes.begin(), bytes.end() };
    }

    Heap heap;
    ShapeLayouts layouts;
    ExceptionArena exceptions;
    CellSource store;
    CellSource registrations;
    CellSource host;
    CellSource pending;
};

} // namespace isoline::garbagecollection::testing::shapes
