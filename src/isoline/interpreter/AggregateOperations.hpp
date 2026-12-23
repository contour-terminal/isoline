// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/interpreter/AggregateTable.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Context.hpp>
#include <isoline/interpreter/Operations.hpp>
#include <isoline/interpreter/SlotCodec.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Segment.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheck.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/runtime/ValueWords.hpp>

// The bodies of the GC operations (OperationFamily::Aggregates, P20 Task 15), as the reference interpreter's
// rules run them (reference/Aggregates.cpp), the oracle: the same traps in the same order, the same polls in
// the same order, the same step charges. An object is reached through the heap window (Context::heap), which
// every safepoint reads again. An allocating operation allocates first (allocateObject()), its operands still
// in their slots, which its site roots and a collection rewrites in place, and reads them only then: no
// reference is held anywhere a collection does not see across the allocation (D18).
//
// Included by the translation units that run the family (SwitchDispatchCold.cpp, TailCallAggregates.cpp), for
// Operations.hpp's operation<Id>() to find aggregateOperation()'s definition there.

namespace isoline::interpreter
{

namespace aggregates
{
    using garbagecollection::StorageKind;

    /// The largest payload an i31 holds: ref.i31 keeps an i32's low 31 bits.
    inline constexpr auto MaxI31Payload = (uint32_t { 1 } << 31U) - 1;

    /// The slots a value stored as @p kind takes in a frame: two for a vector or a reference, one otherwise.
    [[nodiscard]] constexpr uint32_t slotsOf(StorageKind kind) noexcept
    {
        return kind == StorageKind::V128 || kind == StorageKind::Ref ? 2U : 1U;
    }

    /// The bytes one field or element of @p kind takes in an object.
    [[nodiscard]] constexpr uint32_t bytesOf(StorageKind kind) noexcept
    {
        return garbagecollection::storageRowOf(kind).bytes;
    }

    /// The @p T in host byte order at @p at.
    template <typename T>
    [[nodiscard]] T loadBits(std::byte const* at) noexcept
    {
        auto bits = T {};
        std::memcpy(&bits, at, sizeof(bits));
        return bits;
    }

    /// Writes @p bits in host byte order at @p at.
    template <typename T>
    void storeBits(std::byte* at, T bits) noexcept
    {
        std::memcpy(at, &bits, sizeof(bits));
    }

    /// The reference in the two slots from @p slots, as loadReference() decodes it (runtime::decodeWords()),
    /// inline: the GC operations read a reference on every access, and the general decoder builds a Value.
    [[nodiscard]] inline runtime::Ref loadSlots(Slot const* slots) noexcept
    {
        auto const reference = runtime::referenceOfWords(slots[0], slots[1]);
        Require(runtime::isStoredForm(reference));
        return reference;
    }

    /// Stores @p reference into the two slots from @p slots, as storeReference() encodes it
    /// (runtime::encodeWords()), inline: a null as its hierarchy's bottom.
    inline void storeSlots(runtime::Ref const& reference, Slot* slots) noexcept
    {
        auto const stored =
            reference.kind == runtime::RefKind::Null ? runtime::nullReference(reference.heap) : reference;
        slots[0] = runtime::referenceTagWord(stored);
        slots[1] = stored.address;
    }

    /// Reads the field or element at @p at, stored as @p kind (D3), into the slots from @p slots, as
    /// runtime::readStored() reads it: a packed one extended to an i32 as @p Extend says, a reference from
    /// its one word.
    template <binary::Extension Extend>
    void loadStored(std::byte const* at, StorageKind kind, Slot* slots) noexcept
    {
        switch (kind)
        {
            case StorageKind::I8: {
                auto const bits = loadBits<uint8_t>(at);
                slots[0] = Extend == binary::Extension::Sign
                               ? Slot { static_cast<uint32_t>(int32_t { static_cast<int8_t>(bits) }) }
                               : Slot { bits };
                return;
            } // uncovered(case-return-brace)
            case StorageKind::I16: {
                auto const bits = loadBits<uint16_t>(at);
                slots[0] = Extend == binary::Extension::Sign
                               ? Slot { static_cast<uint32_t>(int32_t { static_cast<int16_t>(bits) }) }
                               : Slot { bits };
                return;
            } // uncovered(case-return-brace)
            case StorageKind::I32:
            case StorageKind::F32: slots[0] = loadBits<uint32_t>(at); return;
            case StorageKind::I64:
            case StorageKind::F64: slots[0] = loadBits<uint64_t>(at); return;
            case StorageKind::V128: std::memcpy(slots, at, 2 * sizeof(Slot)); return;
            case StorageKind::Ref: break;
        }
        storeSlots(runtime::refOf(loadBits<uint64_t>(at)), slots);
    }

    /// Writes the value in the slots from @p slots into the field or element at @p at, stored as @p kind
    /// (D3), as runtime::writeStored() writes it: a packed kind keeps the i32's low bits, a reference its one
    /// word.
    inline void storeStored(std::byte* at, StorageKind kind, Slot const* slots) noexcept
    {
        switch (kind)
        {
            case StorageKind::I8: storeBits(at, static_cast<uint8_t>(slots[0])); return;
            case StorageKind::I16: storeBits(at, static_cast<uint16_t>(slots[0])); return;
            case StorageKind::I32:
            case StorageKind::F32: storeBits(at, static_cast<uint32_t>(slots[0])); return;
            case StorageKind::I64:
            case StorageKind::F64: storeBits(at, slots[0]); return;
            case StorageKind::V128: std::memcpy(at, slots, 2 * sizeof(Slot)); return;
            case StorageKind::Ref: break;
        }
        storeBits(at, runtime::wordOf(loadSlots(slots)));
    }

    /// Writes the element of @p kind whose little-endian bytes are @p bytes at @p at, in host byte order:
    /// what array.new_data and array.init_data read a data segment as (D3), on a host of either byte order.
    /// Precondition: @p kind is numeric or a vector, as validation makes a data segment's array's elements.
    inline void storeLittleEndian(std::byte* at, StorageKind kind, std::span<std::byte const> bytes) noexcept
    {
        if (kind == StorageKind::V128)
        {
            storeBits(at, runtime::v128FromBytes(bytes.first<16>()).lanes);
            return;
        }
        auto raw = uint64_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
            raw |= uint64_t { std::to_integer<uint8_t>(bytes[index]) } << (8U * index);
        switch (bytes.size())
        {
            case 1: storeBits(at, static_cast<uint8_t>(raw)); return;
            case 2: storeBits(at, static_cast<uint16_t>(raw)); return;
            case 4: storeBits(at, static_cast<uint32_t>(raw)); return;
            default: storeBits(at, raw); return;
        }
    }

    /// The element count of the array at @p object.
    [[nodiscard]] inline uint32_t lengthOf(std::byte const* object) noexcept
    {
        return loadBits<uint32_t>(object + garbagecollection::ArrayLengthOffset);
    }

    /// Element @p index of the array at @p object, its elements stored as @p kind.
    [[nodiscard]] inline std::byte* elementAt(std::byte* object, StorageKind kind, uint64_t index) noexcept
    {
        return object + garbagecollection::ArrayHeaderBytes + (index * bytesOf(kind));
    }

    /// Tells the store's write barrier of a reference stored at @p at of the object @p object, at @p
    /// reference (D4), where the store has one.
    inline void barrier(Context& context,
                        runtime::Ref const& reference,
                        std::byte const* object,
                        std::byte const* at)
    {
        if (context.barrier != garbagecollection::BarrierKind::None)
            context.store.recordReferenceStore(reference.address, static_cast<uint32_t>(at - object));
    }

    /// Allocates what @p request names (allocateObject()), on a copy of the registers @p state, whose
    /// registers it takes back: out-of-line code never has the dispatch's own registers' address.
    [[nodiscard]] inline std::expected<runtime::Ref, runtime::Trap> allocate(
        State& state, ObjectRequest const& request) noexcept
    {
        auto registers = state;
        auto made = allocateObject(registers, request);
        state = registers;
        return made;
    }

    /// The TypeId of the current frame's instance's type @p index.
    [[nodiscard]] inline runtime::TypeId typeOf(State const& state, Word index) noexcept
    {
        return state.context->instance->types[static_cast<std::size_t>(index)];
    }

    /// The elements' storage kind of the array type @p type of the store.
    [[nodiscard]] inline StorageKind elementKindOf(State const& state, runtime::TypeId type) noexcept
    {
        return state.context->store.objectLayouts().layoutOf(type).elementKind;
    }

    /// How a bulk array operation polls before its granules (D5, as the reference does).
    enum class GranulePolls : uint8_t
    {
        WhenSeveral, ///< Only when its elements take more than one granule: array.new, array.new_default.
        Always,      ///< Before every granule, the first too: every other bulk array operation.
    };

    /// Runs @p work over @p count elements of @p elementBytes bytes each in granules of
    /// runtime::BulkPollBytes bytes, polling at BulkGranule through the executor's gate before each as
    /// @p polls says, in @p order (runtime::forEachGranule()).
    /// @return Nothing, or a poll's trap.
    template <typename Work>
    [[nodiscard]] std::expected<void, runtime::Trap> inGranules(State& state,
                                                                uint64_t count,
                                                                uint32_t elementBytes,
                                                                runtime::GranuleOrder order,
                                                                GranulePolls polls,
                                                                Work const& work) noexcept
    {
        auto const granule = runtime::BulkPollBytes / elementBytes;
        if (polls == GranulePolls::WhenSeveral && count <= granule)
        {
            work(0, count);
            return {};
        }
        auto& context = *state.context;
        // The countdown the polls take, a local of its own: the registers never have their address taken.
        auto stepsLeft = state.stepsLeft;
        auto poll = [&context, &stepsLeft]() noexcept {
            return context.gate.poll(runtime::PollSite::BulkGranule, stepsLeft);
        };
        auto done = runtime::forEachGranule(count, granule, order, poll, work);
        state.stepsLeft = stepsLeft;
        return done;
    }

    /// The bytes of the current frame's instance's data segment @p index: none once dropped.
    [[nodiscard]] inline std::span<std::byte const> dataOf(State const& state, uint32_t index) noexcept
    {
        return state.context->instance->data[index].value_or(std::span<std::byte const> {});
    }

    /// The items of the current frame's instance's element segment @p index: none once dropped.
    [[nodiscard]] inline std::span<runtime::Ref const> elementsOf(State const& state, uint32_t index) noexcept
    {
        auto const& segment = state.context->instance->elements[index];
        return segment ? std::span<runtime::Ref const> { *segment } : std::span<runtime::Ref const> {};
    }

    /// Whether a reference an element store writes is told to the barrier (D4): array.init_elem's is, an
    /// array.new_elem's initializes the array it allocated.
    enum class ElementStore : uint8_t
    {
        Initialization, ///< Into the array the operation allocated: no barrier.
        Assignment,     ///< Into an array that exists: the barrier is told.
    };

    /// Writes @p count elements of the array @p reference of storage kind @p kind from @p destination on,
    /// decoded from the little-endian bytes of @p data from its byte @p source on, polling before every
    /// granule (array.new_data, array.init_data). The ranges are checked.
    [[nodiscard]] inline std::expected<void, runtime::Trap> copyData(State& state,
                                                                     runtime::Ref const& reference,
                                                                     StorageKind kind,
                                                                     uint64_t destination,
                                                                     std::span<std::byte const> data,
                                                                     uint64_t source,
                                                                     uint64_t count) noexcept
    {
        auto* const object = objectIn(state.context->heap, reference.address);
        auto const size = bytesOf(kind);
        return inGranules(state,
                          count,
                          size,
                          runtime::GranuleOrder::Ascending,
                          GranulePolls::Always,
                          [&](uint64_t first, uint64_t items) noexcept {
                              // A little-endian host stores the segment's bytes as they are: one memcpy.
                              if constexpr (std::endian::native == std::endian::little)
                                  std::memcpy(elementAt(object, kind, destination + first),
                                              data.data() + source + (first * size),
                                              items * size);
                              else
                                  for (auto const index: std::views::iota(first, first + items))
                                      storeLittleEndian(elementAt(object, kind, destination + index),
                                                        kind,
                                                        data.subspan(source + (index * size), size));
                          });
    }

    /// Writes @p count elements of the array @p reference from @p destination on from the items of element
    /// segment @p segment from @p source on, polling before every granule (array.new_elem, array.init_elem),
    /// each store told to the barrier as @p store says. The segment is read here, after any allocation: a
    /// root of the store's, it is where a collection left it. The ranges are checked.
    [[nodiscard]] inline std::expected<void, runtime::Trap> copyElements(State& state,
                                                                         runtime::Ref const& reference,
                                                                         uint64_t destination,
                                                                         uint32_t segment,
                                                                         uint64_t source,
                                                                         uint64_t count,
                                                                         ElementStore store) noexcept
    {
        auto& context = *state.context;
        auto const items = elementsOf(state, segment);
        auto* const object = objectIn(context.heap, reference.address);
        auto const told =
            store == ElementStore::Assignment && context.barrier != garbagecollection::BarrierKind::None;
        return inGranules(state,
                          count,
                          bytesOf(StorageKind::Ref),
                          runtime::GranuleOrder::Ascending,
                          GranulePolls::Always,
                          [&](uint64_t first, uint64_t granule) noexcept {
                              for (auto const index: std::views::iota(first, first + granule))
                              {
                                  auto* const at = elementAt(object, StorageKind::Ref, destination + index);
                                  storeBits(at, runtime::wordOf(items[source + index]));
                                  if (told) [[unlikely]]
                                      barrier(context, reference, object, at);
                              }
                          });
    }

    /// Writes @p count copies of the element of storage kind @p kind in @p element's bytes (one element's,
    /// stored as storeStored() stores it) from @p at on: the elements of one granule of array.new or
    /// array.fill, filled at the element's width rather than through storeStored()'s switch per element.
    inline void fillElements(std::byte* at,
                             StorageKind kind,
                             std::byte const* element,
                             uint64_t count) noexcept
    {
        auto const fillAs = [at, element, count]<typename T>(std::type_identity<T>) noexcept {
            auto const bits = loadBits<T>(element);
            for (auto const index: std::views::iota(uint64_t { 0 }, count))
                storeBits(at + (index * sizeof(T)), bits);
        };
        switch (bytesOf(kind))
        {
            case 1: std::memset(at, std::to_integer<int>(element[0]), count); return;
            case 2: fillAs(std::type_identity<uint16_t> {}); return;
            case 4: fillAs(std::type_identity<uint32_t> {}); return;
            case 8: fillAs(std::type_identity<uint64_t> {}); return;
            default: break;
        }
        for (auto const index: std::views::iota(uint64_t { 0 }, count))
            std::memcpy(at + (index * bytesOf(kind)), element, bytesOf(kind));
    }

    /// Leaves with @p trap: what an operation's allocation or poll stopped it with.
    [[nodiscard]] inline Flow leave(State& state, runtime::Trap const& trap) noexcept
    {
        return leaveTrapped(*state.context, state.stepsLeft, trap);
    }

    /// The reference in the two slots from @p slot.
    [[nodiscard]] inline runtime::Ref referenceAt(Slot const* fp, uint32_t slot) noexcept
    {
        return loadSlots(fp + slot);
    }
    /// struct.new and struct.new_default: a struct of the type the immediate names, allocated first, then its
    /// fields written from their slots (struct.new), which the collection the allocation may run left where
    /// the objects are now; the reference to it written to the first slot operand.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow structNewOperation(State& state) noexcept
    {
        auto const type = typeOf(state, immediateOperand<Id, 0>(state.pc));
        auto const made = allocate(state, ObjectRequest { .type = type });
        if (!made) [[unlikely]]
            return leave(state, made.error());
        auto* const fp = state.fp;
        auto const base = slotOperand<0>(state.pc);
        if constexpr (Id == OperationId::StructNew)
        {
            auto& store = state.context->store;
            auto const& fields = std::get<binary::StructType>(store.subType(type).composite).fields;
            auto const& offsets = store.objectLayouts().layoutOf(type).fieldOffsets;
            auto* const object = objectIn(state.context->heap, made->address);
            auto slot = base;
            for (auto const index: std::views::iota(std::size_t { 0 }, fields.size()))
            {
                auto const kind = garbagecollection::storageKindOf(fields[index].storage);
                storeStored(object + offsets[index], kind, fp + slot);
                slot += slotsOf(kind);
            }
        }
        storeSlots(*made, fp + base);
        return next<Id>(state);
    }

    /// struct.get, struct.get_s, struct.get_u and struct.set: the field the immediate's word names
    /// (fieldWord()), of the struct the reference refers to, or NullStructReference.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow structFieldOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const* pc = state.pc;
        constexpr auto ReferenceOperand = Id == OperationId::StructSet ? 0U : 1U;
        if (isNullReference(fp[slotOperand<ReferenceOperand>(pc)])) [[unlikely]]
            return trapFlow(runtime::TrapCode::NullStructReference);
        auto const reference = referenceAt(fp, slotOperand<ReferenceOperand>(pc));
        auto const word = immediateOperand<Id, 0>(pc);
        auto* const object = objectIn(state.context->heap, reference.address);
        auto* const at = object + fieldOffsetOf(word);
        auto const kind = storageKindOfWord(word);
        if constexpr (Id == OperationId::StructSet)
        {
            storeStored(at, kind, fp + slotOperand<1>(pc));
            if (kind == StorageKind::Ref)
                barrier(*state.context, reference, object, at);
        }
        else
            loadStored<Id == OperationId::StructGetS ? binary::Extension::Sign : binary::Extension::Zero>(
                at, kind, fp + slotOperand<0>(pc));
        return next<Id>(state);
    }

    /// array.new, array.new_default and array.new_fixed: an array of the type the first immediate names,
    /// allocated first, its length and values still in their slots; then its elements written, array.new's in
    /// granules (D5), and the reference to it written to the first slot operand.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow arrayNewOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const base = slotOperand<0>(state.pc);
        auto const type = typeOf(state, immediateOperand<Id, 0>(state.pc));
        auto const kind = elementKindOf(state, type);
        auto length = uint32_t { 0 };
        if constexpr (Id == OperationId::ArrayNew)
            length = static_cast<uint32_t>(fp[base + slotsOf(kind)]);
        else if constexpr (Id == OperationId::ArrayNewDefault)
            length = static_cast<uint32_t>(fp[slotOperand<1>(state.pc)]);
        else
            length = static_cast<uint32_t>(immediateOperand<Id, 1>(state.pc));
        auto const made = allocate(state, ObjectRequest { .type = type, .length = length });
        if (!made) [[unlikely]]
            return leave(state, made.error());
        auto* const object = objectIn(state.context->heap, made->address);
        if constexpr (Id == OperationId::ArrayNewFixed)
        {
            for (auto const index: std::views::iota(uint32_t { 0 }, length))
                storeStored(elementAt(object, kind, index), kind, fp + base + (index * slotsOf(kind)));
        }
        else
        {
            // array.new_default's allocation wrote the defaults; its granules poll all the same (D5).
            // array.new's value is encoded once, each granule then a fill at its width.
            auto element = std::array<std::byte, 2 * sizeof(Slot)> {};
            if constexpr (Id == OperationId::ArrayNew)
                storeStored(element.data(), kind, fp + base);
            auto const filled =
                inGranules(state,
                           length,
                           bytesOf(kind),
                           runtime::GranuleOrder::Ascending,
                           GranulePolls::WhenSeveral,
                           [&]([[maybe_unused]] uint64_t first, [[maybe_unused]] uint64_t count) noexcept {
                               // array.new_default's elements are the allocation's defaults: its granules
                               // poll alone.
                               if constexpr (Id == OperationId::ArrayNew)
                                   fillElements(elementAt(object, kind, first), kind, element.data(), count);
                           });
            if (!filled) [[unlikely]]
                return leave(state, filled.error());
        }
        storeSlots(*made, fp + base);
        return next<Id>(state);
    }

    /// array.new_data and array.new_elem: an array of the popped length, its elements the segment's from the
    /// popped offset, the range checked against the segment first (OutOfBoundsMemoryAccess,
    /// OutOfBoundsTableAccess), then allocated and filled in granules.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow arrayNewSegmentOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const indices = immediateOperand<Id, 0>(state.pc);
        auto const type = typeOf(state, firstIndexOf(indices));
        auto const segment = secondIndexOf(indices);
        auto const destination = slotOperand<0>(state.pc);
        auto const offset = static_cast<uint32_t>(fp[slotOperand<1>(state.pc)]);
        auto const length = static_cast<uint32_t>(fp[slotOperand<2>(state.pc)]);
        if constexpr (Id == OperationId::ArrayNewData)
        {
            auto const kind = elementKindOf(state, type);
            if (!runtime::fits(offset, uint64_t { length } * bytesOf(kind), dataOf(state, segment).size()))
                [[unlikely]]
                return trapFlow(runtime::TrapCode::OutOfBoundsMemoryAccess);
            auto const made = allocate(state, ObjectRequest { .type = type, .length = length });
            if (!made) [[unlikely]]
                return leave(state, made.error());
            if (auto const copied = copyData(state, *made, kind, 0, dataOf(state, segment), offset, length);
                !copied) [[unlikely]]
                return leave(state, copied.error());
            storeSlots(*made, fp + destination);
        }
        else
        {
            if (!runtime::fits(offset, length, elementsOf(state, segment).size())) [[unlikely]]
                return trapFlow(runtime::TrapCode::OutOfBoundsTableAccess);
            auto const made = allocate(state, ObjectRequest { .type = type, .length = length });
            if (!made) [[unlikely]]
                return leave(state, made.error());
            if (auto const copied =
                    copyElements(state, *made, 0, segment, offset, length, ElementStore::Initialization);
                !copied) [[unlikely]]
                return leave(state, copied.error());
            storeSlots(*made, fp + destination);
        }
        return next<Id>(state); // uncovered(after-constexpr-else)
    }

    /// array.get, array.get_s, array.get_u, array.set and array.len: the element at the index, of the array
    /// the reference refers to, or NullArrayReference, or ArrayOutOfBounds.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow arrayElementOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const* pc = state.pc;
        constexpr auto ReferenceOperand = Id == OperationId::ArraySet ? 0U : 1U;
        if (isNullReference(fp[slotOperand<ReferenceOperand>(pc)])) [[unlikely]]
            return trapFlow(runtime::TrapCode::NullArrayReference);
        auto const reference = referenceAt(fp, slotOperand<ReferenceOperand>(pc));
        auto* const object = objectIn(state.context->heap, reference.address);
        if constexpr (Id == OperationId::ArrayLen)
        {
            fp[slotOperand<0>(pc)] = lengthOf(object);
            return next<Id>(state);
        }
        else
        {
            constexpr auto IndexOperand = Id == OperationId::ArraySet ? 1U : 2U;
            auto const index = static_cast<uint32_t>(fp[slotOperand<IndexOperand>(pc)]);
            if (index >= lengthOf(object)) [[unlikely]]
                return trapFlow(runtime::TrapCode::ArrayOutOfBounds);
            auto const kind = storageKindOfWord(immediateOperand<Id, 0>(pc));
            auto* const at = elementAt(object, kind, index);
            if constexpr (Id == OperationId::ArraySet)
            {
                storeStored(at, kind, fp + slotOperand<2>(pc));
                if (kind == StorageKind::Ref)
                    barrier(*state.context, reference, object, at);
            }
            else
                loadStored<Id == OperationId::ArrayGetS ? binary::Extension::Sign : binary::Extension::Zero>(
                    at, kind, fp + slotOperand<0>(pc));
            return next<Id>(state);
        }
    }

    /// array.fill: the count of elements from the offset become the value, in granules, the range checked
    /// first.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow arrayFillOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const* pc = state.pc;
        if (isNullReference(fp[slotOperand<0>(pc)])) [[unlikely]]
            return trapFlow(runtime::TrapCode::NullArrayReference);
        auto const reference = referenceAt(fp, slotOperand<0>(pc));
        auto* const object = objectIn(state.context->heap, reference.address);
        auto const offset = static_cast<uint32_t>(fp[slotOperand<1>(pc)]);
        auto const* const value = fp + slotOperand<2>(pc);
        auto const count = static_cast<uint32_t>(fp[slotOperand<3>(pc)]);
        if (!runtime::fits(offset, count, lengthOf(object))) [[unlikely]]
            return trapFlow(runtime::TrapCode::ArrayOutOfBounds);
        auto const kind = storageKindOfWord(immediateOperand<Id, 0>(pc));
        auto& context = *state.context;
        // The value as an element stores it, encoded once: each granule is then a fill at its width.
        auto element = std::array<std::byte, 2 * sizeof(Slot)> {};
        storeStored(element.data(), kind, value);
        auto const told = kind == StorageKind::Ref && context.barrier != garbagecollection::BarrierKind::None;
        auto const filled = inGranules(
            state,
            count,
            bytesOf(kind),
            runtime::GranuleOrder::Ascending,
            GranulePolls::Always,
            [&](uint64_t first, uint64_t items) noexcept {
                fillElements(elementAt(object, kind, offset + first), kind, element.data(), items);
                if (told) [[unlikely]]
                    for (auto const index: std::views::iota(first, first + items))
                        barrier(context, reference, object, elementAt(object, kind, offset + index));
            });
        if (!filled) [[unlikely]]
            return leave(state, filled.error());
        return next<Id>(state);
    }

    /// array.copy: the count of elements of the source array from its offset to the destination array from
    /// its offset, in granules, downwards when the destination lies above the source (runtime::copyOrder()),
    /// each granule one memmove; both ranges checked first.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow arrayCopyOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const base = slotOperand<0>(state.pc);
        if (isNullReference(fp[base + ArrayCopyOperands::Destination])
            || isNullReference(fp[base + ArrayCopyOperands::Source])) [[unlikely]]
            return trapFlow(runtime::TrapCode::NullArrayReference);
        auto const destination = referenceAt(fp, base + ArrayCopyOperands::Destination);
        auto const source = referenceAt(fp, base + ArrayCopyOperands::Source);
        auto const destinationOffset = static_cast<uint32_t>(fp[base + ArrayCopyOperands::DestinationOffset]);
        auto const sourceOffset = static_cast<uint32_t>(fp[base + ArrayCopyOperands::SourceOffset]);
        auto const count = static_cast<uint32_t>(fp[base + ArrayCopyOperands::Count]);
        auto& context = *state.context;
        auto* const to = objectIn(context.heap, destination.address);
        auto* const from = objectIn(context.heap, source.address);
        if (!runtime::fits(destinationOffset, count, lengthOf(to))
            || !runtime::fits(sourceOffset, count, lengthOf(from))) [[unlikely]]
            return trapFlow(runtime::TrapCode::ArrayOutOfBounds);
        auto const kind = storageKindOfWord(immediateOperand<Id, 0>(state.pc));
        auto const order = runtime::copyOrder(sourceOffset, destinationOffset);
        auto const told = kind == StorageKind::Ref && context.barrier != garbagecollection::BarrierKind::None;
        auto const copied = inGranules(
            state,
            count,
            bytesOf(kind),
            order,
            GranulePolls::Always,
            [&](uint64_t first, uint64_t items) noexcept {
                // The granule as one memmove, overlapping or not: what copying its elements one
                // by one in the granules' direction leaves, as the reference copies them.
                std::memmove(elementAt(to, kind, destinationOffset + first),
                             elementAt(from, kind, sourceOffset + first),
                             items * bytesOf(kind));
                if (!told) [[likely]]
                    return;
                // The barrier is told of every reference stored, in the order they were.
                auto const tell = [&](uint64_t index) noexcept {
                    barrier(context, destination, to, elementAt(to, kind, destinationOffset + index));
                };
                auto const indices = std::views::iota(first, first + items);
                if (order == runtime::GranuleOrder::Ascending)
                    std::ranges::for_each(indices, tell);
                else
                    std::ranges::for_each(indices | std::views::reverse, tell);
            });
        if (!copied) [[unlikely]]
            return leave(state, copied.error());
        return next<Id>(state);
    }

    /// array.init_data and array.init_elem: the count of elements from the destination offset, the segment's
    /// from its source offset; the array's range checked first (ArrayOutOfBounds), then the segment's
    /// (OutOfBoundsMemoryAccess, OutOfBoundsTableAccess).
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow arrayInitOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const* pc = state.pc;
        if (isNullReference(fp[slotOperand<0>(pc)])) [[unlikely]]
            return trapFlow(runtime::TrapCode::NullArrayReference);
        auto const reference = referenceAt(fp, slotOperand<0>(pc));
        auto const destination = static_cast<uint32_t>(fp[slotOperand<1>(pc)]);
        auto const source = static_cast<uint32_t>(fp[slotOperand<2>(pc)]);
        auto const count = static_cast<uint32_t>(fp[slotOperand<3>(pc)]);
        if (!runtime::fits(destination, count, lengthOf(objectIn(state.context->heap, reference.address))))
            [[unlikely]]
            return trapFlow(runtime::TrapCode::ArrayOutOfBounds);
        auto const indices = immediateOperand<Id, 0>(pc);
        auto const segment = firstIndexOf(indices);
        auto done = std::expected<void, runtime::Trap> {};
        if constexpr (Id == OperationId::ArrayInitData)
        {
            auto const kind = static_cast<StorageKind>(secondIndexOf(indices));
            auto const data = dataOf(state, segment);
            if (!runtime::fits(source, uint64_t { count } * bytesOf(kind), data.size())) [[unlikely]]
                return trapFlow(runtime::TrapCode::OutOfBoundsMemoryAccess);
            done = copyData(state, reference, kind, destination, data, source, count);
        }
        else
        {
            if (!runtime::fits(source, count, elementsOf(state, segment).size())) [[unlikely]]
                return trapFlow(runtime::TrapCode::OutOfBoundsTableAccess);
            done =
                copyElements(state, reference, destination, segment, source, count, ElementStore::Assignment);
        }
        if (!done) [[unlikely]]
            return leave(state, done.error());
        return next<Id>(state);
    }

    /// ref.i31, i31.get_s, i31.get_u and ref.eq.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow scalarReferenceOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const* pc = state.pc;
        if constexpr (Id == OperationId::RefI31)
            storeSlots(
                runtime::Ref { .kind = runtime::RefKind::I31,
                               .heap = { .kind = binary::AbstractHeapType::Any },
                               .address = static_cast<uint32_t>(fp[slotOperand<1>(pc)]) & MaxI31Payload },
                fp + slotOperand<0>(pc));
        else if constexpr (Id == OperationId::RefEq)
            fp[slotOperand<0>(pc)] = runtime::referencesEqual(referenceAt(fp, slotOperand<1>(pc)),
                                                              referenceAt(fp, slotOperand<2>(pc)))
                                         ? 1U
                                         : 0U;
        else
        {
            if (isNullReference(fp[slotOperand<1>(pc)])) [[unlikely]]
                return trapFlow(runtime::TrapCode::NullI31Reference);
            auto const payload = referenceAt(fp, slotOperand<1>(pc)).address;
            fp[slotOperand<0>(pc)] = Id == OperationId::I31GetS
                                         ? static_cast<uint32_t>(static_cast<int32_t>(payload << 1U) >> 1U)
                                         : payload;
        }
        return next<Id>(state); // uncovered(after-constexpr-else)
    }

    /// The reference kinds runtime::CastTable lists for each abstract heap, a bit per RefKind, by the heap's
    /// kind: what a cast to eq, struct, array or i31 holds for, viewed by any (D2); 0 for every other heap.
    inline constexpr auto CastKinds = [] {
        auto kinds = std::array<uint32_t, static_cast<std::size_t>(binary::LastAbstractHeapType) + 1> {};
        for (auto const& row: runtime::CastTable)
            kinds[static_cast<std::size_t>(row.heap)] |= uint32_t { 1 } << static_cast<uint32_t>(row.kind);
        return kinds;
    }();

    /// Whether @p reference is of the cast target @p cast names (castWord()) in the current frame's instance,
    /// as the reference interpreter decides it (runtime::checkValues()): a null by the target's nullability;
    /// a GC object or a function to a defined type by its own type, equal (the fast path) or declared below
    /// it (the display, D11); anything else through the store's tables (runtime::isReferenceOf()).
    [[nodiscard]] inline bool castHolds(Context const& context,
                                        runtime::Ref const& reference,
                                        Word cast) noexcept
    {
        if (reference.kind == runtime::RefKind::Null)
            return castNullabilityOf(cast) == binary::Nullable::Yes;
        auto const heap = castHeapOf(cast);
        // A cast to eq, struct, array or i31 by the reference's kind alone, as runtime::isReferenceOf()
        // decides it there (RankTable's ByCast): validation puts the operand in the any hierarchy, whose
        // non-null references are all viewed by any (D2), so CastTable's row for the kind is the whole
        // decision.
        if (auto const kinds = CastKinds[static_cast<std::size_t>(heap)]; kinds != 0)
            return ((kinds >> static_cast<uint32_t>(reference.kind)) & 1U) != 0;
        if (heap != binary::AbstractHeapType::Concrete)
            return runtime::isReferenceOf(context.store,
                                          reference,
                                          binary::ValueType { .kind = binary::ValueKind::Ref,
                                                              .nullable = castNullabilityOf(cast),
                                                              .heap = { .kind = heap } });
        auto actual = runtime::TypeId {};
        switch (reference.kind)
        {
            case runtime::RefKind::Struct:
            case runtime::RefKind::Array:
                actual = loadBits<uint32_t>(objectIn(context.heap, reference.address)
                                            + garbagecollection::ObjectTypeIdOffset);
                break;
            case runtime::RefKind::Func: actual = context.store.function(reference.address).typeId; break;
            default: return false; // an i31, a host object, an exception: no defined type
        }
        auto const target = context.instance->types[castTypeIndexOf(cast)];
        return actual == target || runtime::isSubtypeByDisplay(context.displays, actual, target);
    }

    /// ref.test and ref.test null: 1 where the reference is of the target type, 0 otherwise.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow refTestOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const* pc = state.pc;
        auto const holds =
            castHolds(*state.context, referenceAt(fp, slotOperand<1>(pc)), immediateOperand<Id, 0>(pc));
        fp[slotOperand<0>(pc)] = holds ? 1U : 0U;
        return next<Id>(state);
    }

    /// ref.cast and ref.cast null: the reference, moved to the destination where it is of the target type;
    /// CastFailure otherwise.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow refCastOperation(State& state) noexcept
    {
        auto* const fp = state.fp;
        auto const* pc = state.pc;
        if (!castHolds(*state.context, referenceAt(fp, slotOperand<1>(pc)), immediateOperand<Id, 0>(pc)))
            [[unlikely]]
            return trapFlow(runtime::TrapCode::CastFailure);
        moveSlots(fp, slotOperand<0>(pc), slotOperand<1>(pc), 2);
        return next<Id>(state);
    }

    /// any.convert_extern and extern.convert_any: the reference viewed by the other hierarchy (D2).
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow convertOperation(State& state) noexcept
    {
        constexpr auto View = Id == OperationId::AnyConvertExtern ? binary::AbstractHeapType::Any
                                                                  : binary::AbstractHeapType::Extern;
        auto* const fp = state.fp;
        auto const* pc = state.pc;
        storeSlots(runtime::viewedBy(referenceAt(fp, slotOperand<1>(pc)), View), fp + slotOperand<0>(pc));
        return next<Id>(state);
    }

    /// The CastBranchTable row of @p id, or NoRow.
    [[nodiscard]] consteval std::size_t castBranchRowOf(OperationId id) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, CastBranchTable.size()))
        {
            auto const& row = CastBranchTable[index];
            if (id == row.branch || id == row.branchLoop || id == row.move || id == row.moveLoop)
                return index;
        }
        return detail::NoRow;
    }

    /// br_on_cast and br_on_cast_fail (CastBranchTable): when the reference's cast succeeds, or fails, it
    /// moves the label's values where it has to (the count's slots that end with the reference's), polls to a
    /// loop label, and branches; otherwise the reference stays where it is.
    template <OperationId Id>
    [[nodiscard]] ISOLINE_INTERPRETER_BODY Flow castBranchOperation(State& state) noexcept
    {
        constexpr auto Branch = CastBranchTable[castBranchRowOf(Id)];
        constexpr auto Loop = Id == Branch.branchLoop || Id == Branch.moveLoop ? LoopPoll::Yes : LoopPoll::No;
        constexpr auto Moves = Id == Branch.move || Id == Branch.moveLoop;
        constexpr auto BranchesWhen = Branch.opcode == binary::Opcode::BrOnCast;
        auto const referenceSlot = slotOperand<0>(state.pc);
        auto const holds = castHolds(
            *state.context, referenceAt(state.fp, referenceSlot), immediateOperand<Id, 0>(state.pc));
        if (holds != BranchesWhen)
            return next<Id>(state);
        auto const target = immediateOperand<Id, 1>(state.pc);
        if constexpr (Moves)
        {
            auto const count = target >> 32U;
            moveSlots(
                state.fp, slotOperand<1>(state.pc), static_cast<uint32_t>(referenceSlot + 2 - count), count);
        }
        return branchTo<Loop>(state, target);
    }

} // namespace aggregates

/// Runs GC operation @p Id (OperationFamily::Aggregates).
/// @param state The registers; pc is left at the operation that runs next.
/// @return Flow::Continue to go on, or how execution stops.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow aggregateOperation(State& state) noexcept
{
    if constexpr (Id == OperationId::StructNew || Id == OperationId::StructNewDefault)
        return aggregates::structNewOperation<Id>(state);
    else if constexpr (Id == OperationId::StructGet || Id == OperationId::StructGetS
                       || Id == OperationId::StructGetU || Id == OperationId::StructSet)
        return aggregates::structFieldOperation<Id>(state);
    else if constexpr (Id == OperationId::ArrayNew || Id == OperationId::ArrayNewDefault
                       || Id == OperationId::ArrayNewFixed)
        return aggregates::arrayNewOperation<Id>(state);
    else if constexpr (Id == OperationId::ArrayNewData || Id == OperationId::ArrayNewElem)
        return aggregates::arrayNewSegmentOperation<Id>(state);
    else if constexpr (Id == OperationId::ArrayGet || Id == OperationId::ArrayGetS
                       || Id == OperationId::ArrayGetU || Id == OperationId::ArraySet
                       || Id == OperationId::ArrayLen)
        return aggregates::arrayElementOperation<Id>(state);
    else if constexpr (Id == OperationId::ArrayFill)
        return aggregates::arrayFillOperation<Id>(state);
    else if constexpr (Id == OperationId::ArrayCopy)
        return aggregates::arrayCopyOperation<Id>(state);
    else if constexpr (Id == OperationId::ArrayInitData || Id == OperationId::ArrayInitElem)
        return aggregates::arrayInitOperation<Id>(state);
    else if constexpr (Id == OperationId::RefTest || Id == OperationId::RefTestNull)
        return aggregates::refTestOperation<Id>(state);
    else if constexpr (Id == OperationId::RefCast || Id == OperationId::RefCastNull)
        return aggregates::refCastOperation<Id>(state);
    else if constexpr (Id == OperationId::AnyConvertExtern || Id == OperationId::ExternConvertAny)
        return aggregates::convertOperation<Id>(state);
    else if constexpr (aggregates::castBranchRowOf(Id) != detail::NoRow)
        return aggregates::castBranchOperation<Id>(state);
    else
    {
        static_assert(Id == OperationId::RefI31 || Id == OperationId::I31GetS || Id == OperationId::I31GetU
                          || Id == OperationId::RefEq,
                      "every GC operation has a body");
        return aggregates::scalarReferenceOperation<Id>(state);
    }
}

} // namespace isoline::interpreter
