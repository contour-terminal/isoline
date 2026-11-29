// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/binary/testing/DecoderFixtures.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/component/validate/testing/CoreModuleValidator.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::FeatureSet;
using isoline::component::ComponentFeature;
using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentLimit;
using isoline::component::ComponentLimits;
using isoline::component::binary::Asyncness;
using isoline::component::binary::BorrowType;
using isoline::component::binary::CanonBuiltin;
using isoline::component::binary::CanonDefinition;
using isoline::component::binary::CanonOption;
using isoline::component::binary::CanonOptionKind;
using isoline::component::binary::ComponentPool;
using isoline::component::binary::CoreValueKind;
using isoline::component::binary::decodeComponent;
using isoline::component::binary::DefinedValueType;
using isoline::component::binary::DefinitionPosition;
using isoline::component::binary::EnumType;
using isoline::component::binary::ExternDesc;
using isoline::component::binary::FixedListType;
using isoline::component::binary::FlagsType;
using isoline::component::binary::FunctionTypeDefinition;
using isoline::component::binary::FutureType;
using isoline::component::binary::Implements;
using isoline::component::binary::LabeledType;
using isoline::component::binary::ListType;
using isoline::component::binary::MapType;
using isoline::component::binary::NameAttributes;
using isoline::component::binary::OptionType;
using isoline::component::binary::OwnType;
using isoline::component::binary::PrimitiveValueType;
using isoline::component::binary::RecordType;
using isoline::component::binary::ResourceTypeDefinition;
using isoline::component::binary::ResultType;
using isoline::component::binary::Sort;
using isoline::component::binary::SortIndex;
using isoline::component::binary::StreamType;
using isoline::component::binary::TupleType;
using isoline::component::binary::TypeBound;
using isoline::component::binary::TypeDefinition;
using isoline::component::binary::TypeIndex;
using isoline::component::binary::ValueTypeRef;
using isoline::component::binary::VariantCase;
using isoline::component::binary::VariantType;
using isoline::component::binary::testing::appendBytes;
using isoline::component::binary::testing::appendName;
using isoline::component::binary::testing::Bytes;
using isoline::component::binary::testing::ComponentBuilder;
using isoline::component::binary::testing::componentOf;
using isoline::component::binary::testing::modulePreamble;
using isoline::component::binary::testing::plainName;
using isoline::component::binary::testing::section;
using isoline::component::binary::testing::TypeScopeBuilder;
using isoline::component::types::TypeExtern;
using isoline::component::validate::exceededLimit;
using isoline::component::validate::specMessage;
using isoline::component::validate::validateComponent;
using isoline::component::validate::ValidatedComponent;
using isoline::component::validate::ValidationError;
using isoline::component::validate::ValidationErrorCode;
using isoline::component::validate::testing::CoreModuleValidator;

namespace
{
using Validated = std::expected<std::shared_ptr<ValidatedComponent const>, ValidationError>;

[[nodiscard]] Validated validated(ComponentPool pool,
                                  ComponentFeatureSet features = ComponentFeatureSet::defaults())
{
    auto coreModules = CoreModuleValidator {};
    return validateComponent(std::move(pool), features, ComponentLimits {}, coreModules);
}

/// The error validating @p pool reports; the validation must fail.
[[nodiscard]] ValidationError refusal(ComponentPool pool,
                                      ComponentFeatureSet features = ComponentFeatureSet::defaults())
{
    auto result = validated(std::move(pool), features);
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

/// The message validating @p pool refuses it with.
[[nodiscard]] std::string refusalText(ComponentPool pool,
                                      ComponentFeatureSet features = ComponentFeatureSet::defaults())
{
    return specMessage(refusal(std::move(pool), features));
}

/// Whether @p pool validates.
[[nodiscard]] bool accepted(ComponentPool pool,
                            ComponentFeatureSet features = ComponentFeatureSet::defaults())
{
    auto const result = validated(std::move(pool), features);
    if (!result)
        UNSCOPED_INFO(specMessage(result.error()));
    return result.has_value();
}

/// A component of one type definition.
[[nodiscard]] ComponentPool oneType(DefinedValueType type)
{
    auto builder = ComponentBuilder {};
    std::ignore = builder.type(TypeDefinition { .type = std::move(type) });
    return builder.pool();
}

[[nodiscard]] ValueTypeRef at(uint32_t index)
{
    return TypeIndex { .index = index };
}

[[nodiscard]] TypeDefinition defined(DefinedValueType type)
{
    return TypeDefinition { .type = std::move(type) };
}

[[nodiscard]] RecordType recordOf(std::vector<std::string> labels,
                                  ValueTypeRef type = PrimitiveValueType::U32)
{
    auto record = RecordType {};
    for (auto& label: labels)
        record.fields.push_back(LabeledType { .label = std::move(label), .type = type });
    return record;
}

[[nodiscard]] FunctionTypeDefinition functionOf(std::vector<LabeledType> params,
                                                std::optional<ValueTypeRef> result = std::nullopt,
                                                Asyncness asyncness = Asyncness::Sync)
{
    return FunctionTypeDefinition { .asyncness = asyncness, .params = std::move(params), .result = result };
}

/// The labels "f1" … "f<count>".
[[nodiscard]] std::vector<std::string> numbered(std::string_view prefix, uint32_t count)
{
    auto labels = std::vector<std::string> {};
    for (auto const index: std::views::iota(uint32_t { 1 }, count + 1))
        labels.push_back(std::format("{}{}", prefix, index));
    return labels;
}

/// Decodes @p bytes, which must decode, then validates them.
[[nodiscard]] Validated validatedBytes(Bytes const& bytes)
{
    auto pool = decodeComponent(bytes, ComponentFeatureSet::defaults(), ComponentLimits {});
    REQUIRE(pool.has_value());
    return validated(std::move(*pool));
}

/// A type section of @p count types, @p body their encodings.
[[nodiscard]] Bytes typeSection(uint8_t count, std::initializer_list<uint8_t> body)
{
    auto payload = Bytes { std::byte { count } };
    appendBytes(payload, body);
    return componentOf({ section(7, payload) });
}
} // namespace

TEST_CASE("Validator.wellFormedDefinedTypes")
{
    // test/validation/defined-types.wast:8-26 at the pin, transcribed.
    auto builder = ComponentBuilder {};
    for (auto const primitive: { PrimitiveValueType::Bool,
                                 PrimitiveValueType::U8,
                                 PrimitiveValueType::S8,
                                 PrimitiveValueType::U16,
                                 PrimitiveValueType::S16,
                                 PrimitiveValueType::U32,
                                 PrimitiveValueType::S32,
                                 PrimitiveValueType::U64,
                                 PrimitiveValueType::S64,
                                 PrimitiveValueType::F32,
                                 PrimitiveValueType::F64,
                                 PrimitiveValueType::Char,
                                 PrimitiveValueType::String })
        std::ignore = builder.type(defined(primitive));
    auto const emptyResult = builder.type(defined(ResultType {}));
    auto const record = builder.type(
        defined(RecordType { .fields = {
                                 LabeledType { .label = "x", .type = at(emptyResult) },
                                 LabeledType { .label = "y", .type = PrimitiveValueType::String },
                             } }));
    auto const variant = builder.type(defined(
        VariantType { .cases = { VariantCase { .label = "r", .type = at(record) },
                                 VariantCase { .label = "s", .type = PrimitiveValueType::String } } }));
    auto const errorResult =
        builder.type(defined(ResultType { .ok = at(variant), .error = PrimitiveValueType::U32 }));
    std::ignore = builder.type(defined(ResultType { .ok = at(variant), .error = std::nullopt }));
    std::ignore = builder.type(defined(ResultType { .ok = std::nullopt, .error = at(variant) }));
    auto const option = builder.type(defined(OptionType { .type = at(record) }));
    std::ignore = builder.type(TypeDefinition {
        .type = functionOf({ LabeledType { .label = "a", .type = at(errorResult) } }, at(option)) });
    auto const errorNumber = builder.type(defined(EnumType { .labels = { "a", "b", "e" } }));
    std::ignore = builder.type(defined(ListType { .element = at(errorNumber) }));
    auto const oflags = builder.type(defined(FlagsType { .labels = { "read", "write", "exclusive" } }));
    std::ignore =
        builder.type(defined(TupleType { .elements = { at(oflags), at(errorNumber), at(record) } }));

    auto const result = validated(builder.pool());
    REQUIRE(result.has_value());
    auto const& component = **result;
    CHECK(component.type.imports.empty());
    // Each definition is a type of its own, as wasm-tools' type ids are: the 13 defined primitives are
    // not the arena's inline ones, and nothing else was added.
    CHECK(component.types.valueTypeCount() == 14 + 13 + 11);
}

TEST_CASE("Validator.countRulesSuiteVectors")
{
    // test/binary/binary.wast:637-722 at the pin: each decodes, and validation refuses it.
    struct Vector
    {
        Bytes bytes;
        std::string_view text;
    };
    auto thirtyThree = Bytes { std::byte { 0x01 }, std::byte { 0x6E }, std::byte { 0x21 } };
    for (auto const& label: numbered("f", 33))
        appendName(thirtyThree, std::format("f{:02}", std::stoi(label.substr(1)) - 1));
    auto const vectors = std::vector<Vector> {
        { .bytes = typeSection(1, { 0x72, 0x00 }), .text = "record type must have at least one field" },
        { .bytes = typeSection(1, { 0x71, 0x00 }), .text = "variant type must have at least one case" },
        { .bytes = typeSection(1, { 0x6F, 0x00 }), .text = "tuple type must have at least one type" },
        { .bytes = typeSection(1, { 0x6E, 0x00 }), .text = "flags must have at least one entry" },
        { .bytes = typeSection(1, { 0x6D, 0x00 }), .text = "enum type must have at least one variant" },
        { .bytes = componentOf({ section(7, thirtyThree) }), .text = "cannot have more than 32 flags" },
        // binary.wast:723-741: a type index past the space, an own of a type that is no resource.
        { .bytes = typeSection(1, { 0x70, 0x05 }), .text = "unknown type 5: type index out of bounds" },
        { .bytes = typeSection(2, { 0x73, 0x69, 0x00 }), .text = "type index 0 is not a resource type" },
    };
    for (auto const& vector: vectors)
    {
        INFO(vector.text);
        auto const result = validatedBytes(vector.bytes);
        REQUIRE_FALSE(result.has_value());
        CHECK(specMessage(result.error()) == vector.text);
    }

    // test/validation/defined-types.wast:85-117: the same in the text suite's shapes.
    CHECK(refusalText(oneType(VariantType {})) == "variant type must have at least one case");
    CHECK(refusalText(oneType(EnumType {})) == "enum type must have at least one variant");
    CHECK(refusalText(oneType(RecordType {})) == "record type must have at least one field");
    CHECK(refusalText(oneType(FlagsType {})) == "flags must have at least one entry");
    CHECK(refusalText(oneType(TupleType {})) == "tuple type must have at least one type");
}

TEST_CASE("Validator.flagsBounds")
{
    CHECK(accepted(oneType(FlagsType { .labels = numbered("f", 32) })));
    auto const refused = refusal(oneType(FlagsType { .labels = numbered("f", 33) }));
    CHECK(refused.code == ValidationErrorCode::TooManyFlags);
    CHECK(specMessage(refused) == "cannot have more than 32 flags");
    CHECK(refused.position == DefinitionPosition { .scope = 0, .definition = 0 });
}

TEST_CASE("Validator.labels")
{
    CHECK(refusalText(oneType(recordOf({ "A b" }))) == "record field name `A b` is not in kebab case");
    CHECK(refusalText(oneType(recordOf({ "a", "A" })))
          == "record field name `A` conflicts with previous field name `a`");
    CHECK(refusalText(oneType(RecordType {})) == "record type must have at least one field");

    // test/validation/defined-types.wast:29-80, every label kind.
    CHECK(refusalText(oneType(recordOf({ "" }))) == "record field name cannot be empty");
    CHECK(refusalText(oneType(
              VariantType { .cases = { VariantCase { .label = "", .type = PrimitiveValueType::S32 } } }))
          == "variant case name cannot be empty");
    CHECK(refusalText(oneType(FlagsType { .labels = { "" } })) == "flag name cannot be empty");
    CHECK(refusalText(oneType(EnumType { .labels = { "" } })) == "enum tag name cannot be empty");
    auto function = ComponentBuilder {};
    std::ignore = function.type(TypeDefinition {
        .type = functionOf({ LabeledType { .label = "", .type = PrimitiveValueType::String } }) });
    CHECK(refusalText(function.pool()) == "function parameter name cannot be empty");

    CHECK(refusalText(oneType(recordOf({ "a-B-c-D", "A-b-C-d" })))
          == "record field name `A-b-C-d` conflicts with previous field name `a-B-c-D`");
    CHECK(refusalText(oneType(
              VariantType { .cases = { VariantCase { .label = "x", .type = PrimitiveValueType::S64 },
                                       VariantCase { .label = "X", .type = PrimitiveValueType::S64 } } }))
          == "variant case name `X` conflicts with previous case name `x`");
    CHECK(refusalText(oneType(FlagsType { .labels = { "x", "y", "X" } }))
          == "flag name `X` conflicts with previous flag name `x`");
    CHECK(refusalText(oneType(EnumType { .labels = { "x", "y", "X" } }))
          == "enum tag name `X` conflicts with previous tag name `x`");
    auto parameters = ComponentBuilder {};
    std::ignore = parameters.type(
        TypeDefinition { .type = functionOf({
                             LabeledType { .label = "foo", .type = PrimitiveValueType::String },
                             LabeledType { .label = "FOO", .type = PrimitiveValueType::U32 },
                         }) });
    CHECK(refusalText(parameters.pool())
          == "function parameter name `FOO` conflicts with previous parameter name `foo`");

    CHECK(refusalText(oneType(EnumType { .labels = { "NevEr" } }))
          == "enum tag name `NevEr` is not in kebab case");
    CHECK(refusalText(oneType(recordOf({ "GoNnA" }))) == "record field name `GoNnA` is not in kebab case");
    CHECK(refusalText(oneType(VariantType {
              .cases = { VariantCase { .label = "GIVe", .type = PrimitiveValueType::String } } }))
          == "variant case name `GIVe` is not in kebab case");

    // Kebab case as wasmparser defines it: one case per word, digits after the first letter, later
    // words may start with a digit, hyphens neither doubled nor trailing.
    for (auto const& good: { "a", "a1", "a-b", "ABC-def", "a-1", "x-1b", "a1-B2" })
    {
        INFO(good);
        CHECK(accepted(oneType(EnumType { .labels = { good } })));
    }
    for (auto const& bad: { "1a", "aB", "a--b", "a-", "-a", "a_b", "a b", "é" })
    {
        INFO(bad);
        CHECK(refusal(oneType(EnumType { .labels = { bad } })).code
              == ValidationErrorCode::LabelNotKebabCase);
    }
    // Strong uniqueness drops hyphens too: "ab" and "a-b" conflict.
    CHECK(refusalText(oneType(EnumType { .labels = { "ab", "a-b" } }))
          == "enum tag name `a-b` conflicts with previous tag name `ab`");
}

TEST_CASE("Validator.mapKeyTypes")
{
    auto const wasi = ComponentFeatureSet::wasi03();
    CHECK(refusalText(oneType(MapType { .key = PrimitiveValueType::F32, .value = PrimitiveValueType::U8 }),
                      wasi)
          == "invalid map key type");
    CHECK(accepted(oneType(MapType { .key = PrimitiveValueType::String, .value = PrimitiveValueType::U8 }),
                   wasi));

    // A key through a type index: a primitive's index is a key, a list's is not.
    auto keyed = ComponentBuilder {};
    auto const u64 = keyed.type(defined(PrimitiveValueType::U64));
    std::ignore = keyed.type(defined(MapType { .key = at(u64), .value = PrimitiveValueType::U8 }));
    CHECK(accepted(keyed.pool(), wasi));
    auto listed = ComponentBuilder {};
    auto const list = listed.type(defined(ListType { .element = PrimitiveValueType::U8 }));
    std::ignore = listed.type(defined(MapType { .key = at(list), .value = PrimitiveValueType::U8 }));
    CHECK(refusalText(listed.pool(), wasi) == "invalid map key type");

    // The value may hold no handle.
    auto handles = ComponentBuilder {};
    auto const resource = handles.resource();
    auto const own = handles.type(defined(OwnType { .resource = resource }));
    auto const wrapped = handles.type(defined(OptionType { .type = at(own) }));
    std::ignore = handles.type(defined(MapType { .key = PrimitiveValueType::U32, .value = at(wrapped) }));
    CHECK(refusalText(handles.pool(), wasi) == "map value type cannot contain a handle");

    // Without 🗺️ the map is refused in validation, naming the feature.
    auto const refused =
        refusal(oneType(MapType { .key = PrimitiveValueType::String, .value = PrimitiveValueType::U8 }));
    CHECK(refused.code == ValidationErrorCode::FeatureDisabled);
    CHECK(refused.disabled == ComponentFeature::Map);
    CHECK(specMessage(refused) == "Maps require the component model map feature");
}

TEST_CASE("Validator.ownNeedsResource")
{
    auto builder = ComponentBuilder {};
    std::ignore = builder.type(defined(PrimitiveValueType::U32));
    std::ignore = builder.type(defined(OwnType { .resource = 0 }));
    CHECK(refusalText(builder.pool()) == "type index 0 is not a resource type");

    auto borrowed = ComponentBuilder {};
    std::ignore = borrowed.type(defined(BorrowType { .resource = 3 }));
    CHECK(refusalText(borrowed.pool()) == "unknown type 3: type index out of bounds");

    auto good = ComponentBuilder {};
    auto const resource = good.resource();
    std::ignore = good.type(defined(OwnType { .resource = resource }));
    std::ignore = good.type(defined(BorrowType { .resource = resource }));
    CHECK(accepted(good.pool()));
}

TEST_CASE("Validator.gatesStillRefused")
{
    // Under every gate Isoline implements, 🔧 is still refused, and 📝 without its own gate (D9: wasi03()
    // leaves it off).
    auto const everything = ComponentFeatureSet::wasi03()
                                .with(ComponentFeature::MoreAsyncBuiltins)
                                .with(ComponentFeature::StackfulAsync)
                                .with(ComponentFeature::FixedLengthLists);
    CHECK(refusal(oneType(FixedListType { .element = PrimitiveValueType::U8, .length = 0 }), everything)
              .disabled
          == ComponentFeature::FixedLengthLists);
    CHECK(refusalText(oneType(ListType { .element = PrimitiveValueType::ErrorContext }), everything)
          == "`error-context` requires the component model error-context feature");
    CHECK(refusal(oneType(PrimitiveValueType::ErrorContext), everything).disabled
          == ComponentFeature::ErrorContext);
    // Without 🔀, stream, future and async function types are refused as in P11.
    CHECK(refusalText(oneType(StreamType { .element = PrimitiveValueType::U8 }))
          == "`stream` requires the component model async feature");
    CHECK(refusal(oneType(FutureType {})).disabled == ComponentFeature::Async);
    auto builder = ComponentBuilder {};
    std::ignore = builder.type(TypeDefinition { .type = functionOf({}, std::nullopt, Asyncness::Async) });
    CHECK(refusalText(builder.pool())
          == "async component functions require the component model async feature");
    CHECK(accepted(builder.pool(), ComponentFeatureSet::wasi03()));
}

TEST_CASE("Validator.functionTypes")
{
    auto builder = ComponentBuilder {};
    auto const resource = builder.resource();
    auto const borrow = builder.type(defined(BorrowType { .resource = resource }));
    auto const own = builder.type(defined(OwnType { .resource = resource }));
    std::ignore = builder.type(TypeDefinition {
        .type = functionOf({ LabeledType { .label = "self", .type = at(borrow) } }, at(own)) });
    CHECK(accepted(builder.pool()));

    // A result may hold no borrow, however deep.
    auto const list = builder.type(defined(ListType { .element = at(borrow) }));
    std::ignore = builder.type(TypeDefinition { .type = functionOf({}, at(list)) });
    CHECK(refusalText(builder.pool()) == "function result cannot contain a `borrow` type");

    // A function type is no defined type.
    auto misused = ComponentBuilder {};
    auto const function = misused.type(TypeDefinition { .type = functionOf({}) });
    std::ignore = misused.type(
        TypeDefinition { .type = functionOf({ LabeledType { .label = "t", .type = at(function) } }) });
    CHECK(refusalText(misused.pool()) == "type index 0 is not a defined type");
}

TEST_CASE("Validator.resources")
{
    // Only a component defines one; an instance type declares one by export instead.
    auto declarations = TypeScopeBuilder {};
    std::ignore = declarations.type(TypeDefinition {
        .type = ResourceTypeDefinition { .rep = CoreValueKind::I32, .destructor = std::nullopt } });
    auto inType = ComponentBuilder {};
    std::ignore = inType.instanceType(std::move(declarations));
    CHECK(refusalText(inType.pool()) == "resources can only be defined within a concrete component");

    auto const representation = [](CoreValueKind rep) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.type(
            TypeDefinition { .type = ResourceTypeDefinition { .rep = rep, .destructor = std::nullopt } });
        return builder.pool();
    };
    CHECK(refusalText(representation(CoreValueKind::F32))
          == "resources can only be represented by `i32` or `i64`");
    CHECK(refusalText(representation(CoreValueKind::F64))
          == "resources can only be represented by `i32` or `i64`");
    auto const wide = refusal(representation(CoreValueKind::I64));
    CHECK(wide.disabled == ComponentFeature::Memory64);
    CHECK(specMessage(wide) == "resources with `i64` require the `cm64` feature to be enabled");

    // A destructor names a core function of the component, of core type [rep] -> [].
    auto destroyed = ComponentBuilder {};
    std::ignore = destroyed.resource(0);
    CHECK(refusalText(destroyed.pool()) == "unknown core function 0: function index out of bounds");

    // `(sub resource)` exports of an instance type mint fresh resources, usable by own.
    auto exported = TypeScopeBuilder {};
    auto const resource = exported.exportItem(
        "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    std::ignore = exported.type(defined(OwnType { .resource = resource }));
    auto component = ComponentBuilder {};
    std::ignore = component.instanceType(std::move(exported));
    CHECK(accepted(component.pool()));
}

TEST_CASE("Validator.externDeclarations")
{
    auto builder = ComponentBuilder {};
    auto const function = builder.type(TypeDefinition { .type = functionOf({}) });
    auto const record = builder.type(defined(recordOf({ "a" })));
    std::ignore = builder.import("f", ExternDesc { .sort = Sort::Func, .index = function });
    std::ignore = builder.import("t", ExternDesc { .sort = Sort::Type, .index = record });
    auto const result = validated(builder.pool());
    REQUIRE(result.has_value());
    auto const& imports = (*result)->type.imports;
    REQUIRE(imports.size() == 2);
    CHECK(imports[0].name == "f");
    CHECK(std::holds_alternative<isoline::component::types::FunctionTypeId>(imports[0].type));
    REQUIRE(std::holds_alternative<TypeExtern>(imports[1].type));
    CHECK(std::holds_alternative<isoline::component::types::TypeId>(
        std::get<TypeExtern>(imports[1].type).type));

    // Each sort names a type of its kind.
    auto const mismatch = [&](Sort sort) {
        auto wrong = ComponentBuilder {};
        std::ignore = wrong.type(defined(recordOf({ "a" })));
        std::ignore = wrong.import("x", ExternDesc { .sort = sort, .index = 0 });
        return refusalText(wrong.pool());
    };
    CHECK(mismatch(Sort::Func) == "type index 0 is not a function type");
    CHECK(mismatch(Sort::Instance) == "type index 0 is not an instance type");
    CHECK(mismatch(Sort::Component) == "type index 0 is not a component type");
    auto outOfBounds = ComponentBuilder {};
    std::ignore = outOfBounds.import("a", ExternDesc { .sort = Sort::Func, .index = 100 });
    CHECK(refusalText(outOfBounds.pool()) == "unknown type 100: type index out of bounds");

    // A type import adds an index of its own.
    auto bound = ComponentBuilder {};
    auto const resource =
        bound.import("r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    std::ignore = bound.type(defined(OwnType { .resource = resource }));
    CHECK(accepted(bound.pool()));

    // The attributes' gates are validation's: implements under its feature only.
    auto attributed = ComponentBuilder {};
    auto declarations = TypeScopeBuilder {};
    auto const instance = attributed.instanceType(std::move(declarations));
    std::ignore = attributed.definition(isoline::component::binary::ImportDefinition {
        .name = NameAttributes { .name = "x", .attributes = { Implements { .interfaceName = "ns:p/i" } } },
        .type = ExternDesc { .sort = Sort::Instance, .index = instance } });
    CHECK(accepted(attributed.pool(), ComponentFeatureSet::defaults().with(ComponentFeature::Implements)));
    auto const refused = refusal(attributed.pool());
    CHECK(refused.disabled == ComponentFeature::Implements);
    CHECK(specMessage(refused) == "the `cm-implements` feature is not active");
}

TEST_CASE("Validator.gatesOfDefinitions")
{
    // A definition's gated forms are refused where wasm-tools refuses them, before its other rules.
    auto gated = ComponentBuilder {};
    std::ignore = gated.canon(CanonDefinition {
        .builtin = CanonBuiltin::TaskReturn, .immediates = {}, .options = {}, .result = std::nullopt });
    CHECK(specMessage(refusal(gated.pool())) == "`task.return` requires the component model async feature");
    auto asyncOption = ComponentBuilder {};
    auto const function = asyncOption.type(TypeDefinition { .type = functionOf({}) });
    std::ignore = asyncOption.import("f", ExternDesc { .sort = Sort::Func, .index = function });
    std::ignore = asyncOption.canonLower(0, { CanonOption { .kind = CanonOptionKind::Async, .index = 0 } });
    CHECK(specMessage(refusal(asyncOption.pool()))
          == "canonical option `async` requires the component model async feature");

    // An item of 🪙's value sort is refused wherever it appears.
    auto value = ComponentBuilder {};
    std::ignore = value.exportItem("v", Sort::Value, 0);
    CHECK(refusal(value.pool(), ComponentFeatureSet::wasi03().with(ComponentFeature::Values)).disabled
          == ComponentFeature::Values);
    auto aliased = ComponentBuilder {};
    std::ignore = aliased.aliasExport(0, "v", Sort::Value);
    CHECK(refusal(aliased.pool()).disabled == ComponentFeature::Values);
    auto instance = ComponentBuilder {};
    std::ignore = instance.inlineInstance({ { "v", SortIndex { .sort = Sort::Value, .index = 0 } } });
    CHECK(refusal(instance.pool()).disabled == ComponentFeature::Values);
    auto argument = ComponentBuilder {};
    std::ignore = argument.nested(ComponentBuilder {});
    std::ignore = argument.instantiate(0, { { "v", SortIndex { .sort = Sort::Value, .index = 0 } } });
    CHECK(refusal(argument.pool()).disabled == ComponentFeature::Values);
}

TEST_CASE("Validator.coreModules")
{
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(modulePreamble());
    auto nested = ComponentBuilder {};
    std::ignore = nested.coreModule(modulePreamble());
    std::ignore = builder.nested(std::move(nested));
    auto coreModules = CoreModuleValidator {};
    auto const result =
        validateComponent(builder.pool(), ComponentFeatureSet::defaults(), ComponentLimits {}, coreModules);
    REQUIRE(result.has_value());
    CHECK(coreModules.calls() == 2);
    CHECK((*result)->coreModules.size() == 2);
    // Only their types are kept: the validated modules are not held for the component's life.
    for (auto const& shape: (*result)->coreModules)
        CHECK(shape.module == nullptr);

    // A module the core validator refuses names its ordinal.
    auto broken = modulePreamble();
    appendBytes(broken, { 0x01, 0x05, 0x01 });
    auto refusedBuilder = ComponentBuilder {};
    std::ignore = refusedBuilder.coreModule(modulePreamble());
    std::ignore = refusedBuilder.coreModule(broken);
    auto const refused = refusal(refusedBuilder.pool());
    CHECK(refused.code == ValidationErrorCode::CoreModuleRefused);
    REQUIRE(refused.coreModule.has_value());
    CHECK(refused.coreModule->ordinal == 1);
    // Its message is the core error's own, as wasmparser reports an embedded module's error.
    REQUIRE(std::holds_alternative<isoline::binary::DecodeError>(refused.coreModule->error));
    CHECK(specMessage(refused)
          == isoline::binary::specMessage(std::get<isoline::binary::DecodeError>(refused.coreModule->error)));
    CHECK(specMessage(refused) != "invalid core module 1");
}

TEST_CASE("Validator.deferredBodyOnlyOfAnOtherwiseValidModule")
{
    // A body's refusal is deferred only for a module whose other rules hold: one that also exports a
    // function it does not have is refused for the export, never read for its type.
    auto module = modulePreamble();
    appendBytes(module, { 0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f }); // type 0: [] -> [i32]
    appendBytes(module, { 0x03, 0x02, 0x01, 0x00 });                   // function 0 of type 0
    appendBytes(module, { 0x07, 0x05, 0x01, 0x01, 0x66, 0x00, 0x63 }); // export "f" (func 99)
    appendBytes(module, { 0x0a, 0x04, 0x01, 0x02, 0x00, 0x0b });       // its body returns nothing
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(module);
    auto const refused = refusal(builder.pool());
    CHECK(refused.code == ValidationErrorCode::CoreModuleRefused);
    CHECK(specMessage(refused).starts_with("unknown function"));
}

TEST_CASE("Validator.typeNestingTooDeep")
{
    // tests/cli/component-model/very-nested.wast of wasm-tools 1.263.0, its depth vectors transcribed.
    // A list chain of @p lists levels over u32, then a function taking it for Tail::Function.
    enum class Tail : uint8_t
    {
        None,
        Function,
    };
    auto const listChain = [](uint32_t lists, Tail tail) {
        auto builder = ComponentBuilder {};
        auto previous = builder.type(defined(PrimitiveValueType::U32));
        for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, lists))
            previous = builder.type(defined(ListType { .element = at(previous) }));
        if (tail == Tail::Function)
            std::ignore = builder.type(TypeDefinition {
                .type = functionOf({ LabeledType { .label = "x", .type = at(previous) } }) });
        return builder.pool();
    };
    auto const deep = refusal(listChain(100, Tail::None));
    CHECK(specMessage(deep) == "type nesting is too deep");
    CHECK(exceededLimit(deep) == ComponentLimit::TypeDepth);
    CHECK(deep.position.definition == 100);
    CHECK(accepted(listChain(99, Tail::None)));
    CHECK(specMessage(refusal(listChain(99, Tail::Function))) == "type nesting is too deep");
    CHECK(accepted(listChain(98, Tail::Function)));

    // Instance and component types: each level one deeper, through an outer alias of the previous.
    auto const scopeChain = [](uint32_t levels, Sort sort) {
        auto builder = ComponentBuilder {};
        auto const add = [&](TypeScopeBuilder scope) {
            return sort == Sort::Instance ? builder.instanceType(std::move(scope))
                                          : builder.componentType(std::move(scope));
        };
        auto first = TypeScopeBuilder {};
        auto const function = first.type(TypeDefinition { .type = functionOf({}) });
        std::ignore = first.exportItem("f", ExternDesc { .sort = Sort::Func, .index = function });
        auto previous = add(std::move(first));
        for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 1 }, levels + 1))
        {
            auto scope = TypeScopeBuilder {};
            auto const inner = scope.aliasOuter(Sort::Type, 1, previous);
            std::ignore = scope.exportItem("i", ExternDesc { .sort = sort, .index = inner });
            previous = add(std::move(scope));
        }
        return builder.pool();
    };
    for (auto const sort: { Sort::Instance, Sort::Component })
    {
        CHECK(specMessage(refusal(scopeChain(99, sort))) == "type nesting is too deep");
        CHECK(accepted(scopeChain(98, sort)));
        CHECK(specMessage(refusal(scopeChain(130, sort))) == "type nesting is too deep");
    }
}

TEST_CASE("TypeArena.effectiveTypeSizeCapped")
{
    // very-nested.wast:1569-1688: component types importing ten of the previous each, 10^k large.
    // Refused within the type definitions, before its instantiation.
    {
        auto builder = ComponentBuilder {};
        auto previous = builder.componentType(TypeScopeBuilder {});
        for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 1 }, uint32_t { 10 }))
        {
            auto scope = TypeScopeBuilder {};
            auto const inner = scope.aliasOuter(Sort::Type, 1, previous);
            for (auto const& name: numbered("i", 10))
                std::ignore = scope.import(name, ExternDesc { .sort = Sort::Component, .index = inner });
            previous = builder.componentType(std::move(scope));
        }
        auto const refused = refusal(builder.pool());
        CHECK(specMessage(refused) == "effective type size exceeds the limit of 1000000");
        CHECK(exceededLimit(refused) == ComponentLimit::TypeSize);
        // $m6's ninth import (after its alias) reaches 1 + 9 x 111'111 = 1'000'000.
        CHECK(refused.position.definition == 9);
    }

    // very-nested.wast:2522-2568: $t16 of size 655'359 aliased into a nested component once is
    // accepted; twice exceeds that component's budget.
    auto const doubled = [](uint32_t aliases) {
        auto builder = ComponentBuilder {};
        auto previous = builder.type(
            defined(TupleType { .elements = std::vector<ValueTypeRef>(8, PrimitiveValueType::U32) }));
        for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 1 }, uint32_t { 17 }))
            previous = builder.type(defined(TupleType { .elements = { at(previous), at(previous) } }));
        auto nested = ComponentBuilder {};
        for ([[maybe_unused]] auto const alias: std::views::iota(uint32_t { 0 }, aliases))
            std::ignore = nested.aliasOuter(Sort::Type, 1, previous);
        std::ignore = builder.nested(std::move(nested));
        return builder.pool();
    };
    CHECK(accepted(doubled(1)));
    auto const twice = refusal(doubled(2));
    CHECK(specMessage(twice) == "effective type size exceeds the limit of 1000000");
    CHECK(twice.position == DefinitionPosition { .scope = 1, .definition = 1 });
}

TEST_CASE("TypeArena.doublingChainBounded")
{
    // 1'000 levels of t_i = record { a_i: t_{i-1}, b_i: t_{i-1} }: sizes 2^(i+1) - 1, refused at level
    // 19, the first at 1'000'000 or more, in time linear in the levels read.
    auto builder = ComponentBuilder {};
    auto previous = builder.type(defined(PrimitiveValueType::U32));
    for (auto const level: std::views::iota(uint32_t { 1 }, uint32_t { 1'001 }))
        previous = builder.type(defined(RecordType {
            .fields = { LabeledType { .label = std::format("a{}", level), .type = at(previous) },
                        LabeledType { .label = std::format("b{}", level), .type = at(previous) } } }));
    auto const refused = refusal(builder.pool());
    CHECK(exceededLimit(refused) == ComponentLimit::TypeSize);
    CHECK(refused.position.definition == 19);
}

TEST_CASE("Validator.hostileTypeGraphs")
{
    // A wide record: 100'000 fields, all distinct, accepted; one more that repeats the first, refused.
    auto labels = numbered("f", 100'000);
    CHECK(accepted(oneType(recordOf(labels))));
    labels.emplace_back("F1");
    CHECK(refusalText(oneType(recordOf(labels)))
          == "record field name `F1` conflicts with previous field name `f1`");

    // Huge indices and counts name what is not there, never read past the space.
    CHECK(refusalText(oneType(ListType { .element = at(0xFFFF'FFFFU) }))
          == "unknown type 4294967295: type index out of bounds");
    auto outer = ComponentBuilder {};
    std::ignore = outer.aliasOuter(Sort::Type, 0xFFFF'FFFFU, 0);
    CHECK(refusalText(outer.pool()) == "invalid outer alias count of 4294967295");
    auto outerIndex = ComponentBuilder {};
    std::ignore = outerIndex.aliasOuter(Sort::Type, 0, 7);
    CHECK(refusalText(outerIndex.pool()) == "unknown type 7: type index out of bounds");

    // The type index space is capped at maxTypes.
    auto builder = ComponentBuilder {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 5))
        std::ignore = builder.type(defined(PrimitiveValueType::U8));
    auto limits = ComponentLimits {};
    limits.maxTypes = 4;
    auto coreModules = CoreModuleValidator {};
    auto const capped =
        validateComponent(builder.pool(), ComponentFeatureSet::defaults(), limits, coreModules);
    REQUIRE_FALSE(capped.has_value());
    CHECK(specMessage(capped.error()) == "types count exceeds limit of 4");
}

TEST_CASE("Validator.outerAliases")
{
    // An outer alias reaches its target scope's index space, and adds an index here.
    auto builder = ComponentBuilder {};
    auto const record = builder.type(defined(recordOf({ "a" })));
    auto declarations = TypeScopeBuilder {};
    auto const inner = declarations.aliasOuter(Sort::Type, 1, record);
    std::ignore = declarations.exportItem("t", ExternDesc { .sort = Sort::Type, .index = inner });
    std::ignore = builder.instanceType(std::move(declarations));
    CHECK(accepted(builder.pool()));

    // A count past the scopes open is refused; so is an index past the target's space.
    auto tooFar = TypeScopeBuilder {};
    std::ignore = tooFar.aliasOuter(Sort::Type, 2, 0);
    auto far = ComponentBuilder {};
    std::ignore = far.instanceType(std::move(tooFar));
    CHECK(refusalText(far.pool()) == "invalid outer alias count of 2");

    // A component, core module and core type are aliased from an enclosing scope's spaces too.
    auto component = ComponentBuilder {};
    std::ignore = component.aliasOuter(Sort::Component, 0, 0);
    CHECK(specMessage(refusal(component.pool())) == "unknown component 0: component index out of bounds");
    auto outerItems = ComponentBuilder {};
    std::ignore = outerItems.coreModule(modulePreamble());
    std::ignore = outerItems.coreType(
        isoline::component::binary::CoreTypeDefinition { .type = isoline::binary::FuncType {} });
    std::ignore = outerItems.nested(ComponentBuilder {});
    auto inside = ComponentBuilder {};
    std::ignore = inside.aliasOuter(Sort::CoreModule, 1, 0);
    std::ignore = inside.aliasOuter(Sort::CoreType, 1, 0);
    std::ignore = inside.aliasOuter(Sort::Component, 1, 0);
    std::ignore = outerItems.nested(std::move(inside));
    CHECK(accepted(outerItems.pool()));
    auto missingModule = ComponentBuilder {};
    std::ignore = missingModule.aliasOuter(Sort::CoreModule, 0, 3);
    CHECK(refusalText(missingModule.pool()) == "unknown module 3: module index out of bounds");
}

TEST_CASE("Validator.gatesRefusedAtValidation")
{
    // Task 4's stage audit: every gate wasmparser checks in its validator, not its reader, decodes
    // without its feature and is refused here, naming it.
    struct Vector
    {
        std::string_view text;
        Bytes bytes;
        ComponentFeature disabled;
    };
    auto const oneOf = [](uint8_t id, std::initializer_list<uint8_t> element) {
        auto payload = Bytes { std::byte { 0x01 } };
        appendBytes(payload, element);
        return componentOf({ section(id, payload) });
    };
    auto valueExport = Bytes { std::byte { 0x01 } };
    appendBytes(valueExport, plainName("v"));
    appendBytes(valueExport, { 0x02, 0x00, 0x00 });
    auto valueAlias =
        Bytes { std::byte { 0x01 }, std::byte { 0x02 }, std::byte { 0x00 }, std::byte { 0x00 } };
    appendName(valueAlias, "v");
    auto const vectors = std::vector<Vector> {
        { .text = "Maps require the component model map feature",
          .bytes = oneOf(7, { 0x63, 0x73, 0x79 }),
          .disabled = ComponentFeature::Map },
        { .text = "async component functions require the component model async feature",
          .bytes = oneOf(7, { 0x43, 0x00, 0x01, 0x00 }),
          .disabled = ComponentFeature::Async },
        { .text = "`stream` requires the component model async feature",
          .bytes = oneOf(7, { 0x66, 0x01, 0x7D }),
          .disabled = ComponentFeature::Async },
        { .text = "Fixed-length lists require the component model fixed-length lists feature",
          .bytes = oneOf(7, { 0x67, 0x7D, 0x00 }),
          .disabled = ComponentFeature::FixedLengthLists },
        { .text = "`error-context` requires the component model error-context feature",
          .bytes = oneOf(7, { 0x70, 0x64 }),
          .disabled = ComponentFeature::ErrorContext },
        { .text = "`backpressure.inc` requires the component model async feature",
          .bytes = oneOf(8, { 0x24 }),
          .disabled = ComponentFeature::Async },
        { .text = "support for component model `value`s is not enabled",
          .bytes = componentOf({ section(11, valueExport) }),
          .disabled = ComponentFeature::Values },
        { .text = "support for component model `value`s is not enabled",
          .bytes = componentOf({ section(6, valueAlias) }),
          .disabled = ComponentFeature::Values },
    };
    for (auto const& vector: vectors)
    {
        INFO(vector.text);
        auto const result = validatedBytes(vector.bytes);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ValidationErrorCode::FeatureDisabled);
        CHECK(result.error().disabled == vector.disabled);
        CHECK(specMessage(result.error()) == vector.text);
    }

    // A name's attributes are gated here too (Validator.externDeclarations).
}

TEST_CASE("Validator.canonRefusalsAreWasmToolsTexts")
{
    // Each gated built-in is refused in wasm-tools' words for its gate, the gate its row names.
    for (auto const& row: isoline::component::binary::CanonBuiltinTable)
    {
        if (!row.gate)
            continue;
        INFO(row.text);
        auto builder = ComponentBuilder {};
        std::ignore = builder.canon(CanonDefinition {
            .builtin = row.builtin, .immediates = {}, .options = {}, .result = std::nullopt });
        auto const refused = refusal(builder.pool());
        CHECK(refused.disabled == row.gate);
        auto const expected = std::ranges::find(isoline::component::validate::CanonRefusalTable,
                                                row.builtin,
                                                &isoline::component::validate::CanonRefusalRow::builtin);
        REQUIRE(expected != isoline::component::validate::CanonRefusalTable.end());
        CHECK(specMessage(refused) == expected->text);
    }
    auto const textOf = [](CanonBuiltin builtin) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.canon(
            CanonDefinition { .builtin = builtin, .immediates = {}, .options = {}, .result = std::nullopt });
        return refusalText(builder.pool());
    };
    CHECK(textOf(CanonBuiltin::ErrorContextNew)
          == "`error-context.new` requires the component model error-context feature");
    CHECK(textOf(CanonBuiltin::ThreadIndex)
          == "`thread.index` requires the component model threading feature");
    CHECK(textOf(CanonBuiltin::StreamForward)
          == "`stream.forward` requires the component model forward feature");
    CHECK(textOf(CanonBuiltin::ThreadAvailableParallelism)
          == "`thread.available_parallelism` requires the shared-everything-threads proposal");
    // A callback is no gated form (check_options gates `async` only): without `async` it is refused by
    // its own rule, after the options are read (component.rs:2829-2831).
    auto callback = ComponentBuilder {};
    auto const function = callback.type(TypeDefinition { .type = functionOf({}) });
    std::ignore = callback.import("f", ExternDesc { .sort = Sort::Func, .index = function });
    std::ignore = callback.canonLower(0, { CanonOption { .kind = CanonOptionKind::Callback, .index = 0 } });
    auto const refusedCallback = refusal(callback.pool());
    CHECK(refusedCallback.code == ValidationErrorCode::CallbackWithoutAsync);
    CHECK_FALSE(refusedCallback.disabled.has_value());
    CHECK(specMessage(refusedCallback) == "cannot specify callback without async");
}

TEST_CASE("Validator.externNames")
{
    // validate_extern's name rules, in wasm-tools 1.263.0's words (measured with `wasm-tools validate`
    // where the suites have no vector).
    auto const importing = [](std::vector<std::string> names) {
        auto builder = ComponentBuilder {};
        auto const function = builder.type(TypeDefinition { .type = functionOf({}) });
        for (auto& name: names)
            std::ignore =
                builder.import(std::move(name), ExternDesc { .sort = Sort::Func, .index = function });
        return builder.pool();
    };
    CHECK(accepted(
        importing({ "a", "b-c", "d1", "XY", "wasi:cli/run@0.2.0", "wasi:cli/run", "ns:p/i@1.0.0-rc.1+b" })));
    struct Vector
    {
        std::string_view name;
        std::string_view message;
    };
    for (auto const& [name, message]: std::vector<Vector> {
             { .name = "A b",
               .message = "import name `A b` is not a valid extern name\n`A b` is not in kebab case" },
             { .name = "", .message = "import name `` is not a valid extern name\n`` is not in kebab case" },
             { .name = "a:B/c",
               .message = "import name `a:B/c` is not a valid extern name\n"
                          "character `B` is not lowercase in package name/namespace" },
             { .name = "a:b/c/d",
               .message =
                   "import name `a:b/c/d` is not a valid extern name\ntrailing characters found: `/d`" },
             { .name = "a:b/c@0.3",
               .message =
                   "import name `a:b/c@0.3` is not valid\n"
                   "invalid interface version: unexpected end of input while parsing minor version number" },
             { .name = "[method]r.f",
               .message =
                   "import name `[method]r.f` is not valid\nfunction should have at least one argument" },
             { .name = "[static]r.f",
               .message = "import name `[static]r.f` is not valid\nstatic resource name is not known in this "
                          "context" },
             { .name = "[get]a",
               .message = "import name `[get]a` is not a valid extern name\n"
                          "`[get]` and `[set]` names require the component model accessors feature" },
         })
    {
        INFO(name);
        CHECK(refusalText(importing({ std::string { name } })) == message);
    }
    auto const accessor = refusal(importing({ "[set]a" }));
    CHECK(accessor.code == ValidationErrorCode::InvalidExternName);
    CHECK(accessor.disabled == ComponentFeature::GettersSetters);

    // Strong uniqueness, among the imports (naming.wast; names.rs's vectors).
    auto const duplicate = refusal(importing({ "a-b", "AB" }));
    CHECK(specMessage(duplicate) == "import name `AB` conflicts with previous name `a-b`");
    CHECK(duplicate.position.definition == 2);
    CHECK(refusalText(importing({ "a:b/c", "a:b/C" }))
          == "import name `a:b/C` conflicts with previous name `a:b/c`");
    CHECK(accepted(importing({ "a:b/c@1.0.0", "a:b/c@2.0.0", "a:b/c" })));

    // Imports and exports are named apart: a component type may import and export "a".
    auto declarations = TypeScopeBuilder {};
    auto const function = declarations.type(TypeDefinition { .type = functionOf({}) });
    std::ignore = declarations.import("a", ExternDesc { .sort = Sort::Func, .index = function });
    std::ignore = declarations.exportItem("a", ExternDesc { .sort = Sort::Func, .index = function });
    auto both = ComponentBuilder {};
    std::ignore = both.componentType(std::move(declarations));
    CHECK(accepted(both.pool()));
    auto twice = TypeScopeBuilder {};
    auto const twiceFunction = twice.type(TypeDefinition { .type = functionOf({}) });
    std::ignore = twice.exportItem("a", ExternDesc { .sort = Sort::Func, .index = twiceFunction });
    std::ignore = twice.exportItem("A", ExternDesc { .sort = Sort::Func, .index = twiceFunction });
    auto exported = ComponentBuilder {};
    std::ignore = exported.instanceType(std::move(twice));
    CHECK(refusalText(exported.pool()) == "export name `A` conflicts with previous name `a`");
}

TEST_CASE("Validator.implements")
{
    // implements.wast's vectors (wasm-tools 1.263.0 tests/cli/component-model/implements.wast:35-99).
    auto const features = ComponentFeatureSet::defaults().with(ComponentFeature::Implements);
    auto const implementing = [](std::vector<std::pair<std::string, std::string>> names,
                                 Sort sort = Sort::Instance) {
        auto builder = ComponentBuilder {};
        auto const type = sort == Sort::Instance ? builder.instanceType(TypeScopeBuilder {})
                                                 : builder.type(TypeDefinition { .type = functionOf({}) });
        for (auto& [name, interface]: names)
        {
            auto attributes = std::vector<isoline::component::binary::Attribute> {};
            if (!interface.empty() || name == "empty")
                attributes.emplace_back(Implements { .interfaceName = interface });
            std::ignore = builder.definition(isoline::component::binary::ImportDefinition {
                .name = NameAttributes { .name = name == "empty" ? "a" : name,
                                         .attributes = std::move(attributes) },
                .type = ExternDesc { .sort = sort, .index = type } });
        }
        return builder.pool();
    };
    CHECK(accepted(
        implementing({ { "a", "a:b/c" }, { "b", "a:b/c" }, { "c", "a:b/c@1.0.0" }, { "a:b/c", "" } }),
        features));
    CHECK(refusalText(implementing({ { "a", "not-valid" } }), features)
          == "name `not-valid` must be an interface");
    CHECK(refusalText(implementing({ { "empty", "" } }), features)
          == "`` is not a valid name\n`` is not in kebab case");
    CHECK(refusalText(implementing({ { "a", "a:b/c" }, { "a", "a:b/c" } }), features)
          == "import name `a` conflicts with previous name `a`");
    CHECK(refusalText(implementing({ { "a", "" }, { "a", "a:b/c" } }), features)
          == "import name `a` conflicts with previous name `a`");
    CHECK(refusalText(implementing({ { "a", "a:b/c" } }, Sort::Func), features)
          == "only instances can have an `implements`");
    CHECK(refusalText(implementing({ { "a1:b/c", "a2:b/c" } }), features)
          == "name `a1:b/c` is not valid with `implements`");
    CHECK(refusalText(implementing({ { "a", "a:b/c@0.3" } }), features)
          == "invalid interface version: unexpected end of input while parsing minor version number");
    // The grammar comes before every attribute, the version after them.
    CHECK(refusalText(implementing({ { "A b", "a:b/c" } }))
          == "import name `A b` is not a valid extern name\n`A b` is not in kebab case");
    auto const gatedFirst = refusal(implementing({ { "a:b/c@0.3", "a:b/c" } }));
    CHECK(gatedFirst.disabled == ComponentFeature::Implements);
}

TEST_CASE("Validator.attributeGateOrder")
{
    // wasm-tools gates a name's attributes in its own order, the version suffix before implements before
    // the external id (validate_extern, component.rs:4721-4790), whatever their encoded order: with
    // neither feature, a name encoding implements first reports the suffix's gate.
    auto const attributes = std::vector<isoline::component::binary::Attribute> {
        Implements { .interfaceName = "a:b/c" }, isoline::component::binary::VersionSuffix { .suffix = ".1" }
    };
    auto importing = ComponentBuilder {};
    auto const instance = importing.instanceType(TypeScopeBuilder {});
    std::ignore = importing.definition(isoline::component::binary::ImportDefinition {
        .name = NameAttributes { .name = "a", .attributes = attributes },
        .type = ExternDesc { .sort = Sort::Instance, .index = instance } });
    auto const imported = refusal(importing.pool());
    CHECK(imported.disabled == ComponentFeature::CanonicalInterfaceNames);
    CHECK(specMessage(imported) == "the `cm-canon-names` feature is not active");

    // So for an export definition, whose gates are checked before Task 7 validates it.
    auto exporting = ComponentBuilder {};
    auto const exportedType = exporting.instanceType(TypeScopeBuilder {});
    auto const exportedInstance =
        exporting.import("i", ExternDesc { .sort = Sort::Instance, .index = exportedType });
    std::ignore = exporting.definition(isoline::component::binary::ExportDefinition {
        .name = NameAttributes { .name = "a", .attributes = attributes },
        .item = SortIndex { .sort = Sort::Instance, .index = exportedInstance },
        .type = std::nullopt });
    CHECK(refusal(exporting.pool()).disabled == ComponentFeature::CanonicalInterfaceNames);

    // A name with an external id alone, decoded from bytes. wasm-tools has no feature of its own for
    // it: its reader admits the attributed form under cm-implements or cm-canon-names
    // (readers/component/imports.rs:183), and its validator gates the external id on cm-implements
    // (validator/component.rs:4785-4790).
    auto import = Bytes { std::byte { 0x01 }, std::byte { 0x02 } };
    appendName(import, "a");
    appendBytes(import, { 0x01, 0x02 });
    appendName(import, "x");
    appendBytes(import, { 0x05, 0x00 });
    auto const bytes = componentOf(
        { section(7, { std::byte { 0x01 }, std::byte { 0x42 }, std::byte { 0x00 } }), section(10, import) });
    auto const implementing = ComponentFeatureSet::defaults().with(ComponentFeature::Implements);
    auto implemented = decodeComponent(bytes, implementing, ComponentLimits {});
    REQUIRE(implemented.has_value());
    CHECK(accepted(std::move(*implemented), implementing));
    // Under cm-canon-names alone the reader admits the form, and the validator refuses the external id.
    auto const canonical = ComponentFeatureSet::defaults().with(ComponentFeature::CanonicalInterfaceNames);
    auto named = decodeComponent(bytes, canonical, ComponentLimits {});
    REQUIRE(named.has_value());
    auto const identified = refusal(std::move(*named), canonical);
    CHECK(identified.disabled == ComponentFeature::Implements);
    CHECK(specMessage(identified) == "the `cm-implements` feature is not active");
    // Under neither, the reader refuses the attributed form itself.
    auto const unread = decodeComponent(bytes, ComponentFeatureSet::defaults(), ComponentLimits {});
    REQUIRE_FALSE(unread.has_value());
    CHECK(unread.error().code == isoline::component::binary::DecodeErrorCode::FeatureDisabled);
    CHECK(unread.error().disabled == ComponentFeature::Implements);
}

namespace
{

/// The error validating @p pool under @p limits reports; the validation must fail.
[[nodiscard]] ValidationError refusalUnder(ComponentPool pool, ComponentLimits const& limits)
{
    auto coreModules = CoreModuleValidator {};
    auto result = validateComponent(std::move(pool), ComponentFeatureSet::defaults(), limits, coreModules);
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

/// A list chain of @p lists levels over u32 in @p builder; its last type's index.
uint32_t listChainIn(ComponentBuilder& builder, uint32_t lists)
{
    auto previous = builder.type(defined(PrimitiveValueType::U32));
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, lists))
        previous = builder.type(defined(ListType { .element = at(previous) }));
    return previous;
}

/// An instance type exporting a `(sub resource)` `r` and a function taking an own of it.
TypeScopeBuilder definingAResource()
{
    auto scope = TypeScopeBuilder {};
    auto const resource =
        scope.exportItem("r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    auto const handle = scope.type(defined(OwnType { .resource = resource }));
    auto const function = scope.type(
        TypeDefinition { .type = functionOf({ LabeledType { .label = "x", .type = at(handle) } }) });
    std::ignore = scope.exportItem("f", ExternDesc { .sort = Sort::Func, .index = function });
    return scope;
}

} // namespace

TEST_CASE("Validator.outerAliasResource")
{
    // alias_type (component.rs:3909-3971): a type crossing into a component may not refer to a resource
    // defined outside it, transitively; wasm-tools' resources.wast and very-nested.wast's shapes.
    auto const crossing = [](auto define) {
        auto builder = ComponentBuilder {};
        auto const type = define(builder);
        auto nested = ComponentBuilder {};
        std::ignore = nested.aliasOuter(Sort::Type, 1, type);
        std::ignore = builder.nested(std::move(nested));
        return builder.pool();
    };
    auto const refused =
        "cannot alias outer type which transitively refers to resources not defined in the current "
        "component";
    // (component (type $r (resource (rep i32))) (component (alias outer 1 $r (type))))
    CHECK(refusalText(crossing([](ComponentBuilder& builder) { return builder.resource(); })) == refused);
    CHECK(refusalText(crossing([](ComponentBuilder& builder) {
              auto const resource = builder.resource();
              auto const own = builder.type(defined(OwnType { .resource = resource }));
              return builder.type(defined(ListType { .element = at(own) }));
          }))
          == refused);
    CHECK(refusalText(crossing([](ComponentBuilder& builder) {
              auto const resource = builder.resource();
              auto const own = builder.type(defined(OwnType { .resource = resource }));
              return builder.type(
                  TypeDefinition { .type = functionOf({ LabeledType { .label = "r", .type = at(own) } }) });
          }))
          == refused);
    // Through an instance type that names an outer resource, which it does not bind.
    CHECK(refusalText(crossing([](ComponentBuilder& builder) {
              auto const resource = builder.resource();
              auto declarations = TypeScopeBuilder {};
              auto const inner = declarations.aliasOuter(Sort::Type, 1, resource);
              std::ignore = declarations.exportItem("r", ExternDesc { .sort = Sort::Type, .index = inner });
              return builder.instanceType(std::move(declarations));
          }))
          == refused);
    // A resource an instance or component type binds itself is no free resource.
    CHECK(accepted(
        crossing([](ComponentBuilder& builder) { return builder.instanceType(definingAResource()); })));
    CHECK(accepted(crossing([](ComponentBuilder& builder) {
        auto declarations = TypeScopeBuilder {};
        auto const resource = declarations.import(
            "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
        auto const own = declarations.type(defined(OwnType { .resource = resource }));
        auto const take = declarations.type(
            TypeDefinition { .type = functionOf({ LabeledType { .label = "r", .type = at(own) } }) });
        std::ignore = declarations.import("f", ExternDesc { .sort = Sort::Func, .index = take });
        return builder.componentType(std::move(declarations));
    })));
    CHECK(accepted(crossing(
        [](ComponentBuilder& builder) { return builder.type(TypeDefinition { .type = functionOf({}) }); })));
    CHECK(accepted(crossing([](ComponentBuilder& builder) {
        return builder.type(
            defined(TupleType { .elements = { PrimitiveValueType::U32, PrimitiveValueType::U32 } }));
    })));
    // Within the same component, or into a type scope, nothing crosses a component boundary.
    auto declarations = TypeScopeBuilder {};
    std::ignore = declarations.aliasOuter(Sort::Type, 1, 0);
    auto local = ComponentBuilder {};
    std::ignore = local.resource();
    std::ignore = local.instanceType(std::move(declarations));
    std::ignore = local.aliasOuter(Sort::Type, 0, 0);
    CHECK(accepted(local.pool()));
}

TEST_CASE("Validator.limitsAtEachDeclaration")
{
    auto const limitOf = [](ValidationError const& error) {
        return exceededLimit(error);
    };
    auto oneTypeOnly = ComponentLimits {};
    oneTypeOnly.maxTypes = 1;

    // A component type that would be the second type, when its scope finishes.
    auto component = ComponentBuilder {};
    std::ignore = component.type(defined(PrimitiveValueType::U32));
    std::ignore = component.componentType(TypeScopeBuilder {});
    CHECK(limitOf(refusalUnder(component.pool(), oneTypeOnly)) == ComponentLimit::Types);

    // A type import, which is a type of the index space too.
    auto typeImport = ComponentBuilder {};
    std::ignore = typeImport.type(defined(PrimitiveValueType::U32));
    std::ignore =
        typeImport.import("t", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::Equal });
    CHECK(limitOf(refusalUnder(typeImport.pool(), oneTypeOnly)) == ComponentLimit::Types);

    // Resources: defined, imported as `(sub resource)`, and minted afresh for an instance import.
    auto noResources = ComponentLimits {};
    noResources.maxResourceTypes = 0;
    auto definition = ComponentBuilder {};
    std::ignore = definition.resource();
    CHECK(limitOf(refusalUnder(definition.pool(), noResources)) == ComponentLimit::ResourceTypes);
    auto subResource = ComponentBuilder {};
    std::ignore = subResource.import(
        "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    CHECK(limitOf(refusalUnder(subResource.pool(), noResources)) == ComponentLimit::ResourceTypes);

    auto oneResource = ComponentLimits {};
    oneResource.maxResourceTypes = 1;
    auto instanceImport = ComponentBuilder {};
    auto const instance = instanceImport.instanceType(definingAResource());
    std::ignore = instanceImport.import("i", ExternDesc { .sort = Sort::Instance, .index = instance });
    CHECK(limitOf(refusalUnder(instanceImport.pool(), oneResource)) == ComponentLimit::ResourceTypes);

    // The fresh instance type is charged to the substitutions: refused there.
    auto fewSubstitutions = ComponentLimits {};
    fewSubstitutions.maxSubstitutedTypes = 1;
    auto substituted = ComponentBuilder {};
    auto const substitutedInstance = substituted.instanceType(definingAResource());
    std::ignore =
        substituted.import("i", ExternDesc { .sort = Sort::Instance, .index = substitutedInstance });
    CHECK(limitOf(refusalUnder(substituted.pool(), fewSubstitutions)) == ComponentLimit::SubstitutedTypes);
}

TEST_CASE("Validator.referencedTypesChecked")
{
    // A field, a payload, a map key or value and a function result must each name a defined type.
    auto const notDefined = [](auto&& add) {
        auto builder = ComponentBuilder {};
        auto const function = builder.type(TypeDefinition { .type = functionOf({}) });
        add(builder, function);
        return refusalText(builder.pool(), ComponentFeatureSet::wasi03());
    };
    CHECK(notDefined([](ComponentBuilder& builder, uint32_t function) {
              std::ignore = builder.type(defined(recordOf({ "a" }, at(function))));
          })
          == "type index 0 is not a defined type");
    CHECK(notDefined([](ComponentBuilder& builder, uint32_t function) {
              std::ignore = builder.type(
                  defined(VariantType { .cases = { VariantCase { .label = "a", .type = at(function) } } }));
          })
          == "type index 0 is not a defined type");
    CHECK(notDefined([](ComponentBuilder& builder, uint32_t function) {
              std::ignore =
                  builder.type(defined(MapType { .key = at(function), .value = PrimitiveValueType::U8 }));
          })
          == "type index 0 is not a defined type");
    CHECK(notDefined([](ComponentBuilder& builder, uint32_t function) {
              std::ignore =
                  builder.type(defined(MapType { .key = PrimitiveValueType::String, .value = at(function) }));
          })
          == "type index 0 is not a defined type");
    CHECK(notDefined([](ComponentBuilder& builder, uint32_t function) {
              std::ignore = builder.type(TypeDefinition { .type = functionOf({}, at(function)) });
          })
          == "type index 0 is not a defined type");

    // A payload or a result one level too deep.
    auto deepPayload = ComponentBuilder {};
    auto const chain = listChainIn(deepPayload, 99);
    std::ignore = deepPayload.type(
        defined(VariantType { .cases = { VariantCase { .label = "a", .type = at(chain) } } }));
    CHECK(refusalText(deepPayload.pool()) == "type nesting is too deep");
    auto deepResult = ComponentBuilder {};
    auto const resultChain = listChainIn(deepResult, 99);
    std::ignore = deepResult.type(TypeDefinition { .type = functionOf({}, at(resultChain)) });
    CHECK(refusalText(deepResult.pool()) == "type nesting is too deep");

    // An import naming no type, a value import of a built pool, and a core module import.
    auto missing = ComponentBuilder {};
    std::ignore =
        missing.import("t", ExternDesc { .sort = Sort::Type, .index = 5, .bound = TypeBound::Equal });
    CHECK(refusal(missing.pool()).code == ValidationErrorCode::TypeIndexOutOfBounds);
    auto value = ComponentBuilder {};
    std::ignore = value.type(defined(PrimitiveValueType::U32));
    std::ignore = value.import("v", ExternDesc { .sort = Sort::Value, .index = 0 });
    CHECK(refusal(value.pool()).disabled == ComponentFeature::Values);
    auto coreModule = ComponentBuilder {};
    std::ignore = coreModule.import("m", ExternDesc { .sort = Sort::CoreModule, .index = 0 });
    CHECK(specMessage(refusal(coreModule.pool())) == "unknown type 0: type index out of bounds");
}

TEST_CASE("Validator.customDefinitionsAccepted")
{
    // A custom definition adds no index and is accepted; a refusal that is no limit names none.
    auto custom = ComponentBuilder {};
    auto const payload = std::vector<std::byte> { std::byte { 1 } };
    custom.custom("note", payload);
    CHECK(accepted(custom.pool()));
    auto coreAlias = ComponentBuilder {};
    std::ignore = coreAlias.aliasCoreExport(0, "f", isoline::component::binary::CoreSort::Func);
    CHECK(specMessage(refusal(coreAlias.pool())) == "unknown core instance 0: instance index out of bounds");
    CHECK_FALSE(exceededLimit(refusal(coreAlias.pool())).has_value());
}

TEST_CASE("Validator.coreModuleValidatorIsAnInterface")
{
    // The embedder's validator is owned through the interface it implements.
    auto owned = std::unique_ptr<isoline::component::validate::ICoreModuleValidator> {
        std::make_unique<CoreModuleValidator>()
    };
    owned.reset();
    CHECK(owned == nullptr);
}

namespace
{
/// Validates @p pool under @p limits.
[[nodiscard]] Validated validatedWithin(ComponentPool pool, ComponentLimits const& limits)
{
    auto coreModules = CoreModuleValidator {};
    return validateComponent(std::move(pool), ComponentFeatureSet::defaults(), limits, coreModules);
}

/// very-nested.wast's chain: a tuple of eight u32 (32 bytes), then @p doublings tuples of the previous
/// type twice, each its own definition. @return The component and the last type's index.
[[nodiscard]] std::pair<ComponentBuilder, uint32_t> doublingChain(uint32_t doublings)
{
    auto builder = ComponentBuilder {};
    auto last = builder.type(
        defined(TupleType { .elements = std::vector<ValueTypeRef>(8, PrimitiveValueType::U32) }));
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, doublings))
        last = builder.type(defined(TupleType { .elements = { at(last), at(last) } }));
    return { std::move(builder), last };
}
} // namespace

TEST_CASE("Validator.valueTypeSizeLimit")
{
    // Without fixed-length lists only an embedder's raised maxTypeSize reaches 2^28 bytes: 32 bytes
    // doubled 22 times is 2^27, accepted; 23 times is 2^28, refused at that definition with
    // wasm-tools' text (test/validation/max-value-size.wast at the pin).
    auto limits = ComponentLimits {};
    limits.maxTypeSize = 200'000'000;
    auto [largest, largestIndex] = doublingChain(22);
    auto const accepted = validatedWithin(largest.pool(), limits);
    REQUIRE(accepted.has_value());
    auto const& component = **accepted;
    auto const top =
        std::get<isoline::component::types::TypeId>(component.scopes.front().types.at(largestIndex).type);
    CHECK(component.layouts[top].size64 == uint32_t { 1 } << 27U);

    auto [tooLarge, tooLargeIndex] = doublingChain(23);
    auto const refused = validatedWithin(tooLarge.pool(), limits);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == ValidationErrorCode::ValueTypeTooLarge);
    CHECK(specMessage(refused.error()) == "value type's maximum in-memory size exceeds maximum byte size");
    CHECK(refused.error().position == DefinitionPosition { .scope = 0, .definition = tooLargeIndex });
}

TEST_CASE("Validator.layoutsStoredOncePerComponent")
{
    auto builder = ComponentBuilder {};
    auto const record = builder.type(defined(recordOf({ "a", "b" }, PrimitiveValueType::U8)));
    auto const option = builder.type(defined(OptionType { .type = at(record) }));
    std::ignore = builder.type(
        defined(FlagsType { .labels = numbered("f", isoline::component::canonical::MaxFlagLabels) }));
    auto const result = validated(builder.pool());
    REQUIRE(result.has_value());
    auto const& component = **result;
    CHECK(component.layouts.arena() == component.types.id());
    CHECK(component.layouts.all().size() == component.types.valueTypeCount());
    auto const typeOf = [&](uint32_t index) {
        return std::get<isoline::component::types::TypeId>(component.scopes.front().types.at(index).type);
    };
    CHECK(component.layouts[typeOf(record)].size == 2);
    CHECK(component.layouts[typeOf(record)].fieldOffsets == std::vector<uint32_t> { 0, 1 });
    CHECK(component.layouts[typeOf(option)].size == 3);
    CHECK(component.layouts[typeOf(option)].flat.size() == 3);
}

TEST_CASE("Validator.layoutsLinear")
{
    // n options of one shared type of 2^14 leaves, each its own definition: each is laid out once from
    // its child's layout, never by walking the leaves again, so the work is a constant per type of the
    // arena (a walk of the leaves would be 2^14 steps per option) and doubles with n.
    auto const layoutStepsOf = [](uint32_t options) {
        auto [builder, shared] = doublingChain(11);
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, options))
            std::ignore = builder.type(defined(OptionType { .type = at(shared) }));
        auto const result = validated(builder.pool());
        REQUIRE(result.has_value());
        auto const& component = **result;
        INFO(std::format("{} options, {} types", options, component.types.valueTypeCount()));
        CHECK(component.work.layoutSteps <= 32 * uint64_t { component.types.valueTypeCount() });
        CHECK(component.work.layoutSteps == component.layouts.steps());
        return component.work.layoutSteps;
    };
    auto const single = layoutStepsOf(5'000);
    auto const twice = layoutStepsOf(10'000);
    INFO(std::format("layout steps {} at n, {} at 2n", single, twice));
    CHECK(single >= 5'000);
    CHECK(twice * 10 <= single * 21);
}

namespace
{
/// Validates the component @p source gives as text, under the core features @p coreFeatures; the text must
/// compile and decode.
[[nodiscard]] Validated validatedText(std::string_view source, FeatureSet coreFeatures = FeatureSet::all())
{
    auto const bytes =
        isoline::text::compileText(source, isoline::text::TextLimits {}, isoline::component::text::Forms);
    REQUIRE(bytes.has_value());
    auto pool = decodeComponent(*bytes, ComponentFeatureSet::defaults(), ComponentLimits {});
    REQUIRE(pool.has_value());
    auto coreModules = CoreModuleValidator { coreFeatures };
    return validateComponent(
        std::move(*pool), ComponentFeatureSet::defaults(), ComponentLimits {}, coreModules);
}

/// The message validating the component @p source gives as text refuses it with; it must be refused.
[[nodiscard]] std::string textRefusal(std::string_view source, FeatureSet coreFeatures = FeatureSet::all())
{
    auto const result = validatedText(source, coreFeatures);
    REQUIRE_FALSE(result.has_value());
    return specMessage(result.error());
}
} // namespace

TEST_CASE("Validator.coreTagsNeedExceptionHandling")
{
    // wasmparser asks for the exceptions feature before it looks the tag up (component.rs:3699-3704 for
    // an inline export, 3794-3798 for an alias), so a tag that is no tag is refused for the feature.
    auto const withoutExceptions = FeatureSet::all().without(isoline::Feature::ExceptionHandling);
    auto const alias = R"((component
        (core module $m (func (export "")))
        (core instance $i (instantiate $m))
        (alias core export $i "" (core tag $t))))";
    CHECK(textRefusal(alias, withoutExceptions) == "exceptions proposal not enabled");
    CHECK(textRefusal(alias) == "export `` for core instance 0 is not a tag");
    auto const inlineExport = R"((component
        (core module $m (func (export "")))
        (core instance $i (instantiate $m))
        (core instance (export "" (tag 0)))))";
    CHECK(textRefusal(inlineExport, withoutExceptions) == "exceptions proposal not enabled");
    CHECK(textRefusal(inlineExport) == "unknown tag 0: tag index out of bounds");
}

TEST_CASE("Validator.coreFunctionBodiesAfterTheComponent")
{
    // wasmparser validates an embedded module's function bodies only once it has read the whole component
    // (wasm-tools adapt.wast:138), so the component's own error is reported first: here a body that
    // returns nothing where its type has a result, and a repeated realloc option.
    auto const repeatedOption = R"((component
        (core module $m
          (memory (export "m") 1)
          (func (export "f") (param i32 i32))
          (func (export "r") (param i32 i32 i32 i32) (result i32)))
        (core instance $i (instantiate $m))
        (func (param "p1" (list u8))
          (canon lift (core func $i "f") (memory (core memory $i "m"))
            (realloc (core func $i "r")) (realloc (core func $i "r"))))))";
    CHECK(textRefusal(repeatedOption) == "canonical option `realloc` is specified more than once");

    // Without another error the body's is reported, in the core validator's words, for its module.
    auto const bodyOnly = R"((component
        (core module $a)
        (core module $b (func (result i32)))
        (core module $c (func (result i64)))))";
    auto const refused = validatedText(bodyOnly);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == ValidationErrorCode::CoreModuleRefused);
    REQUIRE(refused.error().coreModule.has_value());
    CHECK(refused.error().coreModule->ordinal == 1);
    CHECK(specMessage(refused.error()).starts_with("type mismatch"));

    // A later module's own error comes before an earlier module's body.
    auto const laterModule = R"((component
        (core module $b (func (result i32)))
        (core module $c (memory 1) (memory 1) (memory 1) (data (memory 3) (i32.const 0)))))";
    auto const later = validatedText(laterModule, FeatureSet::wasm2());
    REQUIRE_FALSE(later.has_value());
    REQUIRE(later.error().coreModule.has_value());
    CHECK(later.error().coreModule->ordinal == 1);
}

TEST_CASE("Validator.instantiationRenamesImportedTypes")
{
    // An instantiation renames each value type the component imports to its argument
    // (register_type_renamings, component_types.rs:4089-4112), so an exported type built on the child's
    // import is built on the parent's, which the parent may name (external-visibility.wast:475).
    auto const renamed = R"((component
        (type $Rec (record (field "x" u32)))
        (import "t" (type $Rec' (eq $Rec)))
        (component $C
          (type $Rec (record (field "x" u32)))
          (import "t" (type $Rec' (eq $Rec)))
          (type $Rec2 (record (field "r" $Rec')))
          (export "t2" (type $Rec2)))
        (instance $c (instantiate $C (with "t" (type $Rec'))))
        (export "t2" (type $c "t2"))))";
    auto const accepted = validatedText(renamed);
    if (!accepted)
        UNSCOPED_INFO(specMessage(accepted.error()));
    CHECK(accepted.has_value());

    // Inside an instance too.
    auto const nested = R"((component
        (type $Rec (record (field "x" u32)))
        (import "i" (instance $i (export "t" (type (eq $Rec)))))
        (alias export $i "t" (type $Rec'))
        (component $C
          (type $Rec (record (field "x" u32)))
          (import "i" (instance $i (export "t" (type (eq $Rec)))))
          (alias export $i "t" (type $Rec'))
          (type $Rec2 (record (field "r" $Rec')))
          (export "t2" (type $Rec2)))
        (instance $c (instantiate $C (with "i" (instance $i))))
        (export "t2" (type $c "t2"))))";
    auto const nestedAccepted = validatedText(nested);
    if (!nestedAccepted)
        UNSCOPED_INFO(specMessage(nestedAccepted.error()));
    CHECK(nestedAccepted.has_value());

    // A type of the child's own, which the parent never named, is still refused.
    auto const unnamed = R"((component
        (component $C
          (type $Rec (record (field "x" u32)))
          (export "t" (type $Rec))
          (type $Rec2 (record (field "r" $Rec)))
          (export "t2" (type $Rec2)))
        (instance $c (instantiate $C))
        (export "t2" (type $c "t2"))))";
    CHECK(textRefusal(unnamed) == "type not valid to be used as export");
}

TEST_CASE("Validator.coreModuleRefusalWithoutASpecMessage")
{
    // A core refusal of no spec message of its own (a module past the engine's size) keeps Isoline's text.
    auto const error = ValidationError { .code = ValidationErrorCode::CoreModuleRefused,
                                         .position = DefinitionPosition {},
                                         .subject = 3,
                                         .coreModule = isoline::component::validate::CoreModuleError {
                                             .ordinal = 3,
                                             .error = isoline::api::LoadError { isoline::api::ModuleTooLarge {
                                                 .bytes = 9, .limit = 8 } } } };
    CHECK(specMessage(error) == "invalid core module 3");
}

namespace
{
/// The features of WASI 0.3, as the component suites' `-f cm-async` files run.
constexpr auto Wasi03 = ComponentFeatureSet::wasi03();

/// Validates the component @p source gives as text under the gated @p features; the text must compile
/// and decode.
[[nodiscard]] Validated validatedUnder(std::string_view source, ComponentFeatureSet features)
{
    auto const bytes =
        isoline::text::compileText(source, isoline::text::TextLimits {}, isoline::component::text::Forms);
    REQUIRE(bytes.has_value());
    auto pool = decodeComponent(*bytes, features, ComponentLimits {});
    REQUIRE(pool.has_value());
    auto coreModules = CoreModuleValidator {};
    return validateComponent(std::move(*pool), features, ComponentLimits {}, coreModules);
}

/// Whether the component @p source gives as text validates under @p features.
[[nodiscard]] bool acceptedUnder(std::string_view source, ComponentFeatureSet features = Wasi03)
{
    auto const result = validatedUnder(source, features);
    if (!result)
        UNSCOPED_INFO(specMessage(result.error()));
    return result.has_value();
}

/// The error validating the component @p source gives as text reports under @p features; it must fail.
[[nodiscard]] ValidationError refusalUnder(std::string_view source, ComponentFeatureSet features = Wasi03)
{
    auto result = validatedUnder(source, features);
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

/// The message validating the component @p source gives as text refuses it with under @p features.
[[nodiscard]] std::string refusalTextUnder(std::string_view source, ComponentFeatureSet features = Wasi03)
{
    return specMessage(refusalUnder(source, features));
}

/// A component lifting core function "foo" of @p coreType as the component function @p type with the
/// canonical @p options, beside a core "callback" of @p callbackType.
[[nodiscard]] std::string liftOf(std::string_view type,
                                 std::string_view coreType,
                                 std::string_view options,
                                 std::string_view callbackType = "(param i32 i32 i32) (result i32)")
{
    return std::format(R"((component
  (core module $m
    (memory (export "memory") 1)
    (func (export "callback") {} unreachable)
    (func (export "foo") {} unreachable))
  (core instance $i (instantiate $m))
  (func (export "foo") {} (canon lift (core func $i "foo") {})))
)",
                       callbackType,
                       coreType,
                       type,
                       options);
}

/// A component lowering an import of @p type with the canonical @p options into a module importing it
/// as @p coreType.
[[nodiscard]] std::string lowerOf(std::string_view type, std::string_view options, std::string_view coreType)
{
    return std::format(R"((component
  (import "f" (func $f {}))
  (core module $libc (memory (export "memory") 1))
  (core instance $libc (instantiate $libc))
  (core func $g (canon lower (func $f) {}))
  (core module $m (import "" "g" (func {})))
  (core instance (instantiate $m (with "" (instance (export "g" (func $g)))))))
)",
                       type,
                       options,
                       coreType);
}

/// A component defining @p builtin (a `canon` form's tail) and importing it into a module as @p coreType,
/// beside a memory, a realloc, a resource `r`, `(stream u8)` `$s`, `(stream string)` `$ss`, `(future)` `$f`
/// and `(future u32)` `$fu`.
[[nodiscard]] std::string builtinOf(std::string_view builtin, std::string_view coreType)
{
    return std::format(R"((component
  (type $r (resource (rep i32)))
  (type $s (stream u8))
  (type $ss (stream string))
  (type $f (future))
  (type $fu (future u32))
  (core module $libc
    (memory (export "memory") 1)
    (func (export "realloc") (param i32 i32 i32 i32) (result i32) unreachable))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "memory" (core memory $memory))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $b (canon {}))
  (core module $m (import "" "b" (func {})))
  (core instance (instantiate $m (with "" (instance (export "b" (func $b)))))))
)",
                       builtin,
                       coreType);
}
} // namespace

TEST_CASE("Validator.asyncValidates")
{
    // async-lift.wast's valid forms (wasm-tools 1.263.0 tests/cli/component-model/async/lift.wast): a
    // callback lift of an async type returns the packed code, its result going to task.return.
    auto const callbackLift = liftOf("async (param \"p1\" u32) (result u32)",
                                     "(param i32) (result i32)",
                                     "async (callback (core func $i \"callback\"))");
    CHECK(acceptedUnder(callbackLift));
    // A synchronous lift of an async type is a P11 lift: (i32) -> (i32).
    CHECK(acceptedUnder(liftOf("async (param \"p1\" u32) (result u32)", "(param i32) (result i32)", "")));
    // The lift's core type follows the async flattening: a stackful-shaped core function does not fit.
    CHECK(refusalTextUnder(liftOf("async (param \"p1\" u32) (result u32)",
                                  "(param i32 i32) (result i32)",
                                  "async (callback (core func $i \"callback\"))"))
          == "lowered parameter types `[I32]` do not match parameter types `[I32, I32]` of core function 0");
    // A result that holds a pointer needs the memory, though it does not change the core type.
    CHECK(refusalTextUnder(
              liftOf("async (result string)", "(result i32)", "async (callback (core func $i \"callback\"))"))
          == "canonical option `memory` is required");
    CHECK(acceptedUnder(
        liftOf("async (result string)",
               "(result i32)",
               "async (callback (core func $i \"callback\")) (memory (core memory $i \"memory\"))")));

    // An async lower spills past four flat parameters and writes its result through memory.
    CHECK(acceptedUnder(lowerOf("async (param \"a\" u32) (result u32)",
                                "async (memory (core memory $libc \"memory\"))",
                                "(param i32 i32) (result i32)")));
    CHECK(refusalTextUnder(
              lowerOf("async (param \"a\" u32) (result u32)", "async", "(param i32 i32) (result i32)"))
          == "canonical option `memory` is required");
    CHECK(
        acceptedUnder(lowerOf("async (param \"a\" u32) (param \"b\" u32) (param \"c\" u32) (param \"d\" u32) "
                              "(param \"e\" u32)",
                              "async (memory (core memory $libc \"memory\"))",
                              "(param i32) (result i32)")));
    CHECK(acceptedUnder(lowerOf("async", "async", "(result i32)")));
    // Repeating `async` is refused as any other option.
    CHECK(refusalTextUnder(lowerOf("async", "async async", "(result i32)"))
          == "canonical option `async` is specified more than once");
}

TEST_CASE("Validator.asyncBuiltinSignatures")
{
    // Every 🔀 built-in's core type, wasmparser 0.263.0's (component.rs:1429-2360): the module importing
    // it as that type instantiates, and as any other is refused.
    struct Row
    {
        std::string_view builtin;
        std::string_view coreType;
    };
    auto const rows = std::to_array<Row>({
        { .builtin = "backpressure.inc", .coreType = "" },
        { .builtin = "backpressure.dec", .coreType = "" },
        { .builtin = "task.return", .coreType = "" },
        { .builtin = "task.return (result u32)", .coreType = "(param i32)" },
        { .builtin = "task.return (result string) (memory $memory)", .coreType = "(param i32 i32)" },
        { .builtin = "task.cancel", .coreType = "" },
        { .builtin = "context.get i32 0", .coreType = "(result i32)" },
        { .builtin = "context.set i32 0", .coreType = "(param i32)" },
        { .builtin = "subtask.drop", .coreType = "(param i32)" },
        { .builtin = "subtask.cancel", .coreType = "(param i32) (result i32)" },
        { .builtin = "stream.new $s", .coreType = "(result i64)" },
        { .builtin = "stream.read $s async (memory $memory)",
          .coreType = "(param i32 i32 i32) (result i32)" },
        { .builtin = "stream.read $ss async (memory $memory) (realloc $realloc)",
          .coreType = "(param i32 i32 i32) (result i32)" },
        { .builtin = "stream.write $s async (memory $memory)",
          .coreType = "(param i32 i32 i32) (result i32)" },
        { .builtin = "stream.cancel-read $s", .coreType = "(param i32) (result i32)" },
        { .builtin = "stream.cancel-write $s", .coreType = "(param i32) (result i32)" },
        { .builtin = "stream.drop-readable $s", .coreType = "(param i32)" },
        { .builtin = "stream.drop-writable $s", .coreType = "(param i32)" },
        { .builtin = "future.new $f", .coreType = "(result i64)" },
        { .builtin = "future.read $f async", .coreType = "(param i32 i32) (result i32)" },
        { .builtin = "future.read $fu async (memory $memory)", .coreType = "(param i32 i32) (result i32)" },
        { .builtin = "future.write $fu async (memory $memory)", .coreType = "(param i32 i32) (result i32)" },
        { .builtin = "future.cancel-read $f", .coreType = "(param i32) (result i32)" },
        { .builtin = "future.cancel-write $f", .coreType = "(param i32) (result i32)" },
        { .builtin = "future.drop-readable $f", .coreType = "(param i32)" },
        { .builtin = "future.drop-writable $f", .coreType = "(param i32)" },
        { .builtin = "waitable-set.new", .coreType = "(result i32)" },
        { .builtin = "waitable-set.wait (memory $memory)", .coreType = "(param i32 i32) (result i32)" },
        { .builtin = "waitable-set.poll (memory $memory)", .coreType = "(param i32 i32) (result i32)" },
        { .builtin = "waitable-set.drop", .coreType = "(param i32)" },
        { .builtin = "waitable.join", .coreType = "(param i32 i32)" },
        { .builtin = "thread.yield", .coreType = "(result i32)" },
    });
    for (auto const& row: rows)
    {
        INFO(row.builtin);
        CHECK(acceptedUnder(builtinOf(row.builtin, row.coreType)));
        CHECK(refusalTextUnder(builtinOf(row.builtin, "(param f64)"))
                  .starts_with("type mismatch for export `b` of module instantiation argument ``"));
    }
    // A stream built-in names a stream type, a future built-in a future type.
    CHECK(refusalTextUnder(builtinOf("stream.read $f async", "")) == "`stream.read` requires a stream type");
    CHECK(refusalTextUnder(builtinOf("future.read $s async", "")) == "`future.read` requires a future type");
    CHECK(refusalTextUnder(builtinOf("stream.new 0", "")) == "type index 0 is not a defined type");
    // A copy of a payload needs the memory, and a read of one holding a pointer the realloc.
    CHECK(refusalTextUnder(builtinOf("stream.write $s async", ""))
          == "canonical option `memory` is required");
    CHECK(refusalTextUnder(builtinOf("stream.read $ss async (memory $memory)", ""))
          == "canonical option `realloc` is required");
    CHECK(refusalTextUnder(builtinOf("stream.read $s async (memory $memory) (post-return $realloc)", ""))
          == "cannot specify post-return function in async");
    CHECK(refusalTextUnder(builtinOf("stream.new 99", "")) == "unknown type 99: type index out of bounds");
    CHECK(refusalTextUnder(builtinOf("waitable-set.wait (memory 1)", ""))
          == "unknown memory 1: memory index out of bounds");
}

TEST_CASE("Validator.asyncOptionNeedsAsyncType")
{
    // validate-no-async-abi-for-sync-type.wast (test/async at the pin): `async` only on an async type.
    CHECK(refusalTextUnder(liftOf("(param \"p1\" u32) (result u32)",
                                  "(param i32) (result i32)",
                                  "async (callback (core func $i \"callback\"))"))
          == "the `async` canonical option requires an async function type");
    CHECK(refusalUnder(lowerOf("", "async", "(result i32)")).code
          == ValidationErrorCode::AsyncOptionNeedsAsyncType);
    // The options come first: an async post-return is refused whatever the type.
    CHECK(refusalTextUnder(liftOf("(param \"p1\" u32) (result u32)",
                                  "(param i32) (result i32)",
                                  "async (post-return (core func $i \"callback\"))"))
          == "cannot specify post-return function in async");
}

TEST_CASE("Validator.callbackSignature")
{
    auto const type = "async (param \"p1\" u32) (result u32)";
    auto const options = "async (callback (core func $i \"callback\"))";
    CHECK(acceptedUnder(liftOf(type, "(param i32) (result i32)", options)));
    for (auto const* callback: { "(param i32 f32 i32) (result i32)",
                                 "(param i32 i32 i32)",
                                 "(param i32 i32 i32) (result i64 i64)",
                                 "(param i32 i32) (result i32)" })
    {
        INFO(callback);
        CHECK(refusalTextUnder(liftOf(type, "(param i32) (result i32)", options, callback))
              == "canonical option `callback` uses a core function with an incorrect signature");
    }
    CHECK(refusalTextUnder(liftOf(type, "(param i32) (result i32)", "async (callback (core func 9))"))
          == "unknown core function 9: function index out of bounds");
    // A callback without `async` is refused by the options, on a lower too; with it, by the lower.
    CHECK(refusalTextUnder(liftOf(type, "(param i32) (result i32)", "(callback (core func $i \"callback\"))"))
          == "cannot specify callback without async");
    auto const lowered = R"((component
  (import "f" (func $f async))
  (core module $m (func (export "callback") (param i32 i32 i32) (result i32) unreachable))
  (core instance $i (instantiate $m))
  (core func (canon lower (func $f) async (callback (core func $i "callback")))))
)";
    CHECK(refusalTextUnder(lowered) == "canonical option `callback` cannot be specified for lowerings");
}

TEST_CASE("Validator.stackfulNeedsGate")
{
    // An async lift without a callback is 🚟's: its core function returns nothing.
    auto const stackful = liftOf("async (param \"p1\" u32) (result u32)", "(param i32)", "async");
    auto const refused = refusalUnder(stackful);
    CHECK(refused.code == ValidationErrorCode::FeatureDisabled);
    CHECK(refused.disabled == ComponentFeature::StackfulAsync);
    CHECK(specMessage(refused) == "requires the component model async stackful feature");
    auto const withStackful = Wasi03.with(ComponentFeature::StackfulAsync);
    CHECK(acceptedUnder(stackful, withStackful));
    CHECK(
        refusalTextUnder(liftOf("async (param \"p1\" u32) (result u32)", "(param i32) (result i32)", "async"),
                         withStackful)
        == "lowered result types `[]` do not match result types `[I32]` of core function 0");

    // A stackful lift of a sync type: check_lift admits 🚟 before check_asyncness looks at the type, so
    // the gate's refusal comes first, and with 🚟 the type's.
    auto const syncTyped = liftOf("(param \"p1\" u32) (result u32)", "(param i32)", "async");
    auto const gated = refusalUnder(syncTyped);
    CHECK(gated.code == ValidationErrorCode::FeatureDisabled);
    CHECK(gated.disabled == ComponentFeature::StackfulAsync);
    CHECK(refusalUnder(syncTyped, withStackful).code == ValidationErrorCode::AsyncOptionNeedsAsyncType);
    CHECK(refusalTextUnder(syncTyped, withStackful)
          == "the `async` canonical option requires an async function type");
}

TEST_CASE("Validator.taskReturnNoBorrow")
{
    auto const withBorrow = [](std::string_view result) {
        return std::format(R"((component
  (type $r (resource (rep i32)))
  (core func (canon task.return (result {}))))
)",
                           result);
    };
    CHECK(refusalTextUnder(withBorrow("(borrow $r)"))
          == "`task.return` result cannot contain a `borrow` type");
    CHECK(refusalTextUnder(withBorrow("(tuple u32 (borrow $r))"))
          == "`task.return` result cannot contain a `borrow` type");
    CHECK(acceptedUnder(withBorrow("(own $r)")));
    // Its options lower synchronously, with neither realloc nor post-return.
    CHECK(refusalTextUnder(builtinOf("task.return (result string) (memory $memory) (realloc $realloc)", ""))
          == "cannot specify `realloc` option on `task.return`");
    CHECK(refusalTextUnder(builtinOf("task.return (result u32) (post-return $realloc)", ""))
          == "cannot specify `post-return` option on `task.return`");
    CHECK(refusalTextUnder(builtinOf("task.return (result u32) async", ""))
          == "cannot specify `async` option on `task.return`");
    CHECK(refusalTextUnder(builtinOf("task.return (result string)", ""))
          == "canonical option `memory` is required");
    CHECK(refusalTextUnder(builtinOf("task.return (result 99)", ""))
          == "unknown type 99: type index out of bounds");
    CHECK(refusalTextUnder(builtinOf("task.return (result u32) async (callback $realloc)", ""))
          == "canonical option `callback` cannot be specified for lowerings");
}

TEST_CASE("Validator.streamElementRules")
{
    CHECK(refusalTextUnder("(component (type (stream char)))")
          == "`stream<char>` is not valid at this time, use `stream<u8>` with a defined by encoding instead "
             "for now");
    // A defined char is a char too.
    CHECK(refusalUnder("(component (type $c char) (type (stream $c)))").code
          == ValidationErrorCode::StreamOfChar);
    CHECK(acceptedUnder("(component (type (future char)))"));
    CHECK(refusalTextUnder("(component (type $r (resource (rep i32))) (type (stream (borrow $r))))")
          == "`stream` payload cannot contain a `borrow` type");
    CHECK(refusalTextUnder("(component (type $r (resource (rep i32))) (type (future (list (borrow $r)))))")
          == "`future` payload cannot contain a `borrow` type");
    CHECK(acceptedUnder("(component (type $r (resource (rep i32))) (type (stream (own $r))))"));
    CHECK(acceptedUnder("(component (type (future)) (type (stream)))"));
}

TEST_CASE("Validator.errorContextGated")
{
    // 📝 is implemented, and off in WASI 0.3 (D9).
    auto const withErrorContext = Wasi03.with(ComponentFeature::ErrorContext);
    auto const type = "(component (type (list error-context)))";
    CHECK(refusalUnder(type).disabled == ComponentFeature::ErrorContext);
    CHECK(acceptedUnder(type, withErrorContext));
    CHECK(refusalTextUnder(builtinOf("error-context.drop", "(param i32)"))
          == "`error-context.drop` requires the component model error-context feature");
    CHECK(acceptedUnder(builtinOf("error-context.new (memory $memory)", "(param i32 i32) (result i32)"),
                        withErrorContext));
    CHECK(acceptedUnder(
        builtinOf("error-context.debug-message (memory $memory) (realloc $realloc)", "(param i32 i32)"),
        withErrorContext));
    CHECK(acceptedUnder(builtinOf("error-context.drop", "(param i32)"), withErrorContext));
    CHECK(refusalTextUnder(builtinOf("error-context.new", ""), withErrorContext)
          == "canonical option `memory` is required");
    CHECK(refusalTextUnder(builtinOf("error-context.debug-message (memory $memory)", ""), withErrorContext)
          == "canonical option `realloc` is required");
    CHECK(refusalTextUnder(builtinOf("error-context.new (memory $memory) async", ""), withErrorContext)
          == "cannot specify `async` option on `error-context.new`");
}

TEST_CASE("Validator.moreAsyncBuiltinsPerRow")
{
    // 🚝 admits an `async` immediate on the cancels and leaving `async` off the copies.
    auto const withMore = Wasi03.with(ComponentFeature::MoreAsyncBuiltins);
    struct Row
    {
        std::string_view builtin;
        std::string_view coreType;
        std::string_view text;
    };
    auto const rows = std::to_array<Row>({
        { .builtin = "subtask.cancel async",
          .coreType = "(param i32) (result i32)",
          .text = "async `subtask.cancel` requires the component model more async builtins feature" },
        { .builtin = "stream.cancel-read $s async",
          .coreType = "(param i32) (result i32)",
          .text = "async `stream.cancel-read` requires the component model more async builtins feature" },
        { .builtin = "future.cancel-write $f async",
          .coreType = "(param i32) (result i32)",
          .text = "async `future.cancel-write` requires the component model more async builtins feature" },
        { .builtin = "stream.read $s (memory $memory)",
          .coreType = "(param i32 i32 i32) (result i32)",
          .text = "synchronous `stream.read` requires the component model more async builtins feature" },
        { .builtin = "future.write $f",
          .coreType = "(param i32 i32) (result i32)",
          .text = "synchronous `future.write` requires the component model more async builtins feature" },
    });
    for (auto const& row: rows)
    {
        INFO(row.builtin);
        auto const refused = refusalUnder(builtinOf(row.builtin, row.coreType));
        CHECK(refused.disabled == ComponentFeature::MoreAsyncBuiltins);
        CHECK(specMessage(refused) == row.text);
        CHECK(acceptedUnder(builtinOf(row.builtin, row.coreType), withMore));
    }
    // An async constructor is no constructor (ComponentNameContext::validate, component.rs:4917).
    auto const constructor = R"((component
  (import "r" (type $r (sub resource)))
  (import "[constructor]r" (func async (result (own $r)))))
)";
    CHECK(refusalTextUnder(constructor).contains("constructor function cannot be async"));
}

TEST_CASE("Validator.contextBuiltins")
{
    CHECK(acceptedUnder(builtinOf("context.get i32 0", "(result i32)")));
    auto const refused = refusalUnder(builtinOf("context.get i32 1", "(result i32)"));
    CHECK(refused.disabled == ComponentFeature::Threading);
    CHECK(specMessage(refused) == "`context.get` immediate must be zero: 1");
    CHECK(refusalUnder(builtinOf("context.set i64 0", "(param i64)")).disabled == ComponentFeature::Memory64);
    CHECK(refusalTextUnder(builtinOf("context.set i64 0", "(param i64)"))
          == "64-bit `context.set` requires the component model 64-bit feature");
    CHECK(refusalTextUnder(builtinOf("context.get f32 0", "(result f32)"))
          == "`context.get` only supports `i32` or `i64`");
}

TEST_CASE("Validator.forwardAndThreadingRefused")
{
    // ➡️ and 🧵 stay refused (D12) with their gates' texts, whatever else is on.
    auto const everything = Wasi03.with(ComponentFeature::MoreAsyncBuiltins)
                                .with(ComponentFeature::StackfulAsync)
                                .with(ComponentFeature::ErrorContext)
                                .with(ComponentFeature::Forward)
                                .with(ComponentFeature::Threading);
    auto const forward = refusalUnder(builtinOf("stream.forward $s", "(param i32 i32)"), everything);
    CHECK(forward.disabled == ComponentFeature::Forward);
    CHECK(specMessage(forward) == "`stream.forward` requires the component model forward feature");
    auto const thread = refusalUnder(builtinOf("thread.index", "(result i32)"), everything);
    CHECK(thread.disabled == ComponentFeature::Threading);
    CHECK(specMessage(thread) == "`thread.index` requires the component model threading feature");
}
