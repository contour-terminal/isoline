// SPDX-License-Identifier: Apache-2.0
#include "GarbageCollectionProgram.hpp"

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace isoline::fuzz
{

namespace
{
    using Bytes = std::vector<uint8_t>;

    /// What a field or an array element stores: one row of FieldKindRows each.
    enum class FieldKind : uint8_t
    {
        I8,
        I16,
        I32,
        I64,
        F32,
        F64,
        Any,   ///< anyref.
        Eq,    ///< eqref.
        I31,   ///< i31ref.
        Group, ///< (ref null $t) of a type of the group.
    };

    /// The last FieldKind enumerator.
    constexpr auto LastFieldKind = FieldKind::Group;

    /// Whether a field kind is a packed type, which struct.get_s and struct.get_u read.
    enum class Packing : uint8_t
    {
        Unpacked,
        Packed,
    };

    /// One field kind: its storage type's code (Group's is the nullable reference prefix, its type index
    /// following), whether it is packed, and the instructions that turn a value read of it into an i32 to
    /// fold.
    struct FieldKindRow
    {
        FieldKind kind;
        uint8_t code;
        Packing packing;
        std::span<uint8_t const> toFold;
    };

    constexpr auto NoFold = std::array<uint8_t, 0> {};
    constexpr auto WrapI64 = std::to_array<uint8_t>({ 0xA7 });           // i32.wrap_i64
    constexpr auto TruncateF32 = std::to_array<uint8_t>({ 0xFC, 0x00 }); // i32.trunc_sat_f32_s
    constexpr auto TruncateF64 = std::to_array<uint8_t>({ 0xFC, 0x02 }); // i32.trunc_sat_f64_s
    constexpr auto IsNull = std::to_array<uint8_t>({ 0xD1 });            // ref.is_null

    /// Every field kind, at its enumerator's index.
    constexpr auto FieldKindRows = std::to_array<FieldKindRow>({
        { .kind = FieldKind::I8, .code = 0x78, .packing = Packing::Packed, .toFold = NoFold },
        { .kind = FieldKind::I16, .code = 0x77, .packing = Packing::Packed, .toFold = NoFold },
        { .kind = FieldKind::I32, .code = 0x7F, .packing = Packing::Unpacked, .toFold = NoFold },
        { .kind = FieldKind::I64, .code = 0x7E, .packing = Packing::Unpacked, .toFold = WrapI64 },
        { .kind = FieldKind::F32, .code = 0x7D, .packing = Packing::Unpacked, .toFold = TruncateF32 },
        { .kind = FieldKind::F64, .code = 0x7C, .packing = Packing::Unpacked, .toFold = TruncateF64 },
        { .kind = FieldKind::Any, .code = 0x6E, .packing = Packing::Unpacked, .toFold = IsNull },
        { .kind = FieldKind::Eq, .code = 0x6D, .packing = Packing::Unpacked, .toFold = IsNull },
        { .kind = FieldKind::I31, .code = 0x6C, .packing = Packing::Unpacked, .toFold = IsNull },
        { .kind = FieldKind::Group, .code = 0x63, .packing = Packing::Unpacked, .toFold = IsNull },
    });

    static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, FieldKindRows.size()),
                                      [](std::size_t index) {
                                          return std::to_underlying(FieldKindRows[index].kind) == index;
                                      })
                      && FieldKindRows.size() == std::to_underlying(LastFieldKind) + 1,
                  "FieldKindRows holds one row per FieldKind, at its enumerator's index");

    [[nodiscard]] constexpr FieldKindRow const& rowOf(FieldKind kind) noexcept
    {
        return FieldKindRows[std::to_underlying(kind)];
    }

    /// Whether a field kind holds a reference.
    [[nodiscard]] constexpr bool isReference(FieldKind kind) noexcept
    {
        return kind >= FieldKind::Any;
    }

    /// A field or an array's element.
    struct Field
    {
        FieldKind kind = FieldKind::I32;
        uint32_t target = 0; ///< Group's type, by its position in the group.
        binary::Mutability mutability = binary::Mutability::Var;
    };

    /// What a type of the group describes.
    enum class Shape : uint8_t
    {
        Struct,
        Array,
    };

    /// One type of the group: its shape, its fields (an array's one element), its supertype and finality,
    /// and its ancestors by position, itself last.
    struct GroupType
    {
        Shape shape = Shape::Struct;
        std::vector<Field> fields;
        std::optional<uint32_t> supertype;
        binary::Finality finality = binary::Finality::Open;
        std::vector<uint32_t> ancestors;
    };

    /// The locals of a GC function: the i32 parameter, the accumulator, the loop counter, the anyref, one
    /// (ref null $t) per type of the group, and the list walk's cursor.
    constexpr auto ParameterLocal = uint32_t { 0 };
    constexpr auto AccumulatorLocal = uint32_t { 1 };
    constexpr auto CounterLocal = uint32_t { 2 };
    constexpr auto AnyLocal = uint32_t { 3 };
    constexpr auto FirstTypeLocal = uint32_t { 4 };

    /// The node of the allocation loops' lists: type 0, (struct (field (mut i32)) (field (mut (ref null 0)))
    /// …).
    constexpr auto NodeType = uint32_t { 0 };
    /// The most steps of a list walk.
    constexpr auto WalkSteps = int64_t { 64 };
    /// The lengths of the arrays an allocation loop drops or keeps.
    constexpr auto LoopArrayLengths = std::to_array<int64_t>({ 64, 256, 512 });
    /// The most iterations of an allocation loop that allocates arrays too, some 4 KiB each at the most: 256
    /// KiB, half of differential::FuzzLimits' active half, within a generated module's step budget.
    constexpr auto MaxArrayLoopIterations = uint32_t { 64 };

    class GarbageCollectionWriter;

    /// One GC statement: it leaves the operand stack as it found it.
    struct StatementRow
    {
        std::string_view name;
        uint32_t weight;
        void (GarbageCollectionWriter::*emit)();
    };

    /// Writes the GC part of a module.
    class GarbageCollectionWriter
    {
      public:
        GarbageCollectionWriter(Entropy& entropy,
                                GeneratorLimits const& limits,
                                uint32_t firstType,
                                uint32_t passiveDataBytes):
            _entropy { entropy },
            _limits { limits },
            _firstType { firstType },
            _passiveDataBytes { passiveDataBytes }
        {
        }

        void drawGroup();
        [[nodiscard]] Bytes groupEntry() const;
        [[nodiscard]] uint32_t groupSize() const { return static_cast<uint32_t>(_types.size()); }
        [[nodiscard]] GarbageCollectionFunction drawFunction();

        // The statements, one per StatementRow.
        void newStruct();
        void newArray();
        void structGet();
        void structSet();
        void arrayGet();
        void arraySet();
        void arrayLength();
        void arrayFill();
        void arrayCopy();
        void toAny();
        void referenceTest();
        void referenceCast();
        void branchOnCast();
        void branchOnCastFail();
        void readI31();
        void referenceEqual();
        void allocationLoop();
        void listWalk();

      private:
        [[nodiscard]] Field drawField(Shape shape);
        void emit(std::initializer_list<uint8_t> bytes) { _body.insert(_body.end(), bytes); }
        void emitBytes(std::span<uint8_t const> bytes)
        {
            _body.insert(_body.end(), bytes.begin(), bytes.end());
        }
        void emitU32(uint32_t value) { emitBytes(binary::testing::encodeU32(value)); }
        void emitS64(int64_t value) { emitBytes(binary::testing::encodeS64(value)); }
        void emitGc(uint32_t operation)
        {
            emit({ 0xFB });
            emitU32(operation);
        }
        void emitType(uint32_t type) { emitS64(_firstType + type); }
        void localGet(uint32_t local)
        {
            emit({ 0x20 });
            emitU32(local);
        }
        void localSet(uint32_t local)
        {
            emit({ 0x21 });
            emitU32(local);
        }
        void i32Const(int64_t value)
        {
            emit({ 0x41 });
            emitS64(value);
        }
        /// Folds the i32 on top of the stack into the accumulator: acc = value + acc * 31.
        void fold();
        /// Pushes a small i32: a constant, the accumulator's low bits, or the parameter's.
        void smallIndex(uint32_t bound);
        /// Pushes a value of @p field's kind.
        void produce(Field const& field);
        /// Pushes a reference to a group type @p target, or a subtype of it: a local, or a null.
        void produceGroup(uint32_t target);
        /// Pushes an eqref: a group type's local, an i31 of the accumulator, or a null.
        void produceEq();
        /// A heap type for a cast in the any hierarchy: a group type or an abstract one.
        void castHeap();
        /// The local of type @p type's reference, guarded or not: it emits `block; local.get; br_on_null 0`,
        /// now and then only the local.get (a null traps), then @p inner, then the end.
        template <typename Inner>
        void guarded(uint32_t type, Inner inner);
        /// A type of shape @p shape, by position; none when the group has none.
        [[nodiscard]] std::optional<uint32_t> typeOf(Shape shape);
        [[nodiscard]] uint32_t localOf(uint32_t type) const { return FirstTypeLocal + type; }
        [[nodiscard]] uint32_t cursorLocal() const { return FirstTypeLocal + groupSize(); }

        Entropy& _entropy;
        GeneratorLimits const& _limits;
        uint32_t _firstType;
        uint32_t _passiveDataBytes;
        std::vector<GroupType> _types;
        Bytes _body;
    };

    /// Every statement, with its weight.
    [[nodiscard]] std::span<StatementRow const> statementRows()
    {
        using W = GarbageCollectionWriter;
        static auto const rows = std::to_array<StatementRow>({
            { .name = "new struct", .weight = 6, .emit = &W::newStruct },
            { .name = "new array", .weight = 4, .emit = &W::newArray },
            { .name = "struct.get", .weight = 4, .emit = &W::structGet },
            { .name = "struct.set", .weight = 3, .emit = &W::structSet },
            { .name = "array.get", .weight = 3, .emit = &W::arrayGet },
            { .name = "array.set", .weight = 2, .emit = &W::arraySet },
            { .name = "array.len", .weight = 1, .emit = &W::arrayLength },
            { .name = "array.fill", .weight = 1, .emit = &W::arrayFill },
            { .name = "array.copy", .weight = 1, .emit = &W::arrayCopy },
            { .name = "to anyref", .weight = 5, .emit = &W::toAny },
            { .name = "ref.test", .weight = 3, .emit = &W::referenceTest },
            { .name = "ref.cast", .weight = 1, .emit = &W::referenceCast },
            { .name = "br_on_cast", .weight = 3, .emit = &W::branchOnCast },
            { .name = "br_on_cast_fail", .weight = 3, .emit = &W::branchOnCastFail },
            { .name = "i31", .weight = 2, .emit = &W::readI31 },
            { .name = "ref.eq", .weight = 2, .emit = &W::referenceEqual },
            { .name = "allocation loop", .weight = 3, .emit = &W::allocationLoop },
            { .name = "list walk", .weight = 2, .emit = &W::listWalk },
        });
        return rows;
    }

    [[nodiscard]] StatementRow const& pickStatement(Entropy& entropy)
    {
        static auto const total = [] {
            auto sum = uint32_t { 0 };
            for (auto const& row: statementRows())
                sum += row.weight;
            return sum;
        }();
        auto point = entropy.below(total);
        for (auto const& row: statementRows())
        {
            if (point < row.weight)
                return row;
            point -= row.weight;
        }
        return statementRows().front();
    }

    /// The field kinds a struct's or an array's fields draw from.
    constexpr auto DrawnFieldKinds = std::to_array<FieldKind>({
        FieldKind::I8,
        FieldKind::I16,
        FieldKind::I32,
        FieldKind::I64,
        FieldKind::F32,
        FieldKind::F64,
        FieldKind::Any,
        FieldKind::Eq,
        FieldKind::I31,
        FieldKind::Group,
        FieldKind::Group,
    });

    Field GarbageCollectionWriter::drawField(Shape shape)
    {
        auto field = Field {};
        field.kind = _entropy.pick(std::span { DrawnFieldKinds });
        // A target anywhere in the group, forward references included: the group is one recursion group.
        field.target = _entropy.below(std::max(_limits.maxGcTypes, uint32_t { 1 }));
        field.mutability = shape == Shape::Array || !_entropy.isOneIn(4) ? binary::Mutability::Var
                                                                         : binary::Mutability::Const;
        return field;
    }

    void GarbageCollectionWriter::drawGroup()
    {
        auto const count = 1 + _entropy.below(std::max(_limits.maxGcTypes, uint32_t { 1 }));
        // The list node: (sub (struct (field (mut i32)) (field (mut (ref null 0))) …)).
        auto node = GroupType {};
        node.fields = {
            Field { .kind = FieldKind::I32, .target = 0, .mutability = binary::Mutability::Var },
            Field { .kind = FieldKind::Group, .target = NodeType, .mutability = binary::Mutability::Var }
        };
        for ([[maybe_unused]] auto const extra: std::views::iota(uint32_t { 0 }, _entropy.below(3)))
            node.fields.push_back(drawField(Shape::Struct));
        node.ancestors = { NodeType };
        _types.push_back(std::move(node));
        while (_types.size() < count)
        {
            auto const position = static_cast<uint32_t>(_types.size());
            auto type = GroupType {};
            auto open = std::vector<uint32_t> {};
            for (auto const candidate: std::views::iota(uint32_t { 0 }, position))
                if (_types[candidate].finality == binary::Finality::Open)
                    open.push_back(candidate);
            switch (_entropy.below(3))
            {
                case 0: { // a subtype of an open type: its fields, then more for a struct
                    if (open.empty())
                        continue;
                    auto const parent = _entropy.pick(std::span<uint32_t const> { open });
                    type.shape = _types[parent].shape;
                    type.fields = _types[parent].fields;
                    type.supertype = parent;
                    type.ancestors = _types[parent].ancestors;
                    if (type.shape == Shape::Struct)
                        for ([[maybe_unused]] auto const extra:
                             std::views::iota(uint32_t { 0 }, _entropy.below(3)))
                            type.fields.push_back(drawField(Shape::Struct));
                    break;
                }
                case 1: // a struct of its own
                    for ([[maybe_unused]] auto const field:
                         std::views::iota(uint32_t { 0 }, 1 + _entropy.below(4)))
                        type.fields.push_back(drawField(Shape::Struct));
                    break;
                default: // an array of its own
                    type.shape = Shape::Array;
                    type.fields = { drawField(Shape::Array) };
                    break;
            }
            type.finality = _entropy.isOneIn(3) ? binary::Finality::Final : binary::Finality::Open;
            type.ancestors.push_back(position);
            _types.push_back(std::move(type));
        }
        // An array, so that allocation loops allocate in bulk: of a number, past maxGcTypes when none is
        // drawn.
        if (!typeOf(Shape::Array))
        {
            auto array = GroupType { .shape = Shape::Array,
                                     .fields = { Field { .kind = FieldKind::I64,
                                                         .target = 0,
                                                         .mutability = binary::Mutability::Var } },
                                     .supertype = std::nullopt,
                                     .finality = binary::Finality::Final,
                                     .ancestors = { groupSize() } };
            _types.push_back(std::move(array));
        }
        // A target past the group's end names its last type.
        for (auto& type: _types)
            for (auto& field: type.fields)
                field.target = std::min(field.target, groupSize() - 1);
    }

    Bytes GarbageCollectionWriter::groupEntry() const
    {
        auto entry = Bytes { 0x4E };
        std::ranges::copy(binary::testing::encodeU32(groupSize()), std::back_inserter(entry));
        auto const fieldBytes = [&](Field const& field) {
            entry.push_back(rowOf(field.kind).code);
            if (field.kind == FieldKind::Group)
                std::ranges::copy(binary::testing::encodeS64(_firstType + field.target),
                                  std::back_inserter(entry));
            entry.push_back(field.mutability == binary::Mutability::Var ? 0x01 : 0x00);
        };
        for (auto const& type: _types)
        {
            entry.push_back(type.finality == binary::Finality::Final ? 0x4F : 0x50);
            if (type.supertype)
            {
                entry.push_back(0x01);
                std::ranges::copy(binary::testing::encodeU32(_firstType + *type.supertype),
                                  std::back_inserter(entry));
            }
            else
                entry.push_back(0x00);
            if (type.shape == Shape::Array)
            {
                entry.push_back(0x5E);
                fieldBytes(type.fields.front());
                continue;
            }
            entry.push_back(0x5F);
            std::ranges::copy(binary::testing::encodeU32(static_cast<uint32_t>(type.fields.size())),
                              std::back_inserter(entry));
            for (auto const& field: type.fields)
                fieldBytes(field);
        }
        return entry;
    }

    std::optional<uint32_t> GarbageCollectionWriter::typeOf(Shape shape)
    {
        auto matching = std::vector<uint32_t> {};
        for (auto const position: std::views::iota(uint32_t { 0 }, groupSize()))
            if (_types[position].shape == shape)
                matching.push_back(position);
        if (matching.empty())
            return std::nullopt;
        return _entropy.pick(std::span<uint32_t const> { matching });
    }

    void GarbageCollectionWriter::fold()
    {
        localGet(AccumulatorLocal);
        i32Const(31);
        emit({ 0x6C, 0x6A }); // i32.mul, i32.add
        localSet(AccumulatorLocal);
    }

    void GarbageCollectionWriter::smallIndex(uint32_t bound)
    {
        switch (_entropy.below(3))
        {
            case 0: i32Const(_entropy.below(bound)); return;
            case 1: localGet(AccumulatorLocal); break;
            default: localGet(ParameterLocal); break;
        }
        i32Const(static_cast<int64_t>(bound) - 1);
        emit({ 0x71 }); // i32.and
    }

    void GarbageCollectionWriter::produceGroup(uint32_t target)
    {
        auto sources = std::vector<uint32_t> {};
        for (auto const position: std::views::iota(uint32_t { 0 }, groupSize()))
            if (std::ranges::contains(_types[position].ancestors, target))
                sources.push_back(position);
        if (_entropy.isOneIn(4))
        {
            emit({ 0xD0 }); // ref.null $target
            emitType(target);
            return;
        }
        localGet(localOf(_entropy.pick(std::span<uint32_t const> { sources })));
    }

    void GarbageCollectionWriter::produceEq()
    {
        switch (_entropy.below(4))
        {
            case 0: emit({ 0xD0, 0x6D }); return; // ref.null eq
            case 1:
                localGet(AccumulatorLocal);
                emitGc(28); // ref.i31
                return;
            default: localGet(localOf(_entropy.below(groupSize()))); return;
        }
    }

    void GarbageCollectionWriter::produce(Field const& field)
    {
        switch (field.kind)
        {
            case FieldKind::I8:
            case FieldKind::I16:
            case FieldKind::I32:
                switch (_entropy.below(3))
                {
                    case 0: i32Const(static_cast<int32_t>(_entropy.bits() & 0xFFFF'FFFFU)); return;
                    case 1: localGet(AccumulatorLocal); return;
                    default: localGet(ParameterLocal); return;
                }
            case FieldKind::I64:
                if (_entropy.isOneIn(2))
                {
                    emit({ 0x42 });
                    emitS64(static_cast<int64_t>(_entropy.bits()));
                    return;
                }
                localGet(AccumulatorLocal);
                emit({ 0xAC }); // i64.extend_i32_s
                return;
            case FieldKind::F32:
                localGet(AccumulatorLocal);
                emit({ 0xB2 }); // f32.convert_i32_s
                return;
            case FieldKind::F64:
                localGet(AccumulatorLocal);
                emit({ 0xB7 }); // f64.convert_i32_s
                return;
            case FieldKind::Any:
                if (_entropy.isOneIn(2))
                    localGet(AnyLocal);
                else
                    produceEq();
                return;
            case FieldKind::Eq: produceEq(); return;
            case FieldKind::I31:
                if (_entropy.isOneIn(4))
                {
                    emit({ 0xD0, 0x6C }); // ref.null i31
                    return;
                }
                localGet(AccumulatorLocal);
                emitGc(28); // ref.i31
                return;
            case FieldKind::Group: produceGroup(field.target); return;
        }
    }

    void GarbageCollectionWriter::castHeap()
    {
        constexpr auto AbstractHeaps = std::to_array<uint8_t>({ 0x6E, 0x6D, 0x6C, 0x6B, 0x6A, 0x71 });
        if (_entropy.isOneIn(4))
        {
            emit({ _entropy.pick(std::span { AbstractHeaps }) });
            return;
        }
        emitType(_entropy.below(groupSize()));
    }

    template <typename Inner>
    void GarbageCollectionWriter::guarded(uint32_t type, Inner inner)
    {
        if (_entropy.isOneIn(16))
        {
            localGet(localOf(type));
            inner();
            return;
        }
        emit({ 0x02, 0x40 }); // block
        localGet(localOf(type));
        emit({ 0xD5, 0x00 }); // br_on_null 0
        inner();
        emit({ 0x0B });
    }

    void GarbageCollectionWriter::newStruct()
    {
        auto const type = typeOf(Shape::Struct).value_or(NodeType);
        if (_entropy.isOneIn(3))
        {
            emitGc(1); // struct.new_default
            emitType(type);
        }
        else
        {
            for (auto const& field: _types[type].fields)
                produce(field);
            emitGc(0); // struct.new
            emitType(type);
        }
        localSet(localOf(type));
    }

    void GarbageCollectionWriter::newArray()
    {
        auto const type = typeOf(Shape::Array);
        if (!type)
        {
            newStruct();
            return;
        }
        auto const& element = _types[*type].fields.front();
        switch (_entropy.below(4))
        {
            case 0:
                smallIndex(32);
                emitGc(7); // array.new_default
                emitType(*type);
                break;
            case 1:
                produce(element);
                smallIndex(32);
                emitGc(6); // array.new
                emitType(*type);
                break;
            case 2: {
                auto const count = _entropy.below(5);
                for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
                    produce(element);
                emitGc(8); // array.new_fixed
                emitType(*type);
                emitU32(count);
                break;
            }
            default:
                if (isReference(element.kind))
                {
                    smallIndex(8);
                    emitGc(7);
                    emitType(*type);
                    break;
                }
                // array.new_data of the passive segment 1: past its end, now and then, which traps.
                i32Const(_entropy.below((_passiveDataBytes / 4) + 2));
                i32Const(_entropy.below(4));
                emitGc(9);
                emitType(*type);
                emitU32(1);
                break;
        }
        localSet(localOf(*type));
    }

    void GarbageCollectionWriter::structGet()
    {
        auto const type = typeOf(Shape::Struct).value_or(NodeType);
        auto const& fields = _types[type].fields;
        auto const index = _entropy.below(fields.size());
        auto const& row = rowOf(fields[index].kind);
        guarded(type, [&] {
            emitGc(row.packing == Packing::Packed ? 3 + _entropy.below(2) : 2); // struct.get(_s|_u)
            emitType(type);
            emitU32(index);
            emitBytes(row.toFold);
            fold();
        });
    }

    void GarbageCollectionWriter::structSet()
    {
        auto const type = typeOf(Shape::Struct).value_or(NodeType);
        auto const& fields = _types[type].fields;
        auto const index = _entropy.below(fields.size());
        if (fields[index].mutability != binary::Mutability::Var)
        {
            structGet();
            return;
        }
        guarded(type, [&] {
            produce(fields[index]);
            emitGc(5); // struct.set
            emitType(type);
            emitU32(index);
        });
    }

    void GarbageCollectionWriter::arrayGet()
    {
        auto const type = typeOf(Shape::Array);
        if (!type)
        {
            structGet();
            return;
        }
        auto const& row = rowOf(_types[*type].fields.front().kind);
        guarded(*type, [&] {
            smallIndex(4);
            emitGc(row.packing == Packing::Packed ? 12 + _entropy.below(2) : 11); // array.get(_s|_u)
            emitType(*type);
            emitBytes(row.toFold);
            fold();
        });
    }

    void GarbageCollectionWriter::arraySet()
    {
        auto const type = typeOf(Shape::Array);
        if (!type)
        {
            structSet();
            return;
        }
        guarded(*type, [&] {
            smallIndex(4);
            produce(_types[*type].fields.front());
            emitGc(14); // array.set
            emitType(*type);
        });
    }

    void GarbageCollectionWriter::arrayLength()
    {
        auto const type = typeOf(Shape::Array);
        if (!type)
        {
            structGet();
            return;
        }
        guarded(*type, [&] {
            emitGc(15); // array.len
            fold();
        });
    }

    void GarbageCollectionWriter::arrayFill()
    {
        auto const type = typeOf(Shape::Array);
        if (!type)
        {
            structSet();
            return;
        }
        guarded(*type, [&] {
            smallIndex(4);
            produce(_types[*type].fields.front());
            smallIndex(4);
            emitGc(16); // array.fill
            emitType(*type);
        });
    }

    void GarbageCollectionWriter::arrayCopy()
    {
        auto const type = typeOf(Shape::Array);
        if (!type)
        {
            structSet();
            return;
        }
        guarded(*type, [&] {
            smallIndex(4);
            localGet(localOf(*type));
            smallIndex(4);
            smallIndex(4);
            emitGc(17); // array.copy
            emitType(*type);
            emitType(*type);
        });
    }

    void GarbageCollectionWriter::toAny()
    {
        switch (_entropy.below(5))
        {
            case 0:
                localGet(AccumulatorLocal);
                emitGc(28); // ref.i31
                break;
            case 1:
                localGet(AnyLocal);
                emitGc(27); // extern.convert_any
                emitGc(26); // any.convert_extern
                break;
            case 2: emit({ 0xD0, 0x6E }); break; // ref.null any
            default: localGet(localOf(_entropy.below(groupSize()))); break;
        }
        localSet(AnyLocal);
    }

    void GarbageCollectionWriter::referenceTest()
    {
        localGet(AnyLocal);
        emitGc(20 + _entropy.below(2)); // ref.test (ref | ref null)
        castHeap();
        fold();
    }

    void GarbageCollectionWriter::referenceCast()
    {
        localGet(AnyLocal);
        emitGc(22 + _entropy.below(2)); // ref.cast (ref | ref null): a failure traps
        castHeap();
        emitBytes(IsNull);
        fold();
    }

    void GarbageCollectionWriter::branchOnCast()
    {
        emit({ 0x02, 0x6E }); // block (result anyref)
        localGet(AnyLocal);
        emitGc(24); // br_on_cast 0 anyref (ref null? ht)
        emit({ static_cast<uint8_t>(0x01 | (_entropy.below(2) << 1U)), 0x00, 0x6E });
        castHeap();
        i32Const(2);
        fold();
        emit({ 0x0B, 0x1A }); // end, drop
    }

    void GarbageCollectionWriter::branchOnCastFail()
    {
        emit({ 0x02, 0x6E }); // block (result anyref)
        localGet(AnyLocal);
        emitGc(25); // br_on_cast_fail 0 anyref (ref null? ht)
        emit({ static_cast<uint8_t>(0x01 | (_entropy.below(2) << 1U)), 0x00, 0x6E });
        castHeap();
        i32Const(3);
        fold();
        emit({ 0x0B, 0x1A }); // end, drop
    }

    void GarbageCollectionWriter::readI31()
    {
        emit({ 0x02, 0x6E }); // block (result anyref)
        localGet(AnyLocal);
        emitGc(25); // br_on_cast_fail 0 anyref (ref i31)
        emit({ 0x01, 0x00, 0x6E, 0x6C });
        emitGc(29 + _entropy.below(2)); // i31.get_s | i31.get_u
        fold();
        localGet(AnyLocal);
        emit({ 0x0B, 0x1A }); // end, drop
    }

    void GarbageCollectionWriter::referenceEqual()
    {
        produceEq();
        produceEq();
        emit({ 0xD3 }); // ref.eq
        fold();
    }

    void GarbageCollectionWriter::allocationLoop()
    {
        auto const keep = _entropy.isOneIn(2);
        auto const garbage = typeOf(Shape::Array);
        auto const arrayLength = _entropy.pick(std::span { LoopArrayLengths });
        auto const withArrays = garbage && !_entropy.isOneIn(4);
        auto const iterations = withArrays ? std::min(MaxArrayLoopIterations, _limits.maxAllocationIterations)
                                           : _limits.maxAllocationIterations;
        i32Const(1 + _entropy.below(std::max(iterations, uint32_t { 1 })));
        localSet(CounterLocal);
        emit({ 0x03, 0x40 }); // loop
        localGet(CounterLocal);
        if (keep)
            localGet(localOf(NodeType));
        else
        {
            emit({ 0xD0 }); // ref.null 0
            emitType(NodeType);
        }
        for (auto const& field: _types[NodeType].fields | std::views::drop(2))
            produce(field);
        emitGc(0); // struct.new 0
        emitType(NodeType);
        localSet(localOf(NodeType));
        if (withArrays)
        {
            i32Const(arrayLength);
            emitGc(7); // array.new_default
            emitType(*garbage);
            if (_entropy.isOneIn(2))
                localSet(localOf(*garbage));
            else
                emit({ 0x1A }); // drop
        }
        localGet(CounterLocal);
        i32Const(1);
        emit({ 0x6B }); // i32.sub
        emit({ 0x22 });
        emitU32(CounterLocal); // local.tee
        emit({ 0x0D, 0x00 });  // br_if 0
        emit({ 0x0B });        // end
    }

    void GarbageCollectionWriter::listWalk()
    {
        localGet(localOf(NodeType));
        localSet(cursorLocal());
        i32Const(WalkSteps);
        localSet(CounterLocal);
        emit({ 0x02, 0x40, 0x03, 0x40 }); // block, loop
        localGet(cursorLocal());
        emit({ 0xD5, 0x01 }); // br_on_null 1
        emitGc(2);            // struct.get 0 0
        emitType(NodeType);
        emitU32(0);
        fold();
        localGet(cursorLocal());
        emitGc(2); // struct.get 0 1
        emitType(NodeType);
        emitU32(1);
        localSet(cursorLocal());
        localGet(CounterLocal);
        i32Const(1);
        emit({ 0x6B, 0x22 }); // i32.sub, local.tee
        emitU32(CounterLocal);
        emit({ 0x0D, 0x00, 0x0B, 0x0B }); // br_if 0, end, end
    }

    GarbageCollectionFunction GarbageCollectionWriter::drawFunction()
    {
        _body.clear();
        auto function = GarbageCollectionFunction {};
        constexpr auto Results = std::to_array<GarbageCollectionResult>({ GarbageCollectionResult::Folded,
                                                                          GarbageCollectionResult::Folded,
                                                                          GarbageCollectionResult::Any,
                                                                          GarbageCollectionResult::Extern });
        function.result = _entropy.pick(std::span { Results });
        auto const anyRef = binary::ValueType { .kind = binary::ValueKind::Ref,
                                                .nullable = binary::Nullable::Yes,
                                                .heap = { .kind = binary::AbstractHeapType::Any } };
        function.locals = { binary::I32, binary::I32, anyRef };
        for (auto const position: std::views::iota(uint32_t { 0 }, groupSize() + 1))
            function.locals.push_back(binary::ValueType {
                .kind = binary::ValueKind::Ref,
                .nullable = binary::Nullable::Yes,
                .heap = { .kind = binary::AbstractHeapType::Concrete,
                          // The last is the list walk's cursor, a node.
                          .typeIndex = _firstType + (position == groupSize() ? NodeType : position) } });
        localGet(ParameterLocal);
        localSet(AccumulatorLocal);
        auto const statements = 1 + _entropy.below(std::max(_limits.maxGcStatements, uint32_t { 1 }));
        // Three functions in four allocate first, before any statement may trap, so that calls collect.
        if (!_entropy.isOneIn(4))
            allocationLoop();
        for ([[maybe_unused]] auto const statement: std::views::iota(uint32_t { 0 }, statements))
            (this->*pickStatement(_entropy).emit)();
        switch (function.result)
        {
            case GarbageCollectionResult::Folded: localGet(AccumulatorLocal); break;
            case GarbageCollectionResult::Any: localGet(AnyLocal); break;
            case GarbageCollectionResult::Extern:
                localGet(AnyLocal);
                emitGc(27); // extern.convert_any
                break;
        }
        function.body = std::move(_body);
        return function;
    }

} // namespace

uint64_t maxGarbageCollectionBytes(GeneratorLimits const& limits) noexcept
{
    // A type's fields: the node's two and two more, and each subtype two past its parent's.
    auto const types = uint64_t { std::max(limits.maxGcTypes, uint32_t { 1 }) } + 1; // and the bulk array

    auto const fields = 4 + (2 * types);
    constexpr auto PerField = uint64_t { 8 }; // a code, an s33 and the mutability
    constexpr auto PerType = uint64_t { 16 };
    constexpr auto PerStatement = uint64_t { 96 };
    constexpr auto PerFunction = uint64_t { 64 }; // its type, export, size, locals' runs and end
    auto const group = PerType + (types * (PerType + (fields * PerField)));
    auto const statement = PerStatement + (fields * 2 * PerField);
    auto const function =
        PerFunction + (types * PerField) + ((uint64_t { limits.maxGcStatements } + 1) * statement);
    return group + PerType + (uint64_t { limits.maxGcFunctions } * function);
}

GarbageCollectionProgram drawGarbageCollectionProgram(Entropy& entropy,
                                                      GeneratorLimits const& limits,
                                                      uint32_t firstType,
                                                      uint32_t foldedType,
                                                      uint32_t passiveDataBytes)
{
    auto writer = GarbageCollectionWriter { entropy, limits, firstType, passiveDataBytes };
    writer.drawGroup();
    auto program = GarbageCollectionProgram { .group = writer.groupEntry(),
                                              .groupTypes = writer.groupSize(),
                                              .firstType = firstType,
                                              .foldedType = foldedType,
                                              .functions = {} };
    auto const functions =
        limits.maxGcFunctions == 0 ? uint32_t { 0 } : 1 + entropy.below(limits.maxGcFunctions);
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, functions))
        program.functions.push_back(writer.drawFunction());
    return program;
}

void appendGarbageCollectionTypes(binary::testing::ModuleBuilder& builder,
                                  GarbageCollectionProgram const& program)
{
    builder.typeEntry(program.group);
    auto const reference = [](binary::AbstractHeapType heap) {
        return binary::ValueType { .kind = binary::ValueKind::Ref,
                                   .nullable = binary::Nullable::Yes,
                                   .heap = { .kind = heap } };
    };
    builder.type(binary::FuncType { .params = { binary::I32 },
                                    .results = { reference(binary::AbstractHeapType::Any) } });
    builder.type(binary::FuncType { .params = { binary::I32 },
                                    .results = { reference(binary::AbstractHeapType::Extern) } });
}

void appendGarbageCollectionFunctions(binary::testing::ModuleBuilder& builder,
                                      GarbageCollectionProgram const& program,
                                      uint32_t firstFunction)
{
    auto const anyType = program.firstType + program.groupTypes;
    for (auto const index: std::views::iota(std::size_t { 0 }, program.functions.size()))
    {
        auto const& function = program.functions[index];
        auto const type = [&] {
            switch (function.result)
            {
                case GarbageCollectionResult::Folded: return program.foldedType;
                case GarbageCollectionResult::Any: return anyType;
                case GarbageCollectionResult::Extern: return anyType + 1;
            }
            return program.foldedType;
        }();
        auto const functionIndex = firstFunction + static_cast<uint32_t>(index);
        builder.function(type, function.locals, function.body);
        builder.exportFunction("f" + std::to_string(functionIndex), functionIndex);
    }
}

} // namespace isoline::fuzz
