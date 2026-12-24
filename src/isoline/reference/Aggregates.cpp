// SPDX-License-Identifier: Apache-2.0
#include <isoline/reference/Aggregates.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Segment.hpp>
#include <isoline/runtime/StoredValues.hpp>
#include <isoline/runtime/ValueCheck.hpp>

namespace isoline::reference
{

namespace
{
    using binary::Extension;
    using binary::Instruction;
    using binary::Opcode;
    using garbagecollection::HeapOffset;
    using garbagecollection::StorageKind;
    using runtime::F32;
    using runtime::F64;
    using runtime::I32;
    using runtime::I64;
    using runtime::readStored;
    using runtime::Ref;
    using runtime::RefKind;
    using runtime::Trap;
    using runtime::TrapCode;
    using runtime::TypeId;
    using runtime::Value;
    using runtime::writeStored;

    /// The outcome of one GC instruction.
    using Flow = std::expected<AggregateFlow, Trap>;

    /// The largest payload an i31 holds: ref.i31 keeps an i32's low 31 bits.
    constexpr auto MaxI31Payload = (uint32_t { 1 } << 31) - 1;

    /// The trap @p code ends an instruction with.
    [[nodiscard]] Flow trapWith(TrapCode code) noexcept
    {
        return std::unexpected { Trap { code } };
    }

    // --- Fields and elements, as the heap stores them (D3) ----------------------------------------------

    /// The @p T in host byte order at @p at.
    template <typename T>
    [[nodiscard]] T load(std::byte const* at) noexcept
    {
        auto bits = T {};
        std::memcpy(&bits, at, sizeof(bits));
        return bits;
    }

    /// The element of storage kind @p kind whose little-endian bytes are @p bytes, as array.new_data and
    /// array.init_data read a data segment: composed byte by byte, so on a host of either byte order.
    /// Precondition: @p kind is numeric or a vector, as validation makes a data segment's array's elements.
    /// A little-endian host discards every call of it (`if constexpr`), hence [[maybe_unused]].
    [[maybe_unused, nodiscard]] Value fromLittleEndian(std::span<std::byte const> bytes,
                                                       StorageKind kind) noexcept
    // uncovered-begin(big-endian-host)
    {
        if (kind == StorageKind::V128)
            return runtime::v128FromBytes(bytes.first<16>());
        auto raw = uint64_t { 0 };
        for (auto const [index, byte]: core::views::enumerate(bytes))
            raw |= uint64_t { std::to_integer<uint8_t>(byte) } << (8U * index);
        switch (kind)
        {
            case StorageKind::I64: return I64 { raw };
            case StorageKind::F32: return F32 { static_cast<uint32_t>(raw) };
            case StorageKind::F64: return F64 { raw };
            case StorageKind::I8:
            case StorageKind::I16:
            case StorageKind::I32:
            case StorageKind::V128:
            case StorageKind::Ref: break;
        }
        return I32 { static_cast<uint32_t>(raw) };
    }
    // uncovered-end(big-endian-host)

    /// Writes @p value into the @p count elements of @p size bytes each from @p first on, as writeStored()
    /// would one by one: the first written, its bytes then doubled into the rest.
    void fillStored(std::byte* first, uint64_t count, uint32_t size, StorageKind kind, Value const& value)
    {
        if (count == 0)
            return; // uncovered(speculative-empty-granule)
        writeStored(first, kind, value);
        auto const total = count * size;
        auto filled = uint64_t { size };
        while (filled < total)
        {
            auto const chunk = std::min(filled, total - filled);
            std::memcpy(first + filled, first, static_cast<std::size_t>(chunk));
            filled += chunk;
        }
    }

    /// The bytes one element of @p kind takes.
    [[nodiscard]] uint32_t bytesOf(StorageKind kind) noexcept
    {
        return garbagecollection::storageRowOf(kind).bytes;
    }

    /// Whether a reference an instruction writes into an element is a store the write barrier is told of
    /// (D4): an array.init_elem's is, an array.new_elem's initializes a new array.
    enum class ElementStore : uint8_t
    {
        Initialization, ///< Into the array the instruction allocated: no barrier.
        Assignment,     ///< Into an array that exists: the barrier is told.
    };

    /// When a br_on_cast or a br_on_cast_fail branches.
    enum class CastBranch : uint8_t
    {
        OnFailure, ///< br_on_cast_fail: when the cast fails.
        OnMatch,   ///< br_on_cast: when it succeeds.
    };

    /// How a bulk array instruction polls before its granules (D5).
    enum class GranulePolls : uint8_t
    {
        WhenSeveral, ///< Only when its elements take more than one granule: array.new, array.new_default.
        Always,      ///< Before every granule, the first too: every other bulk array instruction.
    };

    /// One GC instruction's execution: the machine it works on, and the steps its rules are made of.
    class Execution
    {
      public:
        explicit Execution(AggregateMachine const& machine) noexcept:
            _store { machine.store }, _instance { machine.instance }, _operands { machine.operands }
        {
        }

        // --- The operand stack ---

        void push(Value value) { _operands.push_back(value); }

        [[nodiscard]] Value pop()
        {
            Require(!_operands.empty());
            auto const value = _operands.back();
            _operands.pop_back();
            return value;
        }

        [[nodiscard]] uint32_t popI32() { return std::get<I32>(pop()).bits; }

        [[nodiscard]] Ref popRef() { return std::get<Ref>(pop()); }

        /// The reference on top, left where it is.
        [[nodiscard]] Ref peekRef() const
        {
            Require(!_operands.empty());
            return std::get<Ref>(_operands.back());
        }

        /// Moves the top @p count operands, the deepest first, into a vector of their own: the pending values
        /// an allocation roots as a span of its own, so that they alias no cell the operand stack's source
        /// reports (D18).
        [[nodiscard]] std::vector<Value> take(std::size_t count)
        {
            Require(_operands.size() >= count);
            auto const first = _operands.end() - static_cast<std::ptrdiff_t>(count);
            auto taken = std::vector<Value>(first, _operands.end());
            _operands.erase(first, _operands.end());
            return taken;
        }

        // --- Types and objects ---

        /// The TypeId of the instance's type @p index.
        [[nodiscard]] TypeId typeOf(uint32_t index) const { return _instance.types.at(index); }

        [[nodiscard]] binary::StructType const& structType(TypeId type) const
        {
            return std::get<binary::StructType>(_store.subType(type).composite);
        }

        [[nodiscard]] binary::ArrayType const& arrayType(TypeId type) const
        {
            return std::get<binary::ArrayType>(_store.subType(type).composite);
        }

        [[nodiscard]] garbagecollection::ObjectLayout const& layoutOf(TypeId type) const
        {
            return _store.objectLayouts().layoutOf(type);
        }

        /// The first byte of the object @p reference refers to.
        [[nodiscard]] std::byte* objectOf(Ref const& reference) { return _store.objectAt(reference.address); }

        /// The element count of the array @p reference refers to.
        [[nodiscard]] uint32_t lengthOf(Ref const& reference)
        {
            return load<uint32_t>(objectOf(reference) + garbagecollection::ArrayLengthOffset);
        }

        /// The offset of element @p index from the start of an array of type @p type.
        [[nodiscard]] uint64_t elementOffset(TypeId type, uint64_t index) const
        {
            auto const& layout = layoutOf(type);
            return layout.fixedBytes + (index * layout.elementBytes);
        }

        /// The address of element @p index of the array at @p object, whose type is @p type.
        [[nodiscard]] std::byte* elementOf(std::byte* object, TypeId type, uint64_t index) const
        {
            return object + elementOffset(type, index);
        }

        /// Tells the collector's write barrier of a reference stored at @p at of the object at @p reference
        /// (D4): every reference store of struct.set, array.set, array.fill, array.copy and array.init_elem.
        void barrier(Ref const& reference, std::byte const* object, std::byte const* at)
        {
            if (barrierKind() != garbagecollection::BarrierKind::None)
                _store.recordReferenceStore(reference.address, static_cast<uint32_t>(at - object));
        }

        /// The collector's write barrier (D4): a bulk instruction asks once, not at every element.
        [[nodiscard]] garbagecollection::BarrierKind barrierKind() const noexcept
        {
            return _store.collectorTraits().barrier;
        }

        // --- Polls ---

        /// Runs @p work over @p count elements of @p elementBytes bytes each in granules of BulkPollBytes
        /// bytes, polling at BulkGranule before each as @p polls says, in @p order
        /// (runtime::forEachGranule()).
        template <typename Work>
        [[nodiscard]] std::expected<void, Trap> inGranules(uint64_t count,
                                                           uint32_t elementBytes,
                                                           runtime::GranuleOrder order,
                                                           GranulePolls polls,
                                                           Work const& work)
        {
            auto const granule = runtime::BulkPollBytes / elementBytes;
            if (polls == GranulePolls::WhenSeveral && count <= granule)
            {
                work(0, count);
                return {};
            }
            auto poll = [this]() noexcept {
                return _store.poll(runtime::PollSite::BulkGranule);
            };
            return runtime::forEachGranule(count, granule, order, poll, work);
        }

        // --- Casts ---

        /// Whether @p reference is of the reference type @p type of the instance (its type indices the
        /// instance's): the store's typing of a value (runtime::checkValues()), which reads a non-null
        /// reference's view and its referent's defined type (D2, D11).
        [[nodiscard]] bool isOfType(Ref const& reference, binary::ValueType const& type) const
        {
            auto const inStore = binary::mapTypeIndex(type, [this](uint32_t index) { return typeOf(index); });
            auto const value = Value { reference };
            return runtime::checkValues(_store, std::span { &value, 1 }, std::span { &inStore, 1 })
                .has_value();
        }

        /// The store holding the heap.
        [[nodiscard]] runtime::Store& store() const noexcept { return _store; }

        /// The instance whose code executes.
        [[nodiscard]] runtime::ModuleInstance const& instance() const noexcept { return _instance; }

      private:
        runtime::Store& _store;
        runtime::ModuleInstance const& _instance;
        std::vector<Value>& _operands;
    };

    // --- Structs ----------------------------------------------------------------------------------------

    /// struct.new: the fields move off the operand stack into a span the allocation roots (D18).
    [[nodiscard]] Flow structNew(Execution& execution, Instruction const& instruction)
    {
        auto const type = execution.typeOf(instruction.a);
        auto fields = execution.take(execution.structType(type).fields.size());
        auto const made = execution.store().allocateStruct(type, fields);
        if (!made)
            return std::unexpected { made.error() };
        execution.push(*made);
        return AggregateFlow::Next;
    }

    /// struct.new_default: every field its type's default.
    [[nodiscard]] Flow structNewDefault(Execution& execution, Instruction const& instruction)
    {
        auto const type = execution.typeOf(instruction.a);
        auto fields = std::vector<Value> {};
        for (auto const& field: execution.structType(type).fields)
            fields.push_back(runtime::defaultValue(binary::unpackedType(field.storage),
                                                   runtime::StoreKinds { &execution.store() }));
        auto const made = execution.store().allocateStruct(type, fields);
        if (!made)
            return std::unexpected { made.error() };
        execution.push(*made);
        return AggregateFlow::Next;
    }

    /// struct.get, struct.get_s and struct.get_u: field b of the struct of type a, a packed one extended as
    /// @p Extend says. A subtype's layout extends its supertype's, so the field lies where the type a says.
    template <Extension Extend>
    [[nodiscard]] Flow structGet(Execution& execution, Instruction const& instruction)
    {
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullStructReference);
        auto const type = execution.typeOf(instruction.a);
        auto const& field = execution.structType(type).fields.at(instruction.b);
        auto const* const object = execution.objectOf(reference);
        execution.push(readStored(object + execution.layoutOf(type).fieldOffsets.at(instruction.b),
                                  garbagecollection::storageKindOf(field.storage),
                                  Extend));
        return AggregateFlow::Next;
    }

    /// struct.set: assigns field b of the struct of type a.
    [[nodiscard]] Flow structSet(Execution& execution, Instruction const& instruction)
    {
        auto const value = execution.pop();
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullStructReference);
        auto const type = execution.typeOf(instruction.a);
        auto const kind =
            garbagecollection::storageKindOf(execution.structType(type).fields.at(instruction.b).storage);
        auto* const object = execution.objectOf(reference);
        auto* const at = object + execution.layoutOf(type).fieldOffsets.at(instruction.b);
        writeStored(at, kind, value);
        if (kind == StorageKind::Ref)
            execution.barrier(reference, object, at);
        return AggregateFlow::Next;
    }

    // --- Arrays -----------------------------------------------------------------------------------------

    /// The storage kind of the elements of the array type @p type.
    [[nodiscard]] StorageKind elementKindOf(Execution const& execution, TypeId type)
    {
        return garbagecollection::storageKindOf(execution.arrayType(type).element.storage);
    }

    /// Allocates an array of @p type and @p length elements, each its default, for the instruction to fill.
    /// @return The array, or the allocation's trap.
    [[nodiscard]] std::expected<Ref, Trap> allocateDefault(Execution& execution, TypeId type, uint32_t length)
    {
        return execution.store().allocateArray(type, length, runtime::ArrayInit {}, {});
    }

    /// array.new: an array of the popped length, each element the value below it, which moves into a span
    /// the allocation roots (D18) and fills the array as it is made. Its granules poll all the same (D5): the
    /// array is no one's until the instruction ends, so where the fill happens is not observable.
    [[nodiscard]] Flow arrayNew(Execution& execution, Instruction const& instruction)
    {
        auto const type = execution.typeOf(instruction.a);
        auto const length = execution.popI32();
        auto pending = execution.take(1);
        auto const made = execution.store().allocateArray(
            type, length, runtime::ArrayInit { .fill = runtime::ArrayFill::Repeat }, pending);
        if (!made)
            return std::unexpected { made.error() };
        auto const polled = execution.inGranules(length,
                                                 bytesOf(elementKindOf(execution, type)),
                                                 runtime::GranuleOrder::Ascending,
                                                 GranulePolls::WhenSeveral,
                                                 [](uint64_t /*first*/, uint64_t /*count*/) {});
        if (!polled)
            return std::unexpected { polled.error() };
        execution.push(*made);
        return AggregateFlow::Next;
    }

    /// array.new_default: an array of the popped length, each element its type's default.
    [[nodiscard]] Flow arrayNewDefault(Execution& execution, Instruction const& instruction)
    {
        auto const type = execution.typeOf(instruction.a);
        auto const length = execution.popI32();
        auto const made = allocateDefault(execution, type, length);
        if (!made)
            return std::unexpected { made.error() };
        // The allocation wrote the defaults; its granules poll all the same (D5).
        auto const polled = execution.inGranules(length,
                                                 bytesOf(elementKindOf(execution, type)),
                                                 runtime::GranuleOrder::Ascending,
                                                 GranulePolls::WhenSeveral,
                                                 [](uint64_t /*first*/, uint64_t /*count*/) {});
        if (!polled)
            return std::unexpected { polled.error() };
        execution.push(*made);
        return AggregateFlow::Next;
    }

    /// array.new_fixed: an array of the b operands, which move into a span the allocation roots (D18).
    [[nodiscard]] Flow arrayNewFixed(Execution& execution, Instruction const& instruction)
    {
        auto pending = execution.take(instruction.b);
        auto const made =
            execution.store().allocateArray(execution.typeOf(instruction.a),
                                            instruction.b,
                                            runtime::ArrayInit { .fill = runtime::ArrayFill::Each },
                                            pending);
        if (!made)
            return std::unexpected { made.error() };
        execution.push(*made);
        return AggregateFlow::Next;
    }

    /// The bytes of the instance's data segment @p index: none once dropped.
    [[nodiscard]] std::span<std::byte const> dataOf(Execution const& execution, uint32_t index)
    {
        return execution.instance().data.at(index).value_or(std::span<std::byte const> {});
    }

    /// The items of the instance's element segment @p index: none once dropped.
    [[nodiscard]] std::span<Ref const> elementsOf(Execution const& execution, uint32_t index)
    {
        auto const& segment = execution.instance().elements.at(index);
        return segment ? std::span<Ref const> { *segment } : std::span<Ref const> {};
    }

    /// Writes @p count elements of the array at @p reference of @p type, from @p destination on, decoded from
    /// the little-endian bytes of @p data from its byte @p source on (array.new_data, array.init_data),
    /// polling in granules. The ranges are checked.
    [[nodiscard]] std::expected<void, Trap> copyData(Execution& execution,
                                                     Ref const& reference,
                                                     TypeId type,
                                                     uint64_t destination,
                                                     std::span<std::byte const> data,
                                                     uint64_t source,
                                                     uint64_t count)
    {
        auto const kind = elementKindOf(execution, type);
        auto const size = bytesOf(kind);
        auto* const elements = execution.elementOf(execution.objectOf(reference), type, destination);
        return execution.inGranules(
            count,
            size,
            runtime::GranuleOrder::Ascending,
            GranulePolls::Always,
            [&](uint64_t first, uint64_t items) {
                // The heap holds an element in host byte order, the segment little-endian: on a little-endian
                // host the granule's bytes are the segment's, copied as they are.
                if constexpr (std::endian::native == std::endian::little)
                    std::memcpy(elements + (first * size),
                                data.subspan(source + (first * size), items * size).data(),
                                static_cast<std::size_t>(items * size));
                // uncovered-begin(big-endian-host)
                else
                    for (auto const index: std::views::iota(first, first + items))
                        writeStored(elements + (index * size),
                                    kind,
                                    fromLittleEndian(data.subspan(source + (index * size), size), kind));
                // uncovered-end(big-endian-host)
            });
    }

    /// Writes @p count elements of the array at @p reference of @p type, from @p destination on, from the
    /// items of the instance's element segment @p segment from @p source on (array.new_elem,
    /// array.init_elem), polling in granules, each store told to the barrier when @p store says. The
    /// segment is read here, after any allocation: a root of the store's, it is where a collection left it.
    [[nodiscard]] std::expected<void, Trap> copyElements(Execution& execution,
                                                         Ref const& reference,
                                                         TypeId type,
                                                         uint64_t destination,
                                                         uint32_t segment,
                                                         uint64_t source,
                                                         uint64_t count,
                                                         ElementStore store)
    {
        auto const items = elementsOf(execution, segment);
        auto* const object = execution.objectOf(reference);
        return execution.inGranules(count,
                                    bytesOf(StorageKind::Ref),
                                    runtime::GranuleOrder::Ascending,
                                    GranulePolls::Always,
                                    [&](uint64_t first, uint64_t granule) {
                                        for (auto const index: std::views::iota(first, first + granule))
                                        {
                                            auto* const at =
                                                execution.elementOf(object, type, destination + index);
                                            writeStored(at, StorageKind::Ref, items[source + index]);
                                            if (store == ElementStore::Assignment)
                                                execution.barrier(reference, object, at);
                                        }
                                    });
    }

    /// array.new_data: an array of the popped length, its elements read from data segment b at the popped
    /// offset; the range must lie within the segment.
    [[nodiscard]] std::expected<Ref, Trap> newDataArrayOf(Execution& execution,
                                                          Instruction const& instruction,
                                                          ArrayNewDataOperands const& operands)
    {
        auto const [offset, length] = operands;
        auto const type = execution.typeOf(instruction.a);
        auto const data = dataOf(execution, instruction.b);
        auto const size = bytesOf(elementKindOf(execution, type));
        if (!runtime::fits(offset, uint64_t { length } * size, data.size()))
            return std::unexpected { Trap { TrapCode::OutOfBoundsMemoryAccess } };
        if constexpr (std::endian::native == std::endian::little)
        {
            // The heap holds an element in host byte order, the segment little-endian: here they are the same
            // bytes, which the allocation copies as it makes the array. Its granules poll all the same (D5):
            // the array is no one's until the instruction ends, so where the copy happens is not observable.
            auto const made = execution.store().allocateArray(
                type,
                length,
                runtime::ArrayInit { .fill = runtime::ArrayFill::Bytes,
                                     .bytes = data.subspan(offset, uint64_t { length } * size) },
                {});
            if (!made)
                return std::unexpected { made.error() };
            if (auto const polled = execution.inGranules(length,
                                                         size,
                                                         runtime::GranuleOrder::Ascending,
                                                         GranulePolls::Always,
                                                         [](uint64_t /*first*/, uint64_t /*count*/) {});
                !polled)
                return std::unexpected { polled.error() };
            return *made;
        }
        else
        {
            auto const made = allocateDefault(execution, type, length);
            if (!made)
                return std::unexpected { made.error() };
            // A granule's poll collects nothing (runtime::Store::poll()): the array stays where it was made.
            if (auto const copied = copyData(execution, *made, type, 0, data, offset, length); !copied)
                return std::unexpected { copied.error() };
            return *made;
        }
    }

    [[nodiscard]] Flow arrayNewData(Execution& execution, Instruction const& instruction)
    {
        auto const length = execution.popI32();
        auto const offset = execution.popI32();
        auto const made = newDataArrayOf(
            execution, instruction, ArrayNewDataOperands { .offset = offset, .length = length });
        if (!made)
            return std::unexpected { made.error() };
        execution.push(*made);
        return AggregateFlow::Next;
    }

    /// array.new_elem: an array of the popped length, its elements element segment b's items from the popped
    /// offset; the range must lie within the segment.
    [[nodiscard]] Flow arrayNewElem(Execution& execution, Instruction const& instruction)
    {
        auto const type = execution.typeOf(instruction.a);
        auto const length = execution.popI32();
        auto const offset = execution.popI32();
        if (!runtime::fits(offset, length, elementsOf(execution, instruction.b).size()))
            return trapWith(TrapCode::OutOfBoundsTableAccess);
        auto const made = allocateDefault(execution, type, length);
        if (!made)
            return std::unexpected { made.error() };
        if (auto const copied = copyElements(
                execution, *made, type, 0, instruction.b, offset, length, ElementStore::Initialization);
            !copied)
            return std::unexpected { copied.error() };
        execution.push(*made);
        return AggregateFlow::Next;
    }

    /// array.get, array.get_s and array.get_u: the popped index's element of the array of type a, a packed
    /// one extended as @p Extend says.
    template <Extension Extend>
    [[nodiscard]] Flow arrayGet(Execution& execution, Instruction const& instruction)
    {
        auto const index = execution.popI32();
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullArrayReference);
        if (index >= execution.lengthOf(reference))
            return trapWith(TrapCode::ArrayOutOfBounds);
        auto const type = execution.typeOf(instruction.a);
        execution.push(readStored(execution.elementOf(execution.objectOf(reference), type, index),
                                  elementKindOf(execution, type),
                                  Extend));
        return AggregateFlow::Next;
    }

    /// array.set: assigns the popped index's element of the array of type a.
    [[nodiscard]] Flow arraySet(Execution& execution, Instruction const& instruction)
    {
        auto const value = execution.pop();
        auto const index = execution.popI32();
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullArrayReference);
        if (index >= execution.lengthOf(reference))
            return trapWith(TrapCode::ArrayOutOfBounds);
        auto const type = execution.typeOf(instruction.a);
        auto const kind = elementKindOf(execution, type);
        auto* const object = execution.objectOf(reference);
        auto* const at = execution.elementOf(object, type, index);
        writeStored(at, kind, value);
        if (kind == StorageKind::Ref)
            execution.barrier(reference, object, at);
        return AggregateFlow::Next;
    }

    /// array.len: the array's element count.
    [[nodiscard]] Flow arrayLen(Execution& execution, Instruction const& /*instruction*/)
    {
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullArrayReference);
        execution.push(I32 { execution.lengthOf(reference) });
        return AggregateFlow::Next;
    }

    /// array.fill: the popped count of elements from the popped offset become the popped value, in granules.
    [[nodiscard]] Flow arrayFill(Execution& execution, Instruction const& instruction)
    {
        auto const count = execution.popI32();
        auto const value = execution.pop();
        auto const offset = execution.popI32();
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullArrayReference);
        if (!runtime::fits(offset, count, execution.lengthOf(reference)))
            return trapWith(TrapCode::ArrayOutOfBounds);
        auto const type = execution.typeOf(instruction.a);
        auto const kind = elementKindOf(execution, type);
        auto* const object = execution.objectOf(reference);
        auto* const elements = execution.elementOf(object, type, offset);
        auto const size = bytesOf(kind);
        auto const barrier =
            kind == StorageKind::Ref ? execution.barrierKind() : garbagecollection::BarrierKind::None;
        auto const filled =
            execution.inGranules(count,
                                 size,
                                 runtime::GranuleOrder::Ascending,
                                 GranulePolls::Always,
                                 [&](uint64_t first, uint64_t items) {
                                     fillStored(elements + (first * size), items, size, kind, value);
                                     if (barrier != garbagecollection::BarrierKind::None)
                                         for (auto const index: std::views::iota(first, first + items))
                                             execution.barrier(reference, object, elements + (index * size));
                                 });
        if (!filled)
            return std::unexpected { filled.error() };
        return AggregateFlow::Next;
    }

    /// array.copy: the popped count of elements of the source array of type b from the popped offset to the
    /// destination array of type a from its popped offset, in granules, downwards when the destination lies
    /// above the source (runtime::copyOrder()), so that a copy within one array overlaps correctly.
    [[nodiscard]] std::expected<void, Trap> copyArrayOf(Execution& execution,
                                                        Instruction const& instruction,
                                                        ArrayCopyOperands const& operands)
    {
        auto const& [destination, destinationOffset, source, sourceOffset, count] = operands;
        if (destination.kind == RefKind::Null || source.kind == RefKind::Null)
            return std::unexpected { Trap { TrapCode::NullArrayReference } };
        auto* const to = execution.objectOf(destination);
        auto const* const from = execution.objectOf(source);
        if (!runtime::fits(
                destinationOffset, count, load<uint32_t>(to + garbagecollection::ArrayLengthOffset))
            || !runtime::fits(
                sourceOffset, count, load<uint32_t>(from + garbagecollection::ArrayLengthOffset)))
            return std::unexpected { Trap { TrapCode::ArrayOutOfBounds } };
        auto const destinationType = execution.typeOf(instruction.a);
        auto const sourceType = execution.typeOf(instruction.b);
        auto const kind = elementKindOf(execution, destinationType);
        auto const order = runtime::copyOrder(sourceOffset, destinationOffset);
        auto* const target = execution.elementOf(to, destinationType, destinationOffset);
        auto const* const origin = from + execution.elementOffset(sourceType, sourceOffset);
        auto const size = bytesOf(kind);
        auto const barrier =
            kind == StorageKind::Ref ? execution.barrierKind() : garbagecollection::BarrierKind::None;
        auto const copied = execution.inGranules(
            count, size, order, GranulePolls::Always, [&](uint64_t first, uint64_t items) {
                // The proposal's rule recurses element by element in the granules' direction; within a
                // granule, which no poll interrupts, memmove's copy of the overlapping range is that
                // recursion's result.
                std::memmove(
                    target + (first * size), origin + (first * size), static_cast<std::size_t>(items * size));
                if (barrier == garbagecollection::BarrierKind::None)
                    return;
                auto const indices = std::views::iota(first, first + items);
                auto const tell = [&](uint64_t index) {
                    execution.barrier(destination, to, target + (index * size));
                };
                if (order == runtime::GranuleOrder::Ascending)
                    std::ranges::for_each(indices, tell);
                else
                    std::ranges::for_each(indices | std::views::reverse, tell);
            });
        return copied;
    }

    [[nodiscard]] Flow arrayCopy(Execution& execution, Instruction const& instruction)
    {
        auto const count = execution.popI32();
        auto const sourceOffset = execution.popI32();
        auto const source = execution.popRef();
        auto const destinationOffset = execution.popI32();
        auto const destination = execution.popRef();
        auto const copied = copyArrayOf(execution,
                                        instruction,
                                        ArrayCopyOperands { .destination = destination,
                                                            .destinationOffset = destinationOffset,
                                                            .source = source,
                                                            .sourceOffset = sourceOffset,
                                                            .count = count });
        if (!copied)
            return std::unexpected { copied.error() };
        return AggregateFlow::Next;
    }

    /// array.init_data: the popped count of elements from the popped offset, decoded from data segment b from
    /// its popped offset; both ranges must fit, the array's checked first.
    [[nodiscard]] Flow arrayInitData(Execution& execution, Instruction const& instruction)
    {
        auto const count = execution.popI32();
        auto const source = execution.popI32();
        auto const destination = execution.popI32();
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullArrayReference);
        if (!runtime::fits(destination, count, execution.lengthOf(reference)))
            return trapWith(TrapCode::ArrayOutOfBounds);
        auto const type = execution.typeOf(instruction.a);
        auto const data = dataOf(execution, instruction.b);
        if (!runtime::fits(source, uint64_t { count } * bytesOf(elementKindOf(execution, type)), data.size()))
            return trapWith(TrapCode::OutOfBoundsMemoryAccess);
        if (auto const copied = copyData(execution, reference, type, destination, data, source, count);
            !copied)
            return std::unexpected { copied.error() };
        return AggregateFlow::Next;
    }

    /// array.init_elem: the popped count of elements from the popped offset, element segment b's items from
    /// its popped offset; both ranges must fit, the array's checked first.
    [[nodiscard]] Flow arrayInitElem(Execution& execution, Instruction const& instruction)
    {
        auto const count = execution.popI32();
        auto const source = execution.popI32();
        auto const destination = execution.popI32();
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullArrayReference);
        if (!runtime::fits(destination, count, execution.lengthOf(reference)))
            return trapWith(TrapCode::ArrayOutOfBounds);
        if (!runtime::fits(source, count, elementsOf(execution, instruction.b).size()))
            return trapWith(TrapCode::OutOfBoundsTableAccess);
        if (auto const copied = copyElements(execution,
                                             reference,
                                             execution.typeOf(instruction.a),
                                             destination,
                                             instruction.b,
                                             source,
                                             count,
                                             ElementStore::Assignment);
            !copied)
            return std::unexpected { copied.error() };
        return AggregateFlow::Next;
    }

    // --- Casts, conversions, i31 and ref.eq ---------------------------------------------------------------

    /// ref.test and ref.test null: whether the popped reference is of the instruction's type.
    [[nodiscard]] Flow refTest(Execution& execution, Instruction const& instruction)
    {
        auto const reference = execution.popRef();
        execution.push(I32 { execution.isOfType(reference, instruction.type) ? 1U : 0U });
        return AggregateFlow::Next;
    }

    /// ref.cast and ref.cast null: the reference on top stays, or the cast fails.
    [[nodiscard]] Flow refCast(Execution& execution, Instruction const& instruction)
    {
        if (!execution.isOfType(execution.peekRef(), instruction.type))
            return trapWith(TrapCode::CastFailure);
        return AggregateFlow::Next;
    }

    /// br_on_cast and br_on_cast_fail, as @p When says: the reference on top stays, and execution branches
    /// to label a when its cast to the target type succeeds, or fails.
    template <CastBranch When>
    [[nodiscard]] Flow branchOnCast(Execution& execution, Instruction const& instruction)
    {
        auto const matches = execution.isOfType(execution.peekRef(), instruction.type);
        if (matches == (When == CastBranch::OnMatch))
            return AggregateFlow::Branch;
        return AggregateFlow::Next;
    }

    /// any.convert_extern (@p View Any) and extern.convert_any (Extern): the reference on top, viewed by the
    /// other hierarchy (runtime::viewedBy()).
    template <binary::AbstractHeapType View>
    [[nodiscard]] Flow convert(Execution& execution, Instruction const& /*instruction*/)
    {
        execution.push(runtime::viewedBy(execution.popRef(), View));
        return AggregateFlow::Next;
    }

    /// ref.i31: the popped i32's low 31 bits, unboxed.
    [[nodiscard]] Flow refI31(Execution& execution, Instruction const& /*instruction*/)
    {
        execution.push(Ref { .kind = RefKind::I31,
                             .heap = { .kind = binary::AbstractHeapType::Any },
                             .address = execution.popI32() & MaxI31Payload });
        return AggregateFlow::Next;
    }

    /// i31.get_s and i31.get_u: the popped i31's payload, extended from 31 bits as @p Extend says.
    template <Extension Extend>
    [[nodiscard]] Flow i31Get(Execution& execution, Instruction const& /*instruction*/)
    {
        auto const reference = execution.popRef();
        if (reference.kind == RefKind::Null)
            return trapWith(TrapCode::NullI31Reference);
        auto const payload = reference.address;
        execution.push(I32 { Extend == Extension::Sign
                                 ? static_cast<uint32_t>(static_cast<int32_t>(payload << 1U) >> 1U)
                                 : payload });
        return AggregateFlow::Next;
    }

    /// ref.eq: whether the two popped references are equal: both null, the same i31, or the same object,
    /// whatever their views (runtime::referencesEqual(), D2).
    [[nodiscard]] Flow refEq(Execution& execution, Instruction const& /*instruction*/)
    {
        auto const right = execution.popRef();
        auto const left = execution.popRef();
        execution.push(I32 { runtime::referencesEqual(left, right) ? 1U : 0U });
        return AggregateFlow::Next;
    }

    /// One GC instruction and its execution.
    struct AggregateRow
    {
        Opcode opcode;                                   ///< The instruction.
        Flow (*execute)(Execution&, Instruction const&); ///< Its execution.
    };

    /// Every GC instruction, one row each.
    constexpr auto AggregateTable = std::to_array<AggregateRow>({
        { .opcode = Opcode::RefEq, .execute = refEq },
        { .opcode = Opcode::StructNew, .execute = structNew },
        { .opcode = Opcode::StructNewDefault, .execute = structNewDefault },
        { .opcode = Opcode::StructGet, .execute = structGet<Extension::Zero> },
        { .opcode = Opcode::StructGetS, .execute = structGet<Extension::Sign> },
        { .opcode = Opcode::StructGetU, .execute = structGet<Extension::Zero> },
        { .opcode = Opcode::StructSet, .execute = structSet },
        { .opcode = Opcode::ArrayNew, .execute = arrayNew },
        { .opcode = Opcode::ArrayNewDefault, .execute = arrayNewDefault },
        { .opcode = Opcode::ArrayNewFixed, .execute = arrayNewFixed },
        { .opcode = Opcode::ArrayNewData, .execute = arrayNewData },
        { .opcode = Opcode::ArrayNewElem, .execute = arrayNewElem },
        { .opcode = Opcode::ArrayGet, .execute = arrayGet<Extension::Zero> },
        { .opcode = Opcode::ArrayGetS, .execute = arrayGet<Extension::Sign> },
        { .opcode = Opcode::ArrayGetU, .execute = arrayGet<Extension::Zero> },
        { .opcode = Opcode::ArraySet, .execute = arraySet },
        { .opcode = Opcode::ArrayLen, .execute = arrayLen },
        { .opcode = Opcode::ArrayFill, .execute = arrayFill },
        { .opcode = Opcode::ArrayCopy, .execute = arrayCopy },
        { .opcode = Opcode::ArrayInitData, .execute = arrayInitData },
        { .opcode = Opcode::ArrayInitElem, .execute = arrayInitElem },
        { .opcode = Opcode::RefTest, .execute = refTest },
        { .opcode = Opcode::RefTestNull, .execute = refTest },
        { .opcode = Opcode::RefCast, .execute = refCast },
        { .opcode = Opcode::RefCastNull, .execute = refCast },
        { .opcode = Opcode::BrOnCast, .execute = branchOnCast<CastBranch::OnMatch> },
        { .opcode = Opcode::BrOnCastFail, .execute = branchOnCast<CastBranch::OnFailure> },
        { .opcode = Opcode::AnyConvertExtern, .execute = convert<binary::AbstractHeapType::Any> },
        { .opcode = Opcode::ExternConvertAny, .execute = convert<binary::AbstractHeapType::Extern> },
        { .opcode = Opcode::RefI31, .execute = refI31 },
        { .opcode = Opcode::I31GetS, .execute = i31Get<Extension::Sign> },
        { .opcode = Opcode::I31GetU, .execute = i31Get<Extension::Zero> },
    });

    /// The row of @p opcode, or null.
    [[nodiscard]] AggregateRow const* rowOf(Opcode opcode) noexcept
    {
        auto const row = std::ranges::find(AggregateTable, opcode, &AggregateRow::opcode);
        return row == AggregateTable.end() ? nullptr : &*row;
    }
} // namespace

bool isAggregate(Opcode opcode) noexcept
{
    return rowOf(opcode) != nullptr;
}

std::expected<AggregateFlow, Trap> executeAggregate(AggregateMachine const& machine,
                                                    Instruction const& instruction)
{
    auto const* const row = rowOf(instruction.opcode);
    Require(row != nullptr);
    auto execution = Execution { machine };
    return row->execute(execution, instruction);
}

std::expected<void, Trap> copyArray(runtime::Store& store,
                                    runtime::ModuleInstance const& instance,
                                    Instruction const& instruction,
                                    ArrayCopyOperands const& operands)
{
    Require(instruction.opcode == binary::Opcode::ArrayCopy);
    // array.copy allocates nothing, so no operand stack, a root source, is needed: an empty one never
    // allocates either.
    auto none = std::vector<Value> {};
    auto execution =
        Execution { AggregateMachine { .store = store, .instance = instance, .operands = none } };
    return copyArrayOf(execution, instruction, operands);
}

std::expected<Ref, Trap> newDataArray(runtime::Store& store,
                                      runtime::ModuleInstance const& instance,
                                      Instruction const& instruction,
                                      ArrayNewDataOperands const& operands)
{
    Require(instruction.opcode == binary::Opcode::ArrayNewData);
    // array.new_data's operands are numbers, so no operand stack, a root source, is needed: its allocation
    // has nothing of the instruction's to keep, and an empty one never allocates.
    auto none = std::vector<Value> {};
    auto execution =
        Execution { AggregateMachine { .store = store, .instance = instance, .operands = none } };
    return newDataArrayOf(execution, instruction, operands);
}

} // namespace isoline::reference
