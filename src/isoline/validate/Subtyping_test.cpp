// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <utility>
#include <vector>

#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/validate/Subtyping.hpp>
#include <isoline/validate/ValidationError.hpp>

using isoline::binary::AbstractHeapType;
using isoline::binary::ArrayType;
using isoline::binary::concreteRef;
using isoline::binary::ExnRef;
using isoline::binary::ExternRef;
using isoline::binary::F32;
using isoline::binary::FieldType;
using isoline::binary::Finality;
using isoline::binary::FuncRef;
using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::I64;
using isoline::binary::Mutability;
using isoline::binary::Nullable;
using isoline::binary::NullExnRef;
using isoline::binary::PackedType;
using isoline::binary::RecursionGroup;
using isoline::binary::StorageType;
using isoline::binary::StructType;
using isoline::binary::SubType;
using isoline::binary::V128;
using isoline::binary::ValueKind;
using isoline::binary::ValueType;
using isoline::validate::checkSubtypeDeclaration;
using isoline::validate::CompositeTopTable;
using isoline::validate::HeapTable;
using isoline::validate::isAbstractSubtype;
using isoline::validate::isSubtype;
using isoline::validate::ModuleTypeContext;
using isoline::validate::topOf;
using isoline::validate::ValidationErrorCode;

namespace
{

/// A non-null reference to the abstract heap @p kind.
ValueType nonNull(AbstractHeapType kind)
{
    return ValueType { .kind = ValueKind::Ref, .nullable = Nullable::No, .heap = { .kind = kind } };
}

/// A nullable reference to the abstract heap @p kind.
ValueType nullable(AbstractHeapType kind)
{
    return ValueType { .kind = ValueKind::Ref, .nullable = Nullable::Yes, .heap = { .kind = kind } };
}

/// A type section, each type a recursion group of its own, with its canonical ids: what a validator
/// hands subtyping.
class TypeSection
{
  public:
    /// @param types The types, in order.
    /// @param maxSubtypeDepth The deepest supertype chain the module may declare.
    explicit TypeSection(std::vector<SubType> types, uint32_t maxSubtypeDepth = 63):
        _types { std::move(types) },
        _canonical { isoline::binary::canonicalTypeIds(_types, groupsOfOne(_types.size())) },
        _context { _types, _canonical, maxSubtypeDepth }
    {
    }

    TypeSection(TypeSection const&) = delete;
    TypeSection(TypeSection&&) = delete;
    TypeSection& operator=(TypeSection const&) = delete;
    TypeSection& operator=(TypeSection&&) = delete;
    ~TypeSection() = default;

    /// The section as subtyping reads it.
    [[nodiscard]] ModuleTypeContext const& context() const noexcept { return _context; }

    /// The error checkSubtypeDeclaration() reports for type @p index, if any.
    [[nodiscard]] std::optional<ValidationErrorCode> declarationError(uint32_t index) const
    {
        auto const checked = checkSubtypeDeclaration(index, _context);
        if (checked)
            return std::nullopt;
        return checked.error().code;
    }

  private:
    [[nodiscard]] static std::vector<RecursionGroup> groupsOfOne(std::size_t count)
    {
        auto groups = std::vector<RecursionGroup> {};
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(count)))
            groups.push_back(RecursionGroup { .first = index, .count = 1 });
        return groups;
    }

    std::vector<SubType> _types;
    std::vector<uint32_t> _canonical;
    ModuleTypeContext _context;
};

/// An open (sub) type of @p composite, below @p supertype if given.
SubType open(isoline::binary::CompositeType composite, std::optional<uint32_t> supertype = std::nullopt)
{
    return SubType { .finality = Finality::Open, .supertype = supertype, .composite = std::move(composite) };
}

/// A field storing @p value, of mutability @p mutability.
FieldType field(ValueType value, Mutability mutability = Mutability::Const)
{
    return FieldType { .storage = StorageType { .packed = PackedType::None, .value = value },
                       .mutability = mutability };
}

/// A struct type of @p fields.
StructType structOf(std::initializer_list<FieldType> fields)
{
    return StructType { .fields = fields };
}

} // namespace

TEST_CASE("Subtyping.rules")
{
    // Types 0 and 1 are equivalent, type 2 is not.
    auto const section = TypeSection {
        { SubType {}, SubType {}, SubType { .composite = FuncType { .params = { I32 }, .results = {} } } }
    };
    auto const& context = section.context();
    auto const ref = [](uint32_t index) {
        return concreteRef(index, Nullable::No);
    };
    auto const refNull = [](uint32_t index) {
        return concreteRef(index, Nullable::Yes);
    };

    CHECK(isSubtype(ref(0), FuncRef, context)); // (ref $t) <: funcref
    CHECK(isSubtype(ref(0), nonNull(AbstractHeapType::Func), context));
    CHECK(isSubtype(ref(0), refNull(0), context));       // non-null <: nullable
    CHECK_FALSE(isSubtype(refNull(0), ref(0), context)); // (ref null $t) !<: (ref $t)
    CHECK(isSubtype(ref(0), ref(1), context));           // equal ids
    CHECK(isSubtype(ref(1), ref(0), context));
    CHECK_FALSE(isSubtype(ref(0), ref(2), context));      // different ids
    CHECK_FALSE(isSubtype(FuncRef, refNull(0), context)); // funcref !<: (ref null $t)
    CHECK_FALSE(isSubtype(FuncRef, nonNull(AbstractHeapType::Func), context));
    CHECK(isSubtype(NullExnRef, ExnRef, context)); // noexn <: exn
    CHECK_FALSE(isSubtype(ExnRef, NullExnRef, context));
    CHECK(isSubtype(nonNull(AbstractHeapType::NoFunc), ref(2), context)); // the bottom
    // Hierarchies do not mix.
    CHECK_FALSE(isSubtype(ExternRef, FuncRef, context));
    CHECK_FALSE(isSubtype(ref(0), ExternRef, context));
    CHECK_FALSE(isSubtype(NullExnRef, FuncRef, context));
    // Numbers and vectors match only themselves.
    CHECK(isSubtype(I32, I32, context));
    CHECK(isSubtype(V128, V128, context));
    CHECK_FALSE(isSubtype(I32, I64, context));
    CHECK_FALSE(isSubtype(F32, FuncRef, context));
    CHECK_FALSE(isSubtype(FuncRef, I32, context));
    // Without a concrete type no context is needed.
    CHECK(isAbstractSubtype(nonNull(AbstractHeapType::NoFunc), FuncRef));
    CHECK_FALSE(isAbstractSubtype(FuncRef, ExternRef));
}

TEST_CASE("Subtyping.tops")
{
    CHECK(topOf(AbstractHeapType::NoFunc) == AbstractHeapType::Func);
    CHECK(topOf(AbstractHeapType::NoExtern) == AbstractHeapType::Extern);
    CHECK(topOf(AbstractHeapType::NoExn) == AbstractHeapType::Exn);
    CHECK(topOf(AbstractHeapType::Extern) == AbstractHeapType::Extern);
    CHECK(topOf(AbstractHeapType::I31) == AbstractHeapType::Any);
    CHECK(topOf(AbstractHeapType::None) == AbstractHeapType::Any);
    // A concrete type's top is its composite kind's.
    auto const section = TypeSection {
        { SubType {}, SubType { .composite = StructType {} }, SubType { .composite = ArrayType {} } }
    };
    auto const concrete = [](uint32_t index) {
        return isoline::binary::HeapType { .kind = AbstractHeapType::Concrete, .typeIndex = index };
    };
    CHECK(topOf(concrete(0), section.context()) == AbstractHeapType::Func);
    CHECK(topOf(concrete(1), section.context()) == AbstractHeapType::Any);
    CHECK(topOf(concrete(2), section.context()) == AbstractHeapType::Any);
    CHECK(topOf(isoline::binary::HeapType { .kind = AbstractHeapType::Eq }, section.context())
          == AbstractHeapType::Any);
}

TEST_CASE("Subtyping.botIsBelowEveryHierarchy")
{
    // (ref bot), what validation pops from the polymorphic stack, matches every reference type, but
    // no number or vector, and nothing but bot is below it.
    auto const section = TypeSection { { SubType {}, SubType { .composite = StructType {} } } };
    auto const& context = section.context();
    auto const bot = nonNull(AbstractHeapType::Bot);
    CHECK(isSubtype(bot, concreteRef(0, Nullable::No), context));
    CHECK(isSubtype(bot, concreteRef(1, Nullable::No), context));
    CHECK(isSubtype(bot, nonNull(AbstractHeapType::NoFunc), context));
    CHECK(isSubtype(bot, nonNull(AbstractHeapType::None), context));
    CHECK(isSubtype(bot, ExternRef, context));
    CHECK(isSubtype(bot, NullExnRef, context));
    CHECK(isSubtype(bot, bot, context));
    CHECK_FALSE(isSubtype(bot, I32, context));
    CHECK_FALSE(isSubtype(bot, V128, context));
    CHECK_FALSE(isSubtype(nonNull(AbstractHeapType::NoFunc), bot, context));
    CHECK_FALSE(isSubtype(nonNull(AbstractHeapType::None), bot, context));
    CHECK_FALSE(isSubtype(concreteRef(0, Nullable::No), bot, context));
    CHECK_FALSE(isSubtype(concreteRef(1, Nullable::No), bot, context));
}

TEST_CASE("Subtyping.structIsEqIsAny")
{
    using enum AbstractHeapType;
    CHECK(isAbstractSubtype(nullable(Struct), nullable(Eq)));
    CHECK(isAbstractSubtype(nullable(Eq), nullable(Any)));
    CHECK(isAbstractSubtype(nullable(Struct), nullable(Any)));
    CHECK(isAbstractSubtype(nonNull(Array), nullable(Eq)));
    CHECK_FALSE(isAbstractSubtype(nullable(Eq), nullable(Struct)));
    CHECK_FALSE(isAbstractSubtype(nullable(Any), nullable(Eq)));
    CHECK_FALSE(isAbstractSubtype(nullable(Struct), nullable(Array)));
    CHECK_FALSE(isAbstractSubtype(nullable(Array), nullable(Struct)));
    CHECK_FALSE(isAbstractSubtype(nullable(Struct), nonNull(Eq)));
    // any is a hierarchy of its own.
    CHECK_FALSE(isAbstractSubtype(nullable(Struct), FuncRef));
    CHECK_FALSE(isAbstractSubtype(nullable(Any), ExternRef));
    CHECK_FALSE(isAbstractSubtype(ExternRef, nullable(Any)));
}

TEST_CASE("Subtyping.i31IsEqNotStruct")
{
    using enum AbstractHeapType;
    CHECK(isAbstractSubtype(nonNull(I31), nonNull(Eq)));
    CHECK(isAbstractSubtype(nonNull(I31), nullable(Any)));
    CHECK_FALSE(isAbstractSubtype(nonNull(I31), nonNull(Struct)));
    CHECK_FALSE(isAbstractSubtype(nonNull(I31), nonNull(Array)));
    CHECK_FALSE(isAbstractSubtype(nonNull(Struct), nonNull(I31)));
    CHECK_FALSE(isAbstractSubtype(nonNull(Eq), nonNull(I31)));
    auto const section = TypeSection { { SubType { .composite = StructType {} } } };
    CHECK_FALSE(isSubtype(nonNull(I31), concreteRef(0, Nullable::Yes), section.context()));
    CHECK_FALSE(isSubtype(concreteRef(0, Nullable::No), nonNull(I31), section.context()));
}

TEST_CASE("Subtyping.noneBelowEveryAnyHeap")
{
    // Type 0 (struct), 1 (array i32), 2 (func).
    auto const section = TypeSection {
        { SubType { .composite = StructType {} }, SubType { .composite = ArrayType {} }, SubType {} }
    };
    auto const& context = section.context();
    auto const none = nonNull(AbstractHeapType::None);
    for (auto const heap: { AbstractHeapType::Any,
                            AbstractHeapType::Eq,
                            AbstractHeapType::I31,
                            AbstractHeapType::Struct,
                            AbstractHeapType::Array,
                            AbstractHeapType::None })
    {
        CAPTURE(heap);
        CHECK(isSubtype(none, nonNull(heap), context));
    }
    CHECK(isSubtype(none, concreteRef(0, Nullable::No), context));
    CHECK(isSubtype(none, concreteRef(1, Nullable::No), context));
    CHECK_FALSE(isSubtype(none, concreteRef(2, Nullable::No), context));
    CHECK_FALSE(isSubtype(none, FuncRef, context));
    CHECK_FALSE(isSubtype(none, ExternRef, context));
    CHECK_FALSE(isSubtype(nullable(AbstractHeapType::None), nonNull(AbstractHeapType::Any), context));
    // Another hierarchy's bottom is not below a struct type, nor none below a function type.
    CHECK_FALSE(isSubtype(nonNull(AbstractHeapType::NoFunc), concreteRef(0, Nullable::Yes), context));
    CHECK_FALSE(isSubtype(nonNull(AbstractHeapType::NoExtern), nullable(AbstractHeapType::Any), context));
}

TEST_CASE("Subtyping.concreteStructBelowStruct")
{
    // Type 0 (struct), 1 (array i32), 2 (struct (field i32)).
    auto const section = TypeSection { { SubType { .composite = StructType {} },
                                         SubType { .composite = ArrayType {} },
                                         SubType { .composite = structOf({ field(I32) }) } } };
    auto const& context = section.context();
    auto const structure = concreteRef(0, Nullable::No);
    auto const array = concreteRef(1, Nullable::No);
    using enum AbstractHeapType;
    CHECK(isSubtype(structure, nonNull(Struct), context));
    CHECK(isSubtype(structure, nonNull(Eq), context));
    CHECK(isSubtype(structure, nullable(Any), context));
    CHECK_FALSE(isSubtype(structure, nonNull(Array), context));
    CHECK_FALSE(isSubtype(structure, nonNull(I31), context));
    CHECK_FALSE(isSubtype(structure, FuncRef, context));
    CHECK(isSubtype(array, nonNull(Array), context));
    CHECK(isSubtype(array, nonNull(Eq), context));
    CHECK_FALSE(isSubtype(array, nonNull(Struct), context));
    // An abstract heap is below no concrete type, and two unrelated struct types are not related.
    CHECK_FALSE(isSubtype(nonNull(Struct), structure, context));
    CHECK_FALSE(isSubtype(nonNull(Eq), structure, context));
    CHECK_FALSE(isSubtype(structure, concreteRef(2, Nullable::No), context));
    CHECK_FALSE(isSubtype(concreteRef(2, Nullable::No), structure, context));
}

TEST_CASE("Subtyping.concreteFuncBelowFuncNotAny")
{
    auto const section = TypeSection { { SubType {}, SubType { .composite = StructType {} } } };
    auto const& context = section.context();
    auto const function = concreteRef(0, Nullable::No);
    using enum AbstractHeapType;
    CHECK(isSubtype(function, FuncRef, context));
    CHECK_FALSE(isSubtype(function, nullable(Any), context));
    CHECK_FALSE(isSubtype(function, nullable(Eq), context));
    CHECK_FALSE(isSubtype(function, nullable(Struct), context));
    CHECK_FALSE(isSubtype(function, concreteRef(1, Nullable::Yes), context));
    CHECK_FALSE(isSubtype(concreteRef(1, Nullable::No), FuncRef, context));
}

TEST_CASE("Subtyping.declaredSupertypesAreTransitive")
{
    // 0 (sub (struct)); 1 (sub 0 (struct)); 2 (sub 1 (struct)); 3 (sub (struct (field i32))), unrelated;
    // 4 equal to 1.
    auto const section = TypeSection { { open(StructType {}),
                                         open(StructType {}, 0),
                                         open(StructType {}, 1),
                                         open(structOf({ field(I32) })),
                                         open(StructType {}, 0) } };
    auto const& context = section.context();
    auto const ref = [](uint32_t index) {
        return concreteRef(index, Nullable::No);
    };
    CHECK(isSubtype(ref(1), ref(0), context));
    CHECK(isSubtype(ref(2), ref(0), context));
    CHECK(isSubtype(ref(2), ref(1), context));
    CHECK(isSubtype(ref(2), ref(4), context)); // 4 is equal to 1
    CHECK_FALSE(isSubtype(ref(0), ref(1), context));
    CHECK_FALSE(isSubtype(ref(1), ref(2), context));
    CHECK_FALSE(isSubtype(ref(2), ref(3), context));
    CHECK_FALSE(isSubtype(ref(3), ref(0), context));
}

TEST_CASE("Subtyping.chainPastTheDepthAnswersNo")
{
    // A comparison walks at most maxSubtypeDepth supertypes: past them it answers no, which refuses only a
    // module invalid anyway (checkSubtypeDeclaration()). 0 (sub (struct)); 1 (sub 0); 2 (sub 1).
    auto const section =
        TypeSection { { open(StructType {}), open(StructType {}, 0), open(StructType {}, 1) }, 1 };
    auto const& context = section.context();
    CHECK(context.isConcreteSubtype(2, 1));
    CHECK(context.isConcreteSubtype(1, 0));
    CHECK_FALSE(context.isConcreteSubtype(2, 0));
}

TEST_CASE("Subtyping.mutableFieldInvariant")
{
    using enum AbstractHeapType;
    // 0 (sub (struct (field (mut anyref)))); 1 (sub 0 (struct (field (mut eqref)))): narrower, refused;
    // 2 (sub 0 (struct (field (mut anyref)) (field i32))): equal, and wider, accepted.
    auto const section = TypeSection { {
        open(structOf({ field(nullable(Any), Mutability::Var) })),
        open(structOf({ field(nullable(Eq), Mutability::Var) }), 0),
        open(structOf({ field(nullable(Any), Mutability::Var), field(I32) }), 0),
        // 3 (sub (array (mut eqref))); 4 (sub 3 (array (mut anyref))): wider, refused too.
        open(ArrayType { .element = field(nullable(Eq), Mutability::Var) }),
        open(ArrayType { .element = field(nullable(Any), Mutability::Var) }, 3),
        // 5 (sub 0 (struct (field anyref))): a mutable field may not turn immutable.
        open(structOf({ field(nullable(Any)) }), 0),
    } };
    CHECK(section.declarationError(1) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(2) == std::nullopt);
    CHECK(section.declarationError(4) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(5) == ValidationErrorCode::SubtypeMismatch);
}

TEST_CASE("Subtyping.immutableFieldCovariant")
{
    using enum AbstractHeapType;
    auto const i8 = FieldType { .storage = StorageType { .packed = PackedType::I8, .value = {} },
                                .mutability = Mutability::Const };
    auto const i16 = FieldType { .storage = StorageType { .packed = PackedType::I16, .value = {} },
                                 .mutability = Mutability::Const };
    auto const section = TypeSection { {
        // 0 (sub (struct (field anyref) (field i8)))
        open(structOf({ field(nullable(Any)), i8 })),
        // 1 (sub 0 (struct (field eqref) (field i8) (field f32))): narrower and wider, accepted.
        open(structOf({ field(nullable(Eq)), i8, field(F32) }), 0),
        // 2 (sub 1 (struct (field anyref) (field i8) (field f32))): wider than its supertype's, refused.
        open(structOf({ field(nullable(Any)), i8, field(F32) }), 1),
        // 3 (sub 0 (struct (field eqref))): fewer fields, refused.
        open(structOf({ field(nullable(Eq)) }), 0),
        // 4 (sub 0 (struct (field eqref) (field i16))): another packed type, refused.
        open(structOf({ field(nullable(Eq)), i16 }), 0),
        // 5 (sub 0 (struct (field eqref) (field i32))): a value type for a packed one, refused.
        open(structOf({ field(nullable(Eq)), field(I32) }), 0),
        // 6 (sub (array anyref)); 7 (sub 6 (array (ref i31))): narrower, accepted.
        open(ArrayType { .element = field(nullable(Any)) }),
        open(ArrayType { .element = field(nonNull(I31)) }, 6),
        // 8 (sub 6 (array (mut anyref))): an immutable field may not turn mutable.
        open(ArrayType { .element = field(nullable(Any), Mutability::Var) }, 6),
    } };
    CHECK(section.declarationError(1) == std::nullopt);
    CHECK(section.declarationError(2) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(3) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(4) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(5) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(7) == std::nullopt);
    CHECK(section.declarationError(8) == ValidationErrorCode::SubtypeMismatch);
}

TEST_CASE("Subtyping.functionParamsContravariantResultsCovariant")
{
    using enum AbstractHeapType;
    auto const function = [](std::vector<ValueType> params, std::vector<ValueType> results) {
        return FuncType { .params = std::move(params), .results = std::move(results) };
    };
    auto const section = TypeSection { {
        // 0 (sub (func (param eqref) (result anyref)))
        open(function({ nullable(Eq) }, { nullable(Any) })),
        // 1 (sub 0 (func (param anyref) (result eqref))): wider param, narrower result, accepted.
        open(function({ nullable(Any) }, { nullable(Eq) }), 0),
        // 2 (sub 0 (func (param (ref struct)) (result anyref))): a narrower param, refused.
        open(function({ nonNull(Struct) }, { nullable(Any) }), 0),
        // 3 (sub 1 (func (param anyref) (result anyref))): a wider result, refused.
        open(function({ nullable(Any) }, { nullable(Any) }), 1),
        // 4 (sub 0 (func (param eqref) (param i32) (result anyref))): another arity, refused.
        open(function({ nullable(Eq), I32 }, { nullable(Any) }), 0),
        // 5 (sub 0 (func (param eqref))): fewer results, refused.
        open(function({ nullable(Eq) }, {}), 0),
    } };
    CHECK(section.declarationError(1) == std::nullopt);
    CHECK(section.declarationError(2) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(3) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(4) == ValidationErrorCode::SubtypeMismatch);
    CHECK(section.declarationError(5) == ValidationErrorCode::SubtypeMismatch);
}

TEST_CASE("Subtyping.finalSupertypeRefused")
{
    // 0 (sub final (struct)); 1 (sub 0 (struct)): final, refused naming 1 and its supertype 0. 2 (sub
    // (struct)); 3 (sub 2 (array i32)): another composite kind, refused naming 3 and 2. 4 (sub 2 (struct))
    // and a type with no supertype pass.
    auto const sealed = SubType { .composite = StructType {} };
    auto const section = TypeSection {
        { sealed, open(StructType {}, 0), open(StructType {}), open(ArrayType {}, 2), open(StructType {}, 2) }
    };
    auto const refused = checkSubtypeDeclaration(1, section.context());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == ValidationErrorCode::FinalSupertype);
    CHECK(refused.error().subject == 1U);
    CHECK(refused.error().supertype == 0U);
    CHECK(refused.error().function == isoline::validate::NoFunction);
    auto const mismatched = checkSubtypeDeclaration(3, section.context());
    REQUIRE_FALSE(mismatched.has_value());
    CHECK(mismatched.error().code == ValidationErrorCode::SubtypeMismatch);
    CHECK(mismatched.error().subject == 3U);
    CHECK(mismatched.error().supertype == 2U);
    CHECK(section.declarationError(4) == std::nullopt);
    CHECK(section.declarationError(0) == std::nullopt);
    CHECK(section.declarationError(2) == std::nullopt);
}

TEST_CASE("Subtyping.depth63AcceptedDepth64Refused")
{
    // A chain of 65 types, each below the one before it: type d is at depth d.
    auto chain = std::vector<SubType> { open(StructType {}) };
    for (auto const depth: std::views::iota(uint32_t { 1 }, uint32_t { 65 }))
        chain.push_back(open(StructType {}, depth - 1));
    auto const section = TypeSection { chain };
    CHECK(section.declarationError(1) == std::nullopt);
    CHECK(section.declarationError(63) == std::nullopt);
    CHECK(section.declarationError(64) == ValidationErrorCode::SubtypeHierarchyTooDeep);
    CHECK(isoline::validate::isImplementationLimit(ValidationErrorCode::SubtypeHierarchyTooDeep));
    // The deepest type of the chain lies below the root, by a walk of 63 supertypes.
    CHECK(isSubtype(concreteRef(63, Nullable::No), concreteRef(0, Nullable::No), section.context()));
    // A lowered limit refuses less deep chains; a raised one counts as the ceiling, 63 (D10).
    auto const raised = TypeSection { chain, 64 };
    CHECK(raised.declarationError(64) == ValidationErrorCode::SubtypeHierarchyTooDeep);
    CHECK(raised.context().maxSubtypeDepth() == isoline::binary::MaxSubtypeDepth);
    auto const lowered = TypeSection { chain, 2 };
    CHECK(lowered.declarationError(2) == std::nullopt);
    CHECK(lowered.declarationError(3) == ValidationErrorCode::SubtypeHierarchyTooDeep);
    // A chain far past the limit is refused by a walk that stops one step past it, not at the root.
    CHECK(lowered.declarationError(64) == ValidationErrorCode::SubtypeHierarchyTooDeep);
}

TEST_CASE("Subtyping.everyHeapRowExercised")
{
    // Every pair of abstract heaps against the hierarchy as the spec draws it, written out apart from
    // HeapTable: each heap is below itself and the pairs listed, bot below every heap.
    using enum AbstractHeapType;
    auto const strictlyBelow = std::set<std::pair<AbstractHeapType, AbstractHeapType>> {
        { NoFunc, Func }, { NoExtern, Extern }, { NoExn, Exn },  { Eq, Any },      { I31, Eq },
        { I31, Any },     { Struct, Eq },       { Struct, Any }, { Array, Eq },    { Array, Any },
        { None, Any },    { None, Eq },         { None, I31 },   { None, Struct }, { None, Array },
    };
    auto rows = std::size_t { 0 };
    for (auto const& subRow: HeapTable)
    {
        if (subRow.kind == Concrete)
            continue;
        ++rows;
        for (auto const& superRow: HeapTable)
        {
            if (superRow.kind == Concrete)
                continue;
            CAPTURE(subRow.kind, superRow.kind);
            auto const expected = subRow.kind == superRow.kind || subRow.kind == Bot
                                  || strictlyBelow.contains({ subRow.kind, superRow.kind });
            CHECK(isAbstractSubtype(nonNull(subRow.kind), nullable(superRow.kind)) == expected);
        }
    }
    // The Concrete row and every CompositeTopTable row, against the spec's drawing too, written out apart
    // from CompositeTopTable: the abstract heaps a concrete type of each kind lies below, and the bottom
    // below it; nothing else abstract is on either side of it.
    using isoline::binary::CompositeKind;
    struct ConcreteRelation
    {
        std::set<AbstractHeapType> above;
        AbstractHeapType bottom;
    };
    auto const concreteRelations = std::map<CompositeKind, ConcreteRelation> {
        { CompositeKind::Func, { .above = { Func }, .bottom = NoFunc } },
        { CompositeKind::Struct, { .above = { Struct, Eq, Any }, .bottom = None } },
        { CompositeKind::Array, { .above = { Array, Eq, Any }, .bottom = None } },
    };
    auto const section = TypeSection {
        { SubType {}, SubType { .composite = StructType {} }, SubType { .composite = ArrayType {} } }
    };
    for (auto const& composite: CompositeTopTable)
    {
        auto const index = static_cast<uint32_t>(composite.kind);
        CAPTURE(composite.kind);
        REQUIRE(section.context().compositeKind(index) == composite.kind);
        auto const& relation = concreteRelations.at(composite.kind);
        ++rows;
        for (auto const& otherRow: HeapTable)
        {
            if (otherRow.kind == Concrete)
                continue;
            CAPTURE(otherRow.kind);
            CHECK(isSubtype(concreteRef(index, Nullable::No), nullable(otherRow.kind), section.context())
                  == relation.above.contains(otherRow.kind));
            auto const isBelow = otherRow.kind == relation.bottom || otherRow.kind == Bot;
            CHECK(isSubtype(nonNull(otherRow.kind), concreteRef(index, Nullable::Yes), section.context())
                  == isBelow);
        }
    }
    CHECK(concreteRelations.size() == CompositeTopTable.size());
    CHECK(rows == HeapTable.size() - 1 + CompositeTopTable.size());
}
