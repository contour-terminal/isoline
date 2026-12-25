// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/canonical/Layout.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/meta/Check.hpp>

namespace isoline::component::canonical
{

namespace
{
    using binary::CoreValueKind;
    using types::Despecialized;
    using types::ValueKind;

    /// How the canonical ABI lays out a value kind once despecialized (definitions.py's despecialize).
    enum class LayoutRule : uint8_t
    {
        Scalar,      ///< Of LayoutRuleRow::bytes bytes, so aligned, flat one LayoutRuleRow::flat.
        PointerPair, ///< A pointer and a length: string, list, and map as `list<tuple<k, v>>`.
        FixedList,   ///< The element, length times.
        Record,      ///< The fields in turn: record, and tuple as a record.
        Variant,     ///< A discriminant, then the largest case: variant, and enum, option, result as one.
        Flags,       ///< 1, 2 or 4 bytes by label count, flat one i32.
    };

    /// One row of LayoutRuleTable: a value kind and how it is laid out.
    struct LayoutRuleRow
    {
        ValueKind kind;                          ///< The kind; equal to the row's index.
        LayoutRule rule;                         ///< How it is laid out.
        uint8_t bytes = 0;                       ///< For Scalar: its size and alignment.
        CoreValueKind flat = CoreValueKind::I32; ///< For Scalar: its one flat type.
        uint8_t cases = 0; ///< For Variant: its fixed case count, or 0 for one case per label.
        /// For Scalar: its worst-case size and alignment, where it differs from bytes: a borrow's, which is
        /// an i64 representation lowered into the instance that defines a `(rep i64)` resource.
        uint8_t worstBytes = 0;
    };

    /// Every value kind's layout rule (definitions.py's alignment, elem_size and flatten_type at the
    /// pin), one row per ValueKind enumerator, in enumerator order.
    constexpr auto LayoutRuleTable = std::to_array<LayoutRuleRow>({
        { .kind = ValueKind::Bool, .rule = LayoutRule::Scalar, .bytes = 1 },
        { .kind = ValueKind::S8, .rule = LayoutRule::Scalar, .bytes = 1 },
        { .kind = ValueKind::U8, .rule = LayoutRule::Scalar, .bytes = 1 },
        { .kind = ValueKind::S16, .rule = LayoutRule::Scalar, .bytes = 2 },
        { .kind = ValueKind::U16, .rule = LayoutRule::Scalar, .bytes = 2 },
        { .kind = ValueKind::S32, .rule = LayoutRule::Scalar, .bytes = 4 },
        { .kind = ValueKind::U32, .rule = LayoutRule::Scalar, .bytes = 4 },
        { .kind = ValueKind::S64, .rule = LayoutRule::Scalar, .bytes = 8, .flat = CoreValueKind::I64 },
        { .kind = ValueKind::U64, .rule = LayoutRule::Scalar, .bytes = 8, .flat = CoreValueKind::I64 },
        { .kind = ValueKind::F32, .rule = LayoutRule::Scalar, .bytes = 4, .flat = CoreValueKind::F32 },
        { .kind = ValueKind::F64, .rule = LayoutRule::Scalar, .bytes = 8, .flat = CoreValueKind::F64 },
        { .kind = ValueKind::Char, .rule = LayoutRule::Scalar, .bytes = 4 },
        { .kind = ValueKind::String, .rule = LayoutRule::PointerPair },
        { .kind = ValueKind::ErrorContext, .rule = LayoutRule::Scalar, .bytes = 4 },
        { .kind = ValueKind::List, .rule = LayoutRule::PointerPair },
        { .kind = ValueKind::FixedList, .rule = LayoutRule::FixedList },
        { .kind = ValueKind::Record, .rule = LayoutRule::Record },
        { .kind = ValueKind::Tuple, .rule = LayoutRule::Record },
        { .kind = ValueKind::Variant, .rule = LayoutRule::Variant },
        { .kind = ValueKind::Enum, .rule = LayoutRule::Variant },
        { .kind = ValueKind::Option, .rule = LayoutRule::Variant, .cases = 2 },
        { .kind = ValueKind::Result, .rule = LayoutRule::Variant, .cases = 2 },
        { .kind = ValueKind::Flags, .rule = LayoutRule::Flags },
        { .kind = ValueKind::Map, .rule = LayoutRule::PointerPair },
        { .kind = ValueKind::Own, .rule = LayoutRule::Scalar, .bytes = 4 },
        { .kind = ValueKind::Borrow, .rule = LayoutRule::Scalar, .bytes = 4, .worstBytes = 8 },
        { .kind = ValueKind::Stream, .rule = LayoutRule::Scalar, .bytes = 4 },
        { .kind = ValueKind::Future, .rule = LayoutRule::Scalar, .bytes = 4 },
    });

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: LayoutRuleTable)
            {
                if (static_cast<std::size_t>(row.kind) != index)
                    return false;
                // A specialized kind takes the rule of what it despecializes to.
                auto const despecialized = types::valueKindRow(row.kind).despecialized;
                if (despecialized == Despecialized::Record && row.rule != LayoutRule::Record)
                    return false;
                if (despecialized == Despecialized::Variant && row.rule != LayoutRule::Variant)
                    return false;
                ++index;
            }
            return index == types::ValueKindCount;
        }(),
        "LayoutRuleTable must hold one row per ValueKind, in its order, despecialized as the arena says");

    /// The pointer types a layout is computed for, both at once (P12 D16): each footprint below is
    /// indexed by one, as PointerTypeTable is.
    constexpr auto PointerTypes = std::to_array<PointerType>({ PointerType::I32, PointerType::I64 });

    static_assert(PointerTypes.size() == PointerTypeTable.size());

    /// A size and an alignment at one pointer width, wide enough that no sum of them wraps: every
    /// child is below MaxValueByteSize, a type has fewer than 2^32 children, so a sum stays below
    /// 2^60, and a fixed list's product of a 32-bit length and a child's size too.
    struct Footprint
    {
        uint64_t size = 0;
        uint64_t alignment = 1;
    };

    /// The footprints of one type: one per pointer type, by its index, then the worst case (WorstCase).
    using Footprints = std::array<Footprint, PointerTypes.size() + 1>;

    /// The index of the 64-bit pointer type's footprint.
    constexpr auto Wide = static_cast<std::size_t>(PointerType::I64);

    /// The index of the worst-case footprint: 64-bit pointers, and every borrow an i64 representation,
    /// which Binary.md holds every defvaltype's size to (below MaxValueByteSize), as wasm-tools 1.264 does.
    constexpr auto WorstCase = PointerTypes.size();

    /// definitions.py's align_to, for a power-of-two @p alignment.
    [[nodiscard]] constexpr uint64_t alignTo(uint64_t offset, uint64_t alignment) noexcept
    {
        return (offset + alignment - 1) / alignment * alignment;
    }

    /// The footprints a laid-out child has.
    [[nodiscard]] Footprints footprintsOf(Layout const& layout) noexcept
    {
        auto footprints = Footprints {};
        for (auto const width: std::views::iota(std::size_t { 0 }, PointerTypes.size()))
            footprints[width] = Footprint { .size = elementSize(layout, PointerTypes[width]),
                                            .alignment = elementAlignment(layout, PointerTypes[width]) };
        footprints[WorstCase] = Footprint { .size = layout.sizeWorst, .alignment = layout.alignmentWorst };
        return footprints;
    }

    /// The bytes of a variant's discriminant (definitions.py's discriminant_type): u8 up to 256 cases,
    /// u16 up to 65'536, else u32.
    [[nodiscard]] constexpr uint8_t discriminantBytesFor(std::size_t cases) noexcept
    {
        if (cases <= std::size_t { 1 } << 8U)
            return 1;
        if (cases <= std::size_t { 1 } << 16U)
            return 2;
        return 4;
    }

    /// The bytes of a flags type (definitions.py's elem_size_flags), whose label count is in range.
    [[nodiscard]] constexpr uint8_t flagsBytesFor(std::size_t labels) noexcept
    {
        if (labels <= 8)
            return 1;
        if (labels <= 16)
            return 2;
        return 4;
    }

    /// definitions.py's join: the one flat type two cases share at a position.
    [[nodiscard]] constexpr CoreValueKind joined(CoreValueKind first, CoreValueKind second) noexcept
    {
        if (first == second)
            return first;
        auto const isWord = [](CoreValueKind kind) {
            return kind == CoreValueKind::I32 || kind == CoreValueKind::F32;
        };
        return isWord(first) && isWord(second) ? CoreValueKind::I32 : CoreValueKind::I64;
    }

    /// The most flat entries a layout keeps: one past what fits, so that Overflows is known.
    constexpr auto MaxFlatKept = std::size_t { MaxFlatParams } + 1;

    /// Lays out one type from its children's layouts, counting its work.
    class LayoutBuilder
    {
      public:
        LayoutBuilder(types::TypeId id, std::span<Layout const> children, uint64_t& steps) noexcept:
            _id { id }, _done { children }, _steps { steps }
        {
            ++_steps;
        }

        [[nodiscard]] std::expected<Layout, LayoutError> build(types::DefinedType const& type) &&
        {
            auto const& row = LayoutRuleTable[static_cast<std::size_t>(type.kind)];
            switch (row.rule)
            {
                case LayoutRule::Scalar: return scalar(row.bytes, row.flat, row.worstBytes);
                case LayoutRule::PointerPair: return pointerPair();
                case LayoutRule::Flags: return flags(type.labels.size());
                case LayoutRule::Record: return record(type.children);
                case LayoutRule::Variant:
                    return variant(row.cases != 0 ? row.cases : type.labels.size(), type.children);
                case LayoutRule::FixedList: return fixedList(type.children, type.length);
            }
            Require(false);
            return std::move(_layout); // uncovered(exhaustive-switch)
        }

      private:
        [[nodiscard]] Layout const& child(std::optional<types::TypeId> const& id)
        {
            // The arena interns a type after its children, so each is laid out already.
            Require(id.has_value() && id->value < _id.value && id->value < _done.size());
            ++_steps;
            auto const& layout = _done[id->value];
            if (layout.pointers == PointerContent::Held)
                holdPointers();
            return layout;
        }

        /// Marks the type as holding a pointer. Its 64-bit flattening is built from here on, starting as a
        /// copy of the 32-bit one, which it equals up to the first pointer: a type without one does the
        /// flat work of one pointer type only.
        void holdPointers()
        {
            if (_layout.pointers == PointerContent::Held)
                return;
            _layout.pointers = PointerContent::Held;
            _steps += _layout.flat.size();
            _layout.flat64 = _layout.flat;
        }

        /// Whether the type's flat list of @p pointer is built: the 32-bit one always, the 64-bit one once
        /// a pointer is inside (holdPointers()).
        [[nodiscard]] bool isBuilt(PointerType pointer) const noexcept
        {
            return pointer == PointerType::I32 || _layout.pointers == PointerContent::Held;
        }

        /// The type's flat list of @p pointer, while it is built (isBuilt()); finish() drops the 64-bit
        /// one when no pointer is inside.
        [[nodiscard]] std::vector<CoreValueKind>& flatOf(PointerType pointer) noexcept
        {
            return pointer == PointerType::I64 ? _layout.flat64 : _layout.flat;
        }

        /// Appends @p flat to the type's flat list of @p pointer, which stops after MaxFlatKept entries:
        /// the one place a flattening is truncated.
        void appendFlat(PointerType pointer, std::span<CoreValueKind const> flat)
        {
            if (!isBuilt(pointer))
                return;
            auto& out = flatOf(pointer);
            for (auto const kind: flat.first(std::min(flat.size(), MaxFlatKept - out.size())))
            {
                ++_steps;
                out.push_back(kind);
            }
        }

        /// Appends a child's flattening to the type's, for each pointer type.
        void appendFlat(Layout const& child)
        {
            for (auto const pointer: PointerTypes)
                appendFlat(pointer, flattening(child, pointer));
        }

        /// Appends one flat type, the same for each pointer type.
        void pushFlat(CoreValueKind kind)
        {
            for (auto const pointer: PointerTypes)
                appendFlat(pointer, std::span { &kind, 1 });
        }

        [[nodiscard]] std::expected<Layout, LayoutError> finish(Footprints const& footprints)
        {
            auto const& [narrow, wide, worst] = footprints;
            if (worst.size >= MaxValueByteSize)
                return std::unexpected { LayoutError {
                    .code = LayoutErrorCode::ExceedsMaximumByteSize, .type = _id, .value = worst.size } };
            // Every narrow size is at most its wide one, and that at most the worst case: pointers, borrows
            // and their alignments only shrink.
            _layout.size = static_cast<uint32_t>(narrow.size);
            _layout.alignment = static_cast<uint32_t>(narrow.alignment);
            _layout.size64 = static_cast<uint32_t>(wide.size);
            _layout.alignment64 = static_cast<uint32_t>(wide.alignment);
            _layout.sizeWorst = static_cast<uint32_t>(worst.size);
            _layout.alignmentWorst = static_cast<uint32_t>(worst.alignment);
            _layout.flatShape = _layout.flat.size() > MaxFlatParams ? FlatShape::Overflows : FlatShape::Fits;
            _layout.flatShape64 =
                _layout.flat64.size() > MaxFlatParams ? FlatShape::Overflows : FlatShape::Fits;
            if (_layout.pointers != PointerContent::Held)
            {
                // Without a pointer both layouts are one: the accessors read the 32-bit members.
                _layout.flat64.clear();
                _layout.flat64.shrink_to_fit();
                _layout.fieldOffsets64.clear();
                _layout.fieldOffsets64.shrink_to_fit();
            }
            return std::move(_layout);
        }

        [[nodiscard]] static Footprints uniform(uint64_t bytes) noexcept
        {
            auto footprints = Footprints {};
            footprints.fill(Footprint { .size = bytes, .alignment = bytes });
            return footprints;
        }

        [[nodiscard]] std::expected<Layout, LayoutError> scalar(uint8_t bytes,
                                                                CoreValueKind flat,
                                                                uint8_t worstBytes)
        {
            pushFlat(flat);
            auto footprints = uniform(bytes);
            if (worstBytes != 0)
                footprints[WorstCase] = Footprint { .size = worstBytes, .alignment = worstBytes };
            return finish(footprints);
        }

        [[nodiscard]] std::expected<Layout, LayoutError> pointerPair()
        {
            // definitions.py's flatten_type and elem_size of a string or a list: a pointer and a length,
            // each of the memory's pointer type.
            holdPointers();
            auto footprints = Footprints {};
            for (auto const width: std::views::iota(std::size_t { 0 }, PointerTypes.size()))
            {
                auto const& row = pointerTypeRow(PointerTypes[width]);
                auto const pair = std::array { row.flat, row.flat };
                appendFlat(PointerTypes[width], pair);
                footprints[width] = Footprint { .size = uint64_t { 2 } * row.bytes, .alignment = row.bytes };
            }
            footprints[WorstCase] = footprints[Wide];
            return finish(footprints);
        }

        [[nodiscard]] std::expected<Layout, LayoutError> flags(std::size_t labels)
        {
            if (labels == 0 || labels > MaxFlagLabels)
                return std::unexpected { LayoutError {
                    .code = LayoutErrorCode::FlagsLabelCount, .type = _id, .value = labels } };
            pushFlat(CoreValueKind::I32);
            return finish(uniform(flagsBytesFor(labels)));
        }

        [[nodiscard]] std::expected<Layout, LayoutError> record(
            std::vector<std::optional<types::TypeId>> const& fields)
        {
            // definitions.py's elem_size_record and alignment_record, and flatten_record.
            auto footprints = Footprints {};
            _layout.fieldOffsets.reserve(fields.size());
            _layout.fieldOffsets64.reserve(fields.size());
            for (auto const& field: fields)
            {
                auto const& layout = child(field);
                auto const childFootprints = footprintsOf(layout);
                for (auto const width: std::views::iota(std::size_t { 0 }, footprints.size()))
                {
                    auto& footprint = footprints[width];
                    footprint.size = alignTo(footprint.size, childFootprints[width].alignment)
                                     + childFootprints[width].size;
                    footprint.alignment = std::max(footprint.alignment, childFootprints[width].alignment);
                }
                // Refused as soon as it is too large, so that an offset always fits 32 bits.
                if (footprints[WorstCase].size >= MaxValueByteSize)
                    return finish(footprints);
                _layout.fieldOffsets.push_back(
                    static_cast<uint32_t>(footprints.front().size - childFootprints.front().size));
                _layout.fieldOffsets64.push_back(
                    static_cast<uint32_t>(footprints[Wide].size - childFootprints[Wide].size));
                appendFlat(layout);
            }
            for (auto& footprint: footprints)
                footprint.size = alignTo(footprint.size, footprint.alignment);
            return finish(footprints);
        }

        [[nodiscard]] std::expected<Layout, LayoutError> variant(
            std::size_t cases, std::vector<std::optional<types::TypeId>> const& payloads)
        {
            // definitions.py's elem_size_variant, alignment_variant and flatten_variant: the payloads
            // of a variant's cases, an option's `some` and a result's `ok` and `error`; an enum has
            // none. Only the first MaxFlatParams joined positions are kept after the discriminant.
            _layout.discriminantBytes = discriminantBytesFor(cases);
            pushFlat(CoreValueKind::I32);
            auto payloadFootprints = Footprints {};
            for (auto const& payload: payloads)
            {
                if (!payload)
                    continue;
                auto const& layout = child(payload);
                auto const caseFootprints = footprintsOf(layout);
                for (auto const width: std::views::iota(std::size_t { 0 }, payloadFootprints.size()))
                {
                    auto& footprint = payloadFootprints[width];
                    footprint.size = std::max(footprint.size, caseFootprints[width].size);
                    footprint.alignment = std::max(footprint.alignment, caseFootprints[width].alignment);
                }
                // Joined per pointer type: a pointer of i64 joins an i32 case to i64, one of i32 does not.
                for (auto const pointer: PointerTypes)
                {
                    if (!isBuilt(pointer))
                        continue;
                    auto& out = flatOf(pointer);
                    auto const caseFlat = flattening(layout, pointer);
                    auto const shared = std::min(caseFlat.size(), out.size() - 1);
                    for (auto const position: std::views::iota(std::size_t { 0 }, shared))
                    {
                        ++_steps;
                        out[1 + position] = joined(out[1 + position], caseFlat[position]);
                    }
                    appendFlat(pointer, caseFlat.subspan(shared));
                }
            }
            auto footprints = Footprints {};
            for (auto const width: std::views::iota(std::size_t { 0 }, footprints.size()))
            {
                auto& footprint = footprints[width];
                auto const& payloadFootprint = payloadFootprints[width];
                footprint.alignment =
                    std::max(uint64_t { _layout.discriminantBytes }, payloadFootprint.alignment);
                auto const offset = alignTo(_layout.discriminantBytes, payloadFootprint.alignment);
                footprint.size = alignTo(offset + payloadFootprint.size, footprint.alignment);
            }
            _layout.payloadOffset = static_cast<uint32_t>(
                alignTo(_layout.discriminantBytes, payloadFootprints.front().alignment));
            _layout.payloadOffset64 =
                static_cast<uint32_t>(alignTo(_layout.discriminantBytes, payloadFootprints[Wide].alignment));
            return finish(footprints);
        }

        [[nodiscard]] std::expected<Layout, LayoutError> fixedList(
            std::vector<std::optional<types::TypeId>> const& element, uint32_t length)
        {
            // definitions.py's elem_size_list and alignment_list with a length, and flatten_list: the
            // element's flat types, length times, until MaxFlatKept.
            Require(element.size() == 1);
            auto const& layout = child(element.front());
            auto footprints = footprintsOf(layout);
            for (auto& footprint: footprints)
                footprint.size *= length;
            if (!layout.flat.empty())
            {
                // Both flat lists grow by the same count per copy: they fill up together.
                for ([[maybe_unused]] auto const copy: std::views::iota(uint32_t { 0 }, length))
                {
                    if (_layout.flat.size() == MaxFlatKept)
                        break;
                    appendFlat(layout);
                }
            }
            return finish(footprints);
        }

        types::TypeId _id;
        std::span<Layout const> _done;
        uint64_t& _steps;
        Layout _layout {};
    };
} // namespace

std::expected<void, LayoutError> LayoutTable::extend(types::TypeArena const& arena)
{
    Require(arena.id() == _arena && _wideBorrows.empty());
    for (auto const index: std::views::iota(_layouts.size(), arena.valueTypeCount()))
    {
        auto const id = types::TypeId { static_cast<uint32_t>(index) };
        auto layout = LayoutBuilder { id, _layouts, _steps }.build(arena[id]);
        if (!layout)
            return std::unexpected { layout.error() };
        _layouts.push_back(std::move(*layout));
    }
    // A view's work is the table's too: steps() counts every layout made.
    for (auto const& view: _views)
    {
        auto const before = view->_steps;
        auto extended = view->extendView(arena, _layouts);
        _steps += view->_steps - before;
        if (!extended)
            return extended;
    }
    return {};
}

std::expected<uint32_t, LayoutError> LayoutTable::addWideBorrows(types::TypeArena const& arena,
                                                                 std::vector<types::ResourceTypeId> resources)
{
    Require(arena.id() == _arena && _wideBorrows.empty() && !resources.empty());
    std::ranges::sort(resources);
    auto const [first, last] = std::ranges::unique(resources);
    resources.erase(first, last);
    auto const found = std::ranges::find(
        _views,
        resources,
        [](std::unique_ptr<LayoutTable> const& view) -> std::vector<types::ResourceTypeId> const& {
            return view->_wideBorrows;
        });
    if (found != _views.end())
        return static_cast<uint32_t>(found - _views.begin()) + 1;
    auto view = std::unique_ptr<LayoutTable> { new LayoutTable { _arena, std::move(resources) } };
    if (auto extended = view->extendView(arena, _layouts); !extended)
        return std::unexpected { extended.error() };
    _steps += view->_steps;
    _views.push_back(std::move(view));
    return static_cast<uint32_t>(_views.size());
}

LayoutTable const& LayoutTable::view(uint32_t index) const noexcept
{
    ISOLINE_PRECONDITION(index <= _views.size());
    return index == 0 ? *this : *_views[index - 1];
}

std::expected<void, LayoutError> LayoutTable::extendView(types::TypeArena const& arena,
                                                         std::span<Layout const> base)
{
    // A borrow of one of the view's resources is its representation, an i64 (definitions.py's
    // elem_size_borrow, alignment_borrow and flatten_borrow with pass_rep_not_handle); a type is laid out
    // anew when a child of it is, and shares the base table's layout otherwise.
    for (auto const index: std::views::iota(_layouts.size(), base.size()))
    {
        auto const id = types::TypeId { static_cast<uint32_t>(index) };
        auto const& type = arena[id];
        auto const isWideBorrow =
            type.kind == types::ValueKind::Borrow && std::ranges::binary_search(_wideBorrows, *type.resource);
        auto const holdsOne = std::ranges::any_of(type.children, [&](auto const& child) {
            return child.has_value() && _widened[child->value] != 0;
        });
        ++_steps;
        if (isWideBorrow)
            _layouts.push_back(Layout { .size = 8,
                                        .alignment = 8,
                                        .flat = { CoreValueKind::I64 },
                                        .size64 = 8,
                                        .alignment64 = 8,
                                        .sizeWorst = 8,
                                        .alignmentWorst = 8 });
        else if (holdsOne)
        {
            auto layout = LayoutBuilder { id, _layouts, _steps }.build(type);
            if (!layout)
                return std::unexpected { layout.error() };
            _layouts.push_back(std::move(*layout));
        }
        else
            _layouts.push_back(base[index]);
        _widened.push_back(isWideBorrow || holdsOne ? 1 : 0);
    }
    return {};
}

Layout const& LayoutTable::operator[](types::TypeId id) const noexcept
{
    ISOLINE_PRECONDITION(id.value < _layouts.size());
    return _layouts[id.value];
}

std::expected<LayoutTable, LayoutError> computeLayouts(types::TypeArena const& arena)
{
    auto table = LayoutTable { arena.id() };
    return table.extend(arena).transform([&] { return std::move(table); });
}

FlatShape flatParamsShape(LayoutTable const& layouts,
                          types::FunctionTypeInfo const& function,
                          PointerType pointer,
                          uint32_t maxFlat)
{
    Require(maxFlat <= MaxFlatParams);
    auto count = std::size_t { 0 };
    for (auto const& [label, param]: function.params)
    {
        count += flattening(layouts[param], pointer).size();
        if (count > maxFlat)
            return FlatShape::Overflows;
    }
    return FlatShape::Fits;
}

CoreSignature flattenFunction(LayoutTable const& layouts,
                              types::FunctionTypeInfo const& function,
                              FlattenOptions const& options,
                              FlattenContext context)
{
    // definitions.py's flatten_functype (1749-1778): a spilled tuple's pointer is of the memory's type.
    auto const isAsync = options.async == AsyncOption::Async;
    auto const isLower = context == FlattenContext::Lower;
    auto const pointer = pointerTypeRow(options.pointer).flat;
    auto const maxFlatParams = isAsync && isLower ? MaxFlatAsyncParams : MaxFlatParams;
    auto signature = CoreSignature {};
    if (flatParamsShape(layouts, function, options.pointer, maxFlatParams) == FlatShape::Overflows)
        signature.params = { pointer };
    else
    {
        for (auto const& [label, param]: function.params)
        {
            auto const flat = flattening(layouts[param], options.pointer);
            signature.params.insert(signature.params.end(), flat.begin(), flat.end());
        }
    }
    if (isAsync)
    {
        // An async lift returns its result by `task.return`; a lower writes it through an out pointer.
        if (!isLower)
        {
            if (options.callback == CallbackOption::Present)
                signature.results = { binary::CoreValueKind::I32 };
            return signature;
        }
        if (function.result)
            signature.params.push_back(pointer);
        signature.results = { binary::CoreValueKind::I32 };
        return signature;
    }
    if (!function.result)
        return signature;
    auto const flat = flattening(layouts[*function.result], options.pointer);
    if (flat.size() <= MaxFlatResults)
        signature.results.assign(flat.begin(), flat.end());
    else if (!isLower)
        signature.results = { pointer };
    else
        signature.params.push_back(pointer);
    return signature;
}

} // namespace isoline::component::canonical
