// SPDX-License-Identifier: Apache-2.0
#include "ObservedReference.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <ranges>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/runtime/StoredValues.hpp>

namespace isoline::differential
{

namespace
{
    /// FNV-1a over 64-bit words.
    class Digest
    {
      public:
        void add(uint64_t word) noexcept
        {
            for (auto const shift: std::views::iota(0U, 8U))
            {
                _state ^= (word >> (shift * 8U)) & 0xFFU;
                _state *= Prime;
            }
        }
        [[nodiscard]] uint64_t value() const noexcept { return _state; }

      private:
        static constexpr auto Prime = uint64_t { 0x100000001B3 };
        uint64_t _state = 0xCBF29CE484222325;
    };

    /// Renders types breadth first, each TypeId by the order it was first reached in.
    class TypeRenderer
    {
      public:
        explicit TypeRenderer(runtime::Store const& store): _store { store } {}

        [[nodiscard]] uint64_t render(runtime::TypeId root)
        {
            [[maybe_unused]] auto const first = indexOf(root);
            while (!_pending.empty())
            {
                auto const type = _pending.front();
                _pending.pop_front();
                renderSubType(_store.subType(type));
            }
            return _digest.value();
        }

      private:
        [[nodiscard]] uint64_t indexOf(runtime::TypeId type)
        {
            auto const [at, added] = _indices.try_emplace(type, _indices.size());
            if (added)
                _pending.push_back(type);
            return at->second;
        }

        void renderValueType(binary::ValueType const& type)
        {
            _digest.add(std::to_underlying(type.kind));
            if (type.kind != binary::ValueKind::Ref)
                return;
            _digest.add(std::to_underlying(type.nullable));
            _digest.add(std::to_underlying(type.heap.kind));
            if (type.heap.kind == binary::AbstractHeapType::Concrete)
                _digest.add(indexOf(type.heap.typeIndex));
        }

        void renderField(binary::FieldType const& field)
        {
            _digest.add(std::to_underlying(field.mutability));
            _digest.add(std::to_underlying(field.storage.packed));
            if (field.storage.packed == binary::PackedType::None)
                renderValueType(field.storage.value);
        }

        void renderSubType(binary::SubType const& type)
        {
            _digest.add(std::to_underlying(type.finality));
            _digest.add(type.supertype ? 1 + indexOf(*type.supertype) : 0);
            _digest.add(type.composite.index());
            std::visit(
                [this]<typename T>(T const& composite) {
                    if constexpr (std::is_same_v<T, binary::FuncType>)
                    {
                        _digest.add(composite.params.size());
                        for (auto const& param: composite.params)
                            renderValueType(param);
                        _digest.add(composite.results.size());
                        for (auto const& result: composite.results)
                            renderValueType(result);
                    }
                    else if constexpr (std::is_same_v<T, binary::StructType>)
                    {
                        _digest.add(composite.fields.size());
                        for (auto const& field: composite.fields)
                            renderField(field);
                    }
                    else
                        renderField(composite.element);
                },
                type.composite);
        }

        runtime::Store const& _store;
        std::unordered_map<runtime::TypeId, uint64_t> _indices;
        std::deque<runtime::TypeId> _pending;
        Digest _digest;
    };

    /// Whether a reference kind names an object of the GC heap.
    [[nodiscard]] bool isObject(runtime::RefKind kind) noexcept
    {
        return kind == runtime::RefKind::Struct || kind == runtime::RefKind::Array;
    }

    /// Walks an object graph breadth first, within the bounds.
    class GraphWalker
    {
      public:
        explicit GraphWalker(runtime::Store& store): _store { store } {}

        [[nodiscard]] std::pair<uint64_t, ReferenceWalk> walk(garbagecollection::HeapOffset root)
        {
            [[maybe_unused]] auto const first = discover(root);
            while (!_pending.empty())
            {
                auto const object = _pending.front();
                _pending.pop_front();
                if (!hashObject(object))
                    break;
            }
            return { _digest.value(), _walk };
        }

      private:
        /// The discovery index of @p object, queueing it when it is new: none past MaxObservedObjects.
        [[nodiscard]] std::optional<uint64_t> discover(garbagecollection::HeapOffset object)
        {
            if (auto const found = _indices.find(object); found != _indices.end())
                return found->second;
            if (_indices.size() >= MaxObservedObjects)
            {
                _walk = ReferenceWalk::Truncated;
                return std::nullopt;
            }
            auto const index = static_cast<uint64_t>(_indices.size());
            _indices.emplace(object, index);
            _pending.push_back(object);
            return index;
        }

        [[nodiscard]] uint64_t typeDigestOf(runtime::TypeId type)
        {
            auto const [at, added] = _types.try_emplace(type, 0);
            if (added)
                at->second = canonicalTypeDigest(_store, type);
            return at->second;
        }

        /// Hashes the field at @p at stored as @p kind; false once the field bytes run out.
        [[nodiscard]] bool hashField(std::byte const* at, garbagecollection::StorageKind kind)
        {
            auto const value = runtime::readStored(at, kind, binary::Extension::Zero);
            if (auto const* reference = std::get_if<runtime::Ref>(&value))
            {
                _digest.add(std::to_underlying(reference->kind));
                if (isObject(reference->kind))
                {
                    auto const index = discover(reference->address);
                    _digest.add(index ? 1 + *index : 0);
                }
                else if (reference->kind == runtime::RefKind::Null)
                    _digest.add(std::to_underlying(reference->heap.kind));
                else
                    _digest.add(reference->address);
                return true;
            }
            _fieldBytes += garbagecollection::StorageTypeTable[std::to_underlying(kind)].bytes;
            if (_fieldBytes > MaxObservedFieldBytes)
            {
                _walk = ReferenceWalk::Truncated;
                return false;
            }
            std::visit(
                [this]<typename T>(T const& scalar) {
                    if constexpr (std::is_same_v<T, runtime::V128>)
                    {
                        _digest.add(scalar.lanes[0]);
                        _digest.add(scalar.lanes[1]);
                    }
                    else if constexpr (!std::is_same_v<T, runtime::Ref>)
                        _digest.add(scalar.bits);
                },
                value);
            return true;
        }

        /// Hashes @p object; false once a bound cut the walk.
        [[nodiscard]] bool hashObject(garbagecollection::HeapOffset object)
        {
            auto const type = _store.objectTypeAt(object);
            if (!type)
            {
                _digest.add(0);
                return true;
            }
            _digest.add(typeDigestOf(*type));
            auto const* const bytes = _store.objectAt(object);
            auto const& layout = _store.objectLayouts().layoutOf(*type);
            auto const& composite = _store.subType(*type).composite;
            if (auto const* structType = std::get_if<binary::StructType>(&composite))
            {
                for (auto const field: std::views::iota(std::size_t { 0 }, structType->fields.size()))
                {
                    if (!hashField(bytes + layout.fieldOffsets[field],
                                   garbagecollection::storageKindOf(structType->fields[field].storage)))
                        return false;
                }
                return true;
            }
            auto length = uint32_t { 0 };
            std::memcpy(&length, bytes + garbagecollection::ArrayLengthOffset, sizeof(length));
            _digest.add(length);
            for (auto const element: std::views::iota(uint32_t { 0 }, length))
            {
                if (!hashField(bytes + layout.fixedBytes + (uint64_t { element } * layout.elementBytes),
                               layout.elementKind))
                    return false;
            }
            return true;
        }

        runtime::Store& _store;
        std::unordered_map<garbagecollection::HeapOffset, uint64_t> _indices;
        std::unordered_map<runtime::TypeId, uint64_t> _types;
        std::deque<garbagecollection::HeapOffset> _pending;
        uint64_t _fieldBytes = 0;
        ReferenceWalk _walk = ReferenceWalk::Complete;
        Digest _digest;
    };
} // namespace

uint64_t canonicalTypeDigest(runtime::Store const& store, runtime::TypeId type)
{
    return TypeRenderer { store }.render(type);
}

ObservedReference observeReference(runtime::Store& store, runtime::Ref const& reference)
{
    auto observed = ObservedReference { .kind = reference.kind, .view = reference.heap.kind };
    if (reference.kind == runtime::RefKind::I31)
        observed.payload = reference.address;
    if (!isObject(reference.kind))
        return observed;
    if (auto const type = store.objectTypeAt(reference.address))
        observed.type = canonicalTypeDigest(store, *type);
    auto const [graph, walk] = GraphWalker { store }.walk(reference.address);
    observed.graph = graph;
    observed.walk = walk;
    return observed;
}

} // namespace isoline::differential
