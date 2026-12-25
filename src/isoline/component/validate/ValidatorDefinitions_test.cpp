// SPDX-License-Identifier: Apache-2.0

// Task 7's validation: index spaces built incrementally, core modules, types and instances matched in
// the component's one canonical core type space, component instantiation, exports and their
// visibility, resource function names, and the canonical definitions with their options. The texts
// are wasm-tools 1.263.0's (wasmparser 0.263.0 src/validator/component.rs), which the component
// suites' assert_invalid match.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/binary/testing/DecoderFixtures.hpp>
#include <isoline/component/text/ComponentReader.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/component/validate/testing/CoreModuleValidator.hpp>
#include <isoline/text/SExpression.hpp>
#include <isoline/text/TextError.hpp>

using isoline::binary::ExternKind;
using isoline::binary::FuncType;
using isoline::binary::GlobalType;
using isoline::binary::I32;
using isoline::binary::Limits;
using isoline::binary::TableType;
using isoline::binary::testing::ModuleBuilder;
using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentLimit;
using isoline::component::ComponentLimits;
using isoline::component::binary::BorrowType;
using isoline::component::binary::CanonOption;
using isoline::component::binary::CanonOptionKind;
using isoline::component::binary::ComponentPool;
using isoline::component::binary::CoreExportDeclaration;
using isoline::component::binary::CoreExternType;
using isoline::component::binary::CoreImportDeclaration;
using isoline::component::binary::CoreInlineExport;
using isoline::component::binary::CoreModuleTypeDefinition;
using isoline::component::binary::CoreOuterAliasDeclaration;
using isoline::component::binary::CoreSort;
using isoline::component::binary::CoreTypeDeclaration;
using isoline::component::binary::CoreTypeDefinition;
using isoline::component::binary::DefinedValueType;
using isoline::component::binary::ExternDesc;
using isoline::component::binary::FunctionTypeDefinition;
using isoline::component::binary::LabeledType;
using isoline::component::binary::ListType;
using isoline::component::binary::OwnType;
using isoline::component::binary::PrimitiveValueType;
using isoline::component::binary::RecordType;
using isoline::component::binary::ResultType;
using isoline::component::binary::Sort;
using isoline::component::binary::SortIndex;
using isoline::component::binary::TypeBound;
using isoline::component::binary::TypeDefinition;
using isoline::component::binary::TypeIndex;
using isoline::component::binary::ValueTypeRef;
using isoline::component::binary::testing::Bytes;
using isoline::component::binary::testing::ComponentBuilder;
using isoline::component::binary::testing::modulePreamble;
using isoline::component::binary::testing::TypeScopeBuilder;
using isoline::component::validate::exceededLimit;
using isoline::component::validate::specMessage;
using isoline::component::validate::validateComponent;
using isoline::component::validate::ValidatedComponent;
using isoline::component::validate::ValidationError;
using isoline::component::validate::testing::CoreModuleValidator;

namespace
{
using Validated = std::expected<std::shared_ptr<ValidatedComponent const>, ValidationError>;

[[nodiscard]] Validated validated(ComponentPool pool, ComponentLimits const& limits = {})
{
    auto coreModules = CoreModuleValidator {};
    return validateComponent(std::move(pool), ComponentFeatureSet::defaults(), limits, coreModules);
}

[[nodiscard]] ValidationError refusal(ComponentPool pool, ComponentLimits const& limits = {})
{
    auto result = validated(std::move(pool), limits);
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

[[nodiscard]] std::string refusalText(ComponentPool pool, ComponentLimits const& limits = {})
{
    return specMessage(refusal(std::move(pool), limits));
}

[[nodiscard]] bool accepted(ComponentPool pool)
{
    auto const result = validated(std::move(pool));
    if (!result)
        UNSCOPED_INFO(specMessage(result.error()));
    return result.has_value();
}

[[nodiscard]] ValueTypeRef at(uint32_t index)
{
    return TypeIndex { .index = index };
}

[[nodiscard]] TypeDefinition defined(DefinedValueType type)
{
    return TypeDefinition { .type = std::move(type) };
}

[[nodiscard]] TypeDefinition function(std::vector<LabeledType> params,
                                      std::optional<ValueTypeRef> result = {})
{
    return TypeDefinition { .type =
                                FunctionTypeDefinition { .params = std::move(params), .result = result } };
}

[[nodiscard]] std::vector<LabeledType> u32Params(uint32_t count)
{
    auto params = std::vector<LabeledType> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
        params.push_back(
            LabeledType { .label = "p" + std::to_string(index), .type = PrimitiveValueType::U32 });
    return params;
}

[[nodiscard]] Bytes moduleBytes(ModuleBuilder& builder)
{
    auto const raw = builder.build();
    auto bytes = Bytes {};
    bytes.reserve(raw.size());
    for (auto const byte: raw)
        bytes.push_back(std::byte { byte });
    return bytes;
}

/// The library module of the canonical definition tests: memory "memory", realloc "realloc" of
/// [i32 i32 i32 i32] -> [i32], "nothing" of [] -> [], "number" of [] -> [i32], "wide" of
/// [i32 x 16] -> [], "one" of [i32] -> [], "pair" of [i32 i32] -> [], "badRealloc" of [i32] -> [i32],
/// and memory "memory64" of i64 addresses.
[[nodiscard]] Bytes library()
{
    auto builder = ModuleBuilder {};
    builder
        .type(FuncType { .params = { I32, I32, I32, I32 }, .results = { I32 } }) // 0
        .type(FuncType {})                                                       // 1
        .type(FuncType { .params = {}, .results = { I32 } })                     // 2
        .type(FuncType { .params = std::vector(16, I32), .results = {} })        // 3
        .type(FuncType { .params = { I32 }, .results = {} })                     // 4
        .type(FuncType { .params = { I32, I32 }, .results = {} })                // 5
        .type(FuncType { .params = { I32 }, .results = { I32 } })                // 6
        .function(0, {}, { 0x20, 0x00 })                                         // local.get 0
        .function(1, {}, {})
        .function(2, {}, { 0x41, 0x00 }) // i32.const 0
        .function(3, {}, {})
        .function(4, {}, {})
        .function(5, {}, {})
        .function(6, {}, { 0x20, 0x00 })
        .memory(Limits { .min = 1, .max = std::nullopt })
        .memory(Limits { .min = 1, .max = std::nullopt, .addressType = isoline::binary::AddressType::I64 })
        .exportEntity("memory", ExternKind::Memory, 0)
        .exportEntity("memory64", ExternKind::Memory, 1)
        .exportFunction("realloc", 0)
        .exportFunction("nothing", 1)
        .exportFunction("number", 2)
        .exportFunction("wide", 3)
        .exportFunction("one", 4)
        .exportFunction("pair", 5)
        .exportFunction("badRealloc", 6);
    return moduleBytes(builder);
}

/// A component instantiating library() as core instance 0, its exports aliased: core memory 0
/// "memory", core memory 1 "memory64", then core functions realloc 0, nothing 1, number 2, wide 3,
/// one 4, pair 5, badRealloc 6.
[[nodiscard]] ComponentBuilder withLibrary()
{
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(library());
    std::ignore = builder.coreInstantiate(0, {});
    std::ignore = builder.aliasCoreExport(0, "memory", CoreSort::Memory);
    std::ignore = builder.aliasCoreExport(0, "memory64", CoreSort::Memory);
    for (auto const* name: { "realloc", "nothing", "number", "wide", "one", "pair", "badRealloc" })
        std::ignore = builder.aliasCoreExport(0, name, CoreSort::Func);
    return builder;
}

/// The core function indices of withLibrary().
enum LibraryFunction : uint8_t
{
    Realloc = 0,
    Nothing = 1,
    Number = 2,
    Wide = 3,
    One = 4,
    Pair = 5,
    BadRealloc = 6,
};

/// Which resource an instantiation argument's function names.
enum class Supplied : uint8_t
{
    Same,  ///< The resource supplied for the import.
    Other, ///< Another one.
};

/// Which entry an exported function's type names.
enum class Named : uint8_t
{
    AsDefined, ///< The type as defined.
    ByExport,  ///< The entry its export added.
};

[[nodiscard]] CanonOption option(CanonOptionKind kind, uint32_t index = 0)
{
    return CanonOption { .kind = kind, .index = index };
}

/// The memory and realloc options of withLibrary().
[[nodiscard]] std::vector<CanonOption> memoryAndRealloc()
{
    return { option(CanonOptionKind::Memory, 0), option(CanonOptionKind::Realloc, Realloc) };
}
} // namespace

TEST_CASE("Validator.instantiateArgs")
{
    // instantiate_component (component.rs:3281-3530): every import supplied, by its exact name, by a
    // subtype of its type (open_instance_type's texts).
    auto const child = [] {
        auto nested = ComponentBuilder {};
        auto const type = nested.type(function({}));
        std::ignore = nested.import("a", ExternDesc { .sort = Sort::Func, .index = type });
        return nested;
    };
    auto missing = ComponentBuilder {};
    std::ignore = missing.nested(child());
    std::ignore = missing.instantiate(0, {});
    CHECK(refusalText(missing.pool()) == "missing import named `a`");

    auto const supplying = [&](TypeDefinition supplied, std::string name = "a") {
        auto builder = ComponentBuilder {};
        std::ignore = builder.nested(child());
        auto const type = builder.type(std::move(supplied));
        std::ignore = builder.import("f", ExternDesc { .sort = Sort::Func, .index = type });
        std::ignore =
            builder.instantiate(0, { { std::move(name), SortIndex { .sort = Sort::Func, .index = 0 } } });
        return builder.pool();
    };
    CHECK(accepted(supplying(function({}))));
    auto const wrong = refusalText(supplying(function(u32Params(1))));
    CHECK(wrong.starts_with("type mismatch for import `a`\n"));
    CHECK(wrong.contains("expected 0 parameters, found 1"));
    // By its exact name: an extra argument is ignored, a differently spelled one supplies nothing.
    CHECK(refusalText(supplying(function({}), "A")) == "missing import named `a`");

    // Each argument name once.
    auto twice = ComponentBuilder {};
    std::ignore = twice.nested(child());
    auto const type = twice.type(function({}));
    std::ignore = twice.import("f", ExternDesc { .sort = Sort::Func, .index = type });
    std::ignore = twice.instantiate(0,
                                    { { "a", SortIndex { .sort = Sort::Func, .index = 0 } },
                                      { "a", SortIndex { .sort = Sort::Func, .index = 0 } } });
    CHECK(refusalText(twice.pool()) == "instantiation argument `a` conflicts with previous argument `a`");

    // The argument's index is checked first.
    auto unknown = ComponentBuilder {};
    std::ignore = unknown.nested(child());
    std::ignore = unknown.instantiate(0, { { "a", SortIndex { .sort = Sort::Func, .index = 9 } } });
    CHECK(refusalText(unknown.pool()) == "unknown function 9: function index out of bounds");
    auto noComponent = ComponentBuilder {};
    std::ignore = noComponent.instantiate(3, {});
    CHECK(refusalText(noComponent.pool()) == "unknown component 3: component index out of bounds");

    // A type import is substituted as supplied: the child's (sub resource) is the parent's resource,
    // so the child's function of an own of it takes the parent's.
    auto resourceChild = ComponentBuilder {};
    auto const imported = resourceChild.import(
        "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    auto const childOwn = resourceChild.type(defined(OwnType { .resource = imported }));
    auto const childTake =
        resourceChild.type(function({ LabeledType { .label = "x", .type = at(childOwn) } }));
    std::ignore = resourceChild.import("f", ExternDesc { .sort = Sort::Func, .index = childTake });
    auto const parent = [&](Supplied supplied) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.nested(resourceChild);
        auto const first = builder.import(
            "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
        auto const second = builder.import(
            "s", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
        auto const own =
            builder.type(defined(OwnType { .resource = supplied == Supplied::Same ? first : second }));
        auto const take = builder.type(function({ LabeledType { .label = "x", .type = at(own) } }));
        std::ignore = builder.import("f", ExternDesc { .sort = Sort::Func, .index = take });
        std::ignore = builder.instantiate(0,
                                          { { "r", SortIndex { .sort = Sort::Type, .index = first } },
                                            { "f", SortIndex { .sort = Sort::Func, .index = 0 } } });
        return builder.pool();
    };
    CHECK(accepted(parent(Supplied::Same)));
    auto const otherResource = refusalText(parent(Supplied::Other));
    CHECK(otherResource.starts_with("type mismatch for import `f`\n"));
    CHECK(otherResource.contains("resource types are not the same"));
}

TEST_CASE("Validator.instantiationMintsResources")
{
    // Each instantiation of a component that defines a resource mints it afresh (Explainer,
    // "generative"): the two instances' resources differ, so one's function cannot stand for the other's.
    auto definer = ComponentBuilder {};
    std::ignore = definer.coreModule(library());
    std::ignore = definer.coreInstantiate(0, {});
    std::ignore = definer.aliasCoreExport(0, "number", CoreSort::Func);
    auto const resource = definer.resource();
    auto const exportedResource = definer.exportItem("r", Sort::Type, resource);
    auto const own = definer.type(defined(OwnType { .resource = exportedResource }));
    auto const make = definer.type(function({}, at(own)));
    auto const lifted = definer.canonLift(0, {}, make);
    std::ignore = definer.exportItem("make", Sort::Func, lifted);

    auto builder = ComponentBuilder {};
    std::ignore = builder.nested(definer);
    std::ignore = builder.instantiate(0, {});
    std::ignore = builder.instantiate(0, {});
    auto const first = builder.aliasExport(0, "r", Sort::Type);
    auto const second = builder.aliasExport(1, "r", Sort::Type);
    std::ignore = builder.aliasExport(0, "make", Sort::Func);
    auto const result = validated(builder.pool());
    REQUIRE(result.has_value());
    auto const& scope = (*result)->scopes.front();
    REQUIRE(scope.types.size() == 2);
    CHECK(scope.types[first].type != scope.types[second].type);
    CHECK(scope.instances.size() == 2);
    CHECK(scope.functions.size() == 1);

    // A child's resource whose representation the parent does not know is not the parent's own.
    auto foreign = ComponentBuilder {};
    std::ignore = foreign.nested(definer);
    std::ignore = foreign.instantiate(0, {});
    auto const aliased = foreign.aliasExport(0, "r", Sort::Type);
    std::ignore = foreign.canon(isoline::component::binary::CanonDefinition {
        .builtin = isoline::component::binary::CanonBuiltin::ResourceNew,
        .immediates = { aliased },
        .options = {},
        .result = {} });
    CHECK(refusalText(foreign.pool()) == "type 0 is not a local resource");
}

TEST_CASE("Validator.exportsIntroduceIndex")
{
    // Binary.md: an export adds an entry to its sort's index space, which later definitions name.
    auto builder = withLibrary();
    auto const type = builder.type(function({}));
    auto const lifted = builder.canonLift(Nothing, {}, type);
    auto const exported = builder.exportItem("f", Sort::Func, lifted);
    CHECK(exported == lifted + 1);
    std::ignore = builder.exportItem("g", Sort::Func, exported);
    auto const result = validated(builder.pool());
    REQUIRE(result.has_value());
    auto const& root = (*result)->type;
    REQUIRE(root.exports.size() == 2);
    CHECK(root.exports[1].name == "g");
    CHECK((*result)->scopes.front().functions.size() == 3);

    auto past = withLibrary();
    auto const pastType = past.type(function({}));
    auto const pastLifted = past.canonLift(Nothing, {}, pastType);
    std::ignore = past.exportItem("f", Sort::Func, pastLifted);
    std::ignore = past.exportItem("g", Sort::Func, 2);
    CHECK(refusalText(past.pool()) == "unknown function 2: function index out of bounds");

    // A type export adds a type index of its own, a copy of the type, which an exported function must
    // name: the record itself is not nameable by an export.
    auto const exporting = [](Named namedBy) {
        auto component = withLibrary();
        auto const record = component.type(defined(
            RecordType { .fields = { LabeledType { .label = "a", .type = PrimitiveValueType::U32 } } }));
        auto const named = component.exportItem("t", Sort::Type, record);
        auto const take = component.type(function(
            { LabeledType { .label = "x", .type = at(namedBy == Named::ByExport ? named : record) } }));
        auto const lifted = component.canonLift(One, {}, take);
        std::ignore = component.exportItem("f", Sort::Func, lifted);
        return component.pool();
    };
    CHECK(accepted(exporting(Named::ByExport)));
    CHECK(refusalText(exporting(Named::AsDefined)) == "func not valid to be used as export");
}

TEST_CASE("Validator.externalVisibility")
{
    // validate_and_register_namedBytypes (component.rs:816-913): what an export names must be exported.
    auto const lifting = [](auto handleOf) {
        auto builder = withLibrary();
        auto const resource = builder.resource();
        auto const named = builder.exportItem("r", Sort::Type, resource);
        auto const own = builder.type(defined(OwnType { .resource = handleOf(resource, named) }));
        auto const make = builder.type(function({}, at(own)));
        auto const lifted = builder.canonLift(Number, {}, make);
        std::ignore = builder.exportItem("make", Sort::Func, lifted);
        return builder.pool();
    };
    // An own of the exported entry, as wit-component makes them: accepted.
    CHECK(accepted(lifting([](uint32_t, uint32_t named) { return named; })));
    // An own of the resource as defined, which is not the exported entry: refused.
    CHECK(refusalText(lifting([](uint32_t resource, uint32_t) { return resource; }))
          == "func not valid to be used as export");

    // A resource never exported at all.
    auto unexported = withLibrary();
    auto const resource = unexported.resource();
    auto const own = unexported.type(defined(OwnType { .resource = resource }));
    auto const make = unexported.type(function({}, at(own)));
    auto const lifted = unexported.canonLift(Number, {}, make);
    std::ignore = unexported.exportItem("make", Sort::Func, lifted);
    CHECK(refusalText(unexported.pool()) == "func not valid to be used as export");

    // A type export naming an unexported record.
    auto records = ComponentBuilder {};
    auto const inner = records.type(
        defined(RecordType { .fields = { LabeledType { .label = "a", .type = PrimitiveValueType::U32 } } }));
    auto const outer =
        records.type(defined(RecordType { .fields = { LabeledType { .label = "b", .type = at(inner) } } }));
    std::ignore = records.exportItem("outer", Sort::Type, outer);
    CHECK(refusalText(records.pool()) == "type not valid to be used as export");
    // Anonymous types need no name: a tuple or a list of u32 is exportable as it is.
    auto anonymous = ComponentBuilder {};
    auto const list = anonymous.type(defined(ListType { .element = PrimitiveValueType::U32 }));
    std::ignore = anonymous.exportItem("l", Sort::Type, list);
    CHECK(accepted(anonymous.pool()));

    // Imports may not name what exports introduced.
    auto imports = ComponentBuilder {};
    auto const record = imports.type(
        defined(RecordType { .fields = { LabeledType { .label = "a", .type = PrimitiveValueType::U32 } } }));
    auto const exportedRecord = imports.exportItem("t", Sort::Type, record);
    std::ignore = imports.import(
        "u", ExternDesc { .sort = Sort::Type, .index = exportedRecord, .bound = TypeBound::Equal });
    CHECK(refusalText(imports.pool()) == "type not valid to be used as import");
    // An imported type is nameable by imports and exports alike.
    auto reexport = ComponentBuilder {};
    auto const plain = reexport.type(
        defined(RecordType { .fields = { LabeledType { .label = "a", .type = PrimitiveValueType::U32 } } }));
    auto const imported =
        reexport.import("t", ExternDesc { .sort = Sort::Type, .index = plain, .bound = TypeBound::Equal });
    auto const take = reexport.type(function({ LabeledType { .label = "x", .type = at(imported) } }));
    std::ignore = reexport.import("f", ExternDesc { .sort = Sort::Func, .index = take });
    std::ignore = reexport.exportItem("f", Sort::Func, 0);
    CHECK(accepted(reexport.pool()));
}

TEST_CASE("Validator.methodShapes")
{
    // ComponentNameContext::validate (component.rs:4885-5090): the function a resource name names.
    auto const importing = [](std::string name, auto signature) {
        auto builder = ComponentBuilder {};
        auto const resource = builder.import(
            "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
        auto const type = signature(builder, resource);
        std::ignore = builder.import(std::move(name), ExternDesc { .sort = Sort::Func, .index = type });
        return builder.pool();
    };
    auto const borrowSelf = [](ComponentBuilder& builder, uint32_t resource) {
        auto const handle = builder.type(defined(BorrowType { .resource = resource }));
        return builder.type(function({ LabeledType { .label = "self", .type = at(handle) } }));
    };
    CHECK(accepted(importing("[method]r.f", borrowSelf)));
    CHECK(refusalText(importing(
              "[method]r.f", [](ComponentBuilder& builder, uint32_t) { return builder.type(function({})); }))
          == "import name `[method]r.f` is not valid\nfunction should have at least one argument");
    CHECK(refusalText(importing("[method]r.f",
                                [](ComponentBuilder& builder, uint32_t resource) {
                                    auto const handle =
                                        builder.type(defined(BorrowType { .resource = resource }));
                                    return builder.type(
                                        function({ LabeledType { .label = "this", .type = at(handle) } }));
                                }))
          == "import name `[method]r.f` is not valid\nfunction should have a first argument called `self`");
    CHECK(
        refusalText(importing("[method]r.f",
                              [](ComponentBuilder& builder, uint32_t) {
                                  return builder.type(function(
                                      { LabeledType { .label = "self", .type = PrimitiveValueType::U32 } }));
                              }))
        == "import name `[method]r.f` is not valid\nfunction should take a first argument of `(borrow $T)`");
    CHECK(refusalText(importing("[method]s.f", borrowSelf))
          == "import name `[method]s.f` is not valid\nfunction does not match expected resource name `r`");

    auto const ownResult = [](ComponentBuilder& builder, uint32_t resource) {
        auto const handle = builder.type(defined(OwnType { .resource = resource }));
        return builder.type(function({}, at(handle)));
    };
    CHECK(accepted(importing("[constructor]r", ownResult)));
    CHECK(accepted(importing("[constructor]r", [](ComponentBuilder& builder, uint32_t resource) {
        auto const handle = builder.type(defined(OwnType { .resource = resource }));
        auto const result =
            builder.type(defined(ResultType { .ok = at(handle), .error = PrimitiveValueType::String }));
        return builder.type(function({}, at(result)));
    })));
    CHECK(refusalText(importing("[constructor]r",
                                [](ComponentBuilder& builder, uint32_t) {
                                    return builder.type(function({}, PrimitiveValueType::U32));
                                }))
          == "import name `[constructor]r` is not valid\nfunction should return `(own $T)` or `(result (own "
             "$T))`");
    CHECK(
        refusalText(importing("[constructor]r",
                              [](ComponentBuilder& builder, uint32_t) { return builder.type(function({})); }))
        == "import name `[constructor]r` is not valid\nfunction should return one value");
    CHECK(accepted(importing("[static]r.make", ownResult)));
    CHECK(refusalText(importing("[static]q.make", ownResult))
          == "import name `[static]q.make` is not valid\nstatic resource name is not known in this context");

    // A resource that is not one of the imports' named ones.
    auto local = ComponentBuilder {};
    auto const definedResource = local.resource();
    auto const handle = local.type(defined(BorrowType { .resource = definedResource }));
    auto const method = local.type(function({ LabeledType { .label = "self", .type = at(handle) } }));
    std::ignore = local.import("[method]r.f", ExternDesc { .sort = Sort::Func, .index = method });
    // Its visibility is checked first: the resource is not nameable by an import at all.
    CHECK(refusalText(local.pool()) == "func not valid to be used as import");

    // A name of a resource function on an item that is no function.
    auto notFunction = ComponentBuilder {};
    std::ignore = notFunction.import(
        "[static]r.f", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    CHECK(refusalText(notFunction.pool()) == "import name `[static]r.f` is not valid\nitem is not a func");
}

TEST_CASE("Validator.canonOptions")
{
    // check_options and ComponentFuncType::lower (component.rs:2652-2875, component_types.rs:1236-1359).
    auto const lowering = [](TypeDefinition type, std::vector<CanonOption> options) {
        auto builder = withLibrary();
        auto const signature = builder.type(std::move(type));
        std::ignore = builder.import("f", ExternDesc { .sort = Sort::Func, .index = signature });
        std::ignore = builder.canonLower(0, std::move(options));
        return builder.pool();
    };
    auto const stringParam = function({ LabeledType { .label = "s", .type = PrimitiveValueType::String } });
    CHECK(refusalText(lowering(stringParam, {})) == "canonical option `memory` is required");
    CHECK(accepted(lowering(stringParam, { option(CanonOptionKind::Memory, 0) })));
    // A lowered result holding a pointer needs the realloc too.
    auto const stringResult = function({}, PrimitiveValueType::String);
    CHECK(refusalText(lowering(stringResult, { option(CanonOptionKind::Memory, 0) }))
          == "canonical option `realloc` is required");
    CHECK(accepted(lowering(stringResult, memoryAndRealloc())));

    CHECK(
        refusalText(lowering(function({}), { option(CanonOptionKind::Utf8), option(CanonOptionKind::Utf16) }))
        == "canonical encoding option `utf8` conflicts with option `utf16`");
    CHECK(refusalText(
              lowering(function({}), { option(CanonOptionKind::Latin1Utf16), option(CanonOptionKind::Utf8) }))
          == "canonical encoding option `latin1-utf16` conflicts with option `utf8`");
    CHECK(refusalText(lowering(function({}), { option(CanonOptionKind::Realloc, Realloc) }))
          == "canonical option `realloc` requires `memory` to also be specified");
    CHECK(refusalText(lowering(function({}),
                               { option(CanonOptionKind::Memory, 0), option(CanonOptionKind::Memory, 0) }))
          == "canonical option `memory` is specified more than once");
    CHECK(refusalText(lowering(function({}), { option(CanonOptionKind::Memory, 7) }))
          == "unknown memory 7: memory index out of bounds");
    CHECK(refusalText(lowering(function({}), { option(CanonOptionKind::Memory, 1) }))
          == "64-bit memories require the `cm64` feature to be enabled");
    CHECK(refusalText(
              lowering(function({}),
                       { option(CanonOptionKind::Memory, 0), option(CanonOptionKind::Realloc, BadRealloc) }))
          == "canonical option `realloc` uses a core function with an incorrect signature");
    CHECK(refusalText(lowering(function({}),
                               { option(CanonOptionKind::Memory, 0), option(CanonOptionKind::Realloc, 99) }))
          == "unknown core function 99: function index out of bounds");
    CHECK(refusalText(lowering(function({}), { option(CanonOptionKind::PostReturn, Nothing) }))
          == "canonical option `post-return` cannot be specified for lowerings");
    CHECK(refusalText(lowering(function({}), { option(CanonOptionKind::Callback, Nothing) }))
          == "cannot specify callback without async");

    // A lift: the parameters past 16 flat values spill through memory, which then needs the realloc.
    auto const lifting = [](uint32_t core, TypeDefinition type, std::vector<CanonOption> options) {
        auto builder = withLibrary();
        auto const signature = builder.type(std::move(type));
        std::ignore = builder.canonLift(core, std::move(options), signature);
        return builder.pool();
    };
    CHECK(accepted(lifting(Wide, function(u32Params(16)), {})));
    CHECK(refusalText(lifting(One, function(u32Params(17)), {})) == "canonical option `memory` is required");
    CHECK(refusalText(lifting(One, function(u32Params(17)), { option(CanonOptionKind::Memory, 0) }))
          == "canonical option `realloc` is required");
    CHECK(accepted(lifting(One, function(u32Params(17)), memoryAndRealloc())));
    // A lifted string parameter needs both.
    CHECK(refusalText(lifting(Pair, stringParam, { option(CanonOptionKind::Memory, 0) }))
          == "canonical option `realloc` is required");
    CHECK(accepted(lifting(Pair, stringParam, memoryAndRealloc())));
    // A lifted result past one flat value returns a pointer, which needs the memory.
    auto const pairResult = [](ComponentBuilder& builder) {
        auto const tuple = builder.type(defined(isoline::component::binary::TupleType {
            .elements = { PrimitiveValueType::U32, PrimitiveValueType::U32 } }));
        return builder.type(function({}, at(tuple)));
    };
    auto wideResult = withLibrary();
    std::ignore = wideResult.canonLift(Number, {}, pairResult(wideResult));
    CHECK(refusalText(wideResult.pool()) == "canonical option `memory` is required");
    auto wideResultWithMemory = withLibrary();
    std::ignore = wideResultWithMemory.canonLift(
        Number, { option(CanonOptionKind::Memory, 0) }, pairResult(wideResultWithMemory));
    CHECK(accepted(wideResultWithMemory.pool()));

    // The core function's type must be the lowered one.
    CHECK(refusalText(lifting(Nothing, function(u32Params(1)), {}))
          == "lowered parameter types `[I32]` do not match parameter types `[]` of core function 1");
    CHECK(refusalText(lifting(Nothing, function({}, PrimitiveValueType::U64), {}))
          == "lowered result types `[I64]` do not match result types `[]` of core function 1");
    // post-return takes the lifted function's results and returns nothing.
    CHECK(accepted(lifting(
        Number, function({}, PrimitiveValueType::U32), { option(CanonOptionKind::PostReturn, One) })));
    CHECK(refusalText(lifting(Number,
                              function({}, PrimitiveValueType::U32),
                              { option(CanonOptionKind::PostReturn, Nothing) }))
          == "canonical option `post-return` uses a core function with an incorrect signature");
    // The type and the core function are looked up first.
    CHECK(refusalText(lifting(42, function({}), {}))
          == "unknown core function 42: function index out of bounds");
    auto notFunction = withLibrary();
    std::ignore = notFunction.type(defined(PrimitiveValueType::U32));
    std::ignore = notFunction.canonLift(Nothing, {}, 0);
    CHECK(refusalText(notFunction.pool()) == "type index 0 is not a function type");
}

TEST_CASE("Validator.resourceBuiltins")
{
    // resource.new, .rep and .drop (component.rs:1408-1427): new and rep of a resource this component
    // defined, drop of any; each a core function of its fixed core type.
    auto builder = ComponentBuilder {};
    auto const local = builder.resource();
    auto const imported =
        builder.import("r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    using isoline::component::binary::CanonBuiltin;
    using isoline::component::binary::CanonDefinition;
    auto const builtin = [](CanonBuiltin which, uint32_t resource) {
        return CanonDefinition { .builtin = which, .immediates = { resource }, .options = {}, .result = {} };
    };
    std::ignore = builder.canon(builtin(CanonBuiltin::ResourceNew, local));
    std::ignore = builder.canon(builtin(CanonBuiltin::ResourceRep, local));
    std::ignore = builder.canon(builtin(CanonBuiltin::ResourceDrop, local));
    std::ignore = builder.canon(builtin(CanonBuiltin::ResourceDrop, imported));
    auto const result = validated(builder.pool());
    REQUIRE(result.has_value());
    auto const& component = **result;
    auto const& functions = component.scopes.front().coreFunctions;
    REQUIRE(functions.size() == 4);
    CHECK(component.types[functions[0]] == FuncType { .params = { I32 }, .results = { I32 } });
    CHECK(component.types[functions[2]] == FuncType { .params = { I32 }, .results = {} });
    CHECK(functions[2] == functions[3]); // one canonical type

    auto foreign = ComponentBuilder {};
    std::ignore =
        foreign.import("r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    std::ignore = foreign.canon(builtin(CanonBuiltin::ResourceRep, 0));
    CHECK(refusalText(foreign.pool()) == "type 0 is not a local resource");
    auto notResource = ComponentBuilder {};
    std::ignore = notResource.type(defined(PrimitiveValueType::U32));
    std::ignore = notResource.canon(builtin(CanonBuiltin::ResourceDrop, 0));
    CHECK(refusalText(notResource.pool()) == "type index 0 is not a resource type");

    // A destructor is a core function of type [rep] -> [].
    auto const destroyed = [](uint32_t destructor) {
        auto component = withLibrary();
        std::ignore = component.resource(destructor);
        return component.pool();
    };
    CHECK(accepted(destroyed(One)));
    CHECK(refusalText(destroyed(Number)) == "core function 2 has wrong signature for a destructor");
}

TEST_CASE("Validator.coreInstances")
{
    // instantiate_core_module (component.rs:3204-3279).
    auto importer = ModuleBuilder {};
    importer.type(FuncType {}).importFunction("lib", "nothing", 0);
    auto const importing = moduleBytes(importer);
    auto const instantiating = [&](std::vector<std::pair<std::string, uint32_t>> arguments) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.coreModule(library());
        std::ignore = builder.coreModule(importing);
        std::ignore = builder.coreInstantiate(0, {});
        std::ignore = builder.coreInstantiate(1, std::move(arguments));
        return builder.pool();
    };
    CHECK(accepted(instantiating({ { "lib", 0 } })));
    CHECK(refusalText(instantiating({})) == "missing module instantiation argument named `lib`");
    CHECK(refusalText(instantiating({ { "lib", 0 }, { "lib", 0 } }))
          == "duplicate module instantiation argument named `lib`");
    CHECK(refusalText(instantiating({ { "lib", 5 } }))
          == "unknown core instance 5: instance index out of bounds");

    // A module whose import the argument has no export of, or one of another type.
    auto const mismatching = [&](std::string_view field, uint32_t typeIndex) {
        auto other = ModuleBuilder {};
        other.type(FuncType {})
            .type(FuncType { .params = { I32 }, .results = {} })
            .importFunction("lib", field, typeIndex);
        auto builder = ComponentBuilder {};
        std::ignore = builder.coreModule(library());
        std::ignore = builder.coreModule(moduleBytes(other));
        std::ignore = builder.coreInstantiate(0, {});
        std::ignore = builder.coreInstantiate(1, { { "lib", 0 } });
        return builder.pool();
    };
    CHECK(refusalText(mismatching("absent", 0))
          == "module instantiation argument `lib` does not export an item named `absent`");
    CHECK(refusalText(mismatching("nothing", 1))
          == "type mismatch for export `nothing` of module instantiation argument `lib`\n"
             "expected: (func (param i32))\nfound:    (func)");
    CHECK(refusalText(mismatching("memory", 0))
          == "type mismatch for export `memory` of module instantiation argument `lib`\nexpected func, found "
             "memory");

    // A core instance of inline exports, each name once; an alias of one of its exports of its sort.
    auto inlined = withLibrary();
    std::ignore = inlined.coreInlineExports(
        { CoreInlineExport { .name = "f", .sort = CoreSort::Func, .index = Nothing },
          CoreInlineExport { .name = "m", .sort = CoreSort::Memory, .index = 0 } });
    std::ignore = inlined.aliasCoreExport(1, "f", CoreSort::Func);
    CHECK(accepted(inlined.pool()));
    auto repeated = withLibrary();
    std::ignore = repeated.coreInlineExports(
        { CoreInlineExport { .name = "f", .sort = CoreSort::Func, .index = Nothing },
          CoreInlineExport { .name = "f", .sort = CoreSort::Func, .index = Number } });
    CHECK(refusalText(repeated.pool()) == "duplicate instantiation export name `f` already defined");
    auto badSort = withLibrary();
    std::ignore = badSort.aliasCoreExport(0, "memory", CoreSort::Func);
    CHECK(refusalText(badSort.pool()) == "export `memory` for core instance 0 is not a function");
    auto absent = withLibrary();
    std::ignore = absent.aliasCoreExport(0, "absent", CoreSort::Func);
    CHECK(refusalText(absent.pool()) == "core instance 0 has no export named `absent`");
    auto unknownTable = withLibrary();
    std::ignore = unknownTable.coreInlineExports(
        { CoreInlineExport { .name = "t", .sort = CoreSort::Table, .index = 0 } });
    CHECK(refusalText(unknownTable.pool()) == "unknown table 0: table index out of bounds");

    // A module's imports are unique by (module, name) in a component.
    auto duplicate = ModuleBuilder {};
    duplicate.type(FuncType {}).importFunction("a", "b", 0).importFunction("a", "b", 0);
    auto duplicating = ComponentBuilder {};
    std::ignore = duplicating.coreModule(moduleBytes(duplicate));
    CHECK(refusalText(duplicating.pool())
          == "module has a duplicate import name `a:b` that is not allowed in components");
}

TEST_CASE("Validator.coreInstantiateRecGroups")
{
    // core-import-func-subtype.wast, core-type-out-of-group-deps.wast and empty-rec-groups.wast
    // (Wasmtime v51 misc_testsuite), transcribed with function types alone (R7): matching by canonical
    // structure, typed references included, across modules. Rec groups and declared supertypes across
    // modules are TypeMatching.recursionGroupsAcrossModules', TypeMatching.declaredSubtypesAcrossModules'
    // and CoreTypes.declaredSubtypesMatch'.
    auto const provider = [](std::vector<FuncType> const& types, uint32_t exported) {
        auto builder = ModuleBuilder {};
        for (auto const& type: types)
            builder.type(type);
        builder.function(exported, {}, {}).exportFunction("f", 0);
        return moduleBytes(builder);
    };
    auto const consumer = [](std::vector<FuncType> const& types, uint32_t imported) {
        auto builder = ModuleBuilder {};
        for (auto const& type: types)
            builder.type(type);
        builder.importFunction("a", "f", imported);
        return moduleBytes(builder);
    };
    auto const linked = [](Bytes a, Bytes b) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.coreModule(std::move(a));
        std::ignore = builder.coreModule(std::move(b));
        std::ignore = builder.coreInstantiate(0, {});
        std::ignore = builder.coreInstantiate(1, { { "a", 0 } });
        return builder.pool();
    };
    auto const target = FuncType { .params = {}, .results = { I32 } };
    auto const takesRef = [](uint32_t index) {
        return FuncType { .params = { isoline::binary::concreteRef(index, isoline::binary::Nullable::Yes) },
                          .results = {} };
    };
    // The same typed-reference shape at other positions of the two type sections: one canonical type.
    CHECK(accepted(
        linked(provider({ target, takesRef(0) }, 1), consumer({ FuncType {}, target, takesRef(1) }, 2))));
    // A reference to a type of another structure: refused, as Wasmtime refuses the instantiation.
    CHECK(refusalText(linked(provider({ target, takesRef(0) }, 1), consumer({ FuncType {}, takesRef(0) }, 1)))
              .starts_with("type mismatch for export `f` of module instantiation argument `a`\n"));
    // A declared module type matches an embedded module the same way: the component's one space.
    auto declared = ComponentBuilder {};
    std::ignore = declared.coreType(CoreTypeDefinition {
        .type = CoreModuleTypeDefinition {
            .declarations = { CoreTypeDeclaration { .type = target },
                              CoreTypeDeclaration { .type = takesRef(0) },
                              CoreImportDeclaration { .module = "",
                                                      .name = "f",
                                                      .type = CoreExternType { .kind = ExternKind::Func,
                                                                               .typeIndex = 1 } } } } });
    std::ignore = declared.import("m", ExternDesc { .sort = Sort::CoreModule, .index = 0 });
    CHECK(accepted(declared.pool()));
    // Empty rec groups and GC forms do not decode (empty-rec-groups.wast is gated `core feature cut gc`).
}

TEST_CASE("Validator.coreModuleTypes")
{
    // create_module_type (component.rs:2987-3045) and Module::check_type_ref (core.rs:680-930).
    auto const declaring = [](std::vector<isoline::component::binary::CoreModuleDeclaration> declarations) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.coreType(CoreTypeDefinition { .type = FuncType {} });
        std::ignore = builder.coreType(CoreTypeDefinition {
            .type = CoreModuleTypeDefinition { .declarations = std::move(declarations) } });
        std::ignore = builder.import("m", ExternDesc { .sort = Sort::CoreModule, .index = 1 });
        return builder.pool();
    };
    using isoline::component::binary::CoreModuleDeclaration;
    auto const func = [](uint32_t index) {
        return CoreExternType { .kind = ExternKind::Func, .typeIndex = index };
    };
    CHECK(accepted(declaring({ CoreTypeDeclaration { .type = FuncType {} },
                               CoreExportDeclaration { .name = "f", .type = func(0) } })));
    CHECK(refusalText(declaring({ CoreExportDeclaration { .name = "f", .type = func(0) } }))
          == "unknown type 0: type index out of bounds");
    CHECK(refusalText(declaring({ CoreTypeDeclaration { .type = FuncType {} },
                                  CoreExportDeclaration { .name = "f", .type = func(0) },
                                  CoreExportDeclaration { .name = "f", .type = func(0) } }))
          == "duplicate export name `f` already defined");
    CHECK(refusalText(declaring({ CoreTypeDeclaration { .type = FuncType {} },
                                  CoreImportDeclaration { .module = "a", .name = "b", .type = func(0) },
                                  CoreImportDeclaration { .module = "a", .name = "b", .type = func(0) } }))
          == "module has a duplicate import name `a:b` that is not allowed in components");
    // An outer alias of the component's core function type 0; of its module type 1, refused.
    CHECK(accepted(declaring({ CoreOuterAliasDeclaration { .outerCount = 1, .outerIndex = 0 },
                               CoreExportDeclaration { .name = "f", .type = func(0) } })));
    CHECK(refusalText(declaring({ CoreOuterAliasDeclaration { .outerCount = 2, .outerIndex = 0 } }))
          == "invalid outer alias count of 1");
    auto selfAlias = ComponentBuilder {};
    std::ignore = selfAlias.coreType(CoreTypeDefinition { .type = CoreModuleTypeDefinition {} });
    std::ignore = selfAlias.coreType(CoreTypeDefinition {
        .type = CoreModuleTypeDefinition {
            .declarations = { CoreOuterAliasDeclaration { .outerCount = 1, .outerIndex = 0 } } } });
    CHECK(refusalText(selfAlias.pool())
          == "not implemented: aliasing core module types into a core module's types index space");
    // Limits and sizes by the core rules.
    auto const memory = [](Limits limits, uint8_t pageSizeLog2 = isoline::binary::DefaultPageSizeLog2) {
        return CoreExternType { .kind = ExternKind::Memory,
                                .memory = isoline::binary::MemoryType { .limits = limits,
                                                                        .pageSizeLog2 = pageSizeLog2 } };
    };
    CHECK(refusalText(declaring({ CoreImportDeclaration {
              .module = "a", .name = "m", .type = memory(Limits { .min = 2, .max = 1 }) } }))
          == "size minimum must not be greater than maximum");
    CHECK(refusalText(declaring({ CoreImportDeclaration {
              .module = "a", .name = "m", .type = memory(Limits { .min = 65'537, .max = std::nullopt }) } }))
          == "memory size must be at most 0x10000 65536-byte pages");
    CHECK(refusalText(declaring({ CoreImportDeclaration {
              .module = "a", .name = "m", .type = memory(Limits { .min = 1, .max = std::nullopt }, 3) } }))
          == "invalid custom page size");
    // The import of a module needs a module type.
    auto notModule = ComponentBuilder {};
    std::ignore = notModule.coreType(CoreTypeDefinition { .type = FuncType {} });
    std::ignore = notModule.import("m", ExternDesc { .sort = Sort::CoreModule, .index = 0 });
    CHECK(refusalText(notModule.pool()) == "core type index 0 is not a module type");
    // A module of a declared type matches an embedded module's by subtyping: it may import less.
    auto subtyped = ComponentBuilder {};
    std::ignore = subtyped.coreType(CoreTypeDefinition { .type = CoreModuleTypeDefinition {} });
    std::ignore = subtyped.coreModule(library());
    std::ignore =
        subtyped.exportItem("m", Sort::CoreModule, 0, ExternDesc { .sort = Sort::CoreModule, .index = 0 });
    CHECK(accepted(subtyped.pool()));
}

TEST_CASE("Validator.exportAliases")
{
    // alias_instance_export (component.rs:3813-3861): an existing export, of the alias' sort.
    auto declarations = TypeScopeBuilder {};
    auto const type = declarations.type(function({}));
    std::ignore = declarations.exportItem("f", ExternDesc { .sort = Sort::Func, .index = type });
    auto builder = ComponentBuilder {};
    auto const instanceType = builder.instanceType(std::move(declarations));
    std::ignore = builder.import("i", ExternDesc { .sort = Sort::Instance, .index = instanceType });
    auto good = builder;
    std::ignore = good.aliasExport(0, "f", Sort::Func);
    CHECK(accepted(good.pool()));
    auto absent = builder;
    std::ignore = absent.aliasExport(0, "g", Sort::Func);
    CHECK(refusalText(absent.pool()) == "instance 0 has no export named `g`");
    auto wrongSort = builder;
    std::ignore = wrongSort.aliasExport(0, "f", Sort::Instance);
    CHECK(refusalText(wrongSort.pool()) == "export `f` for instance 0 is not a instance");
    auto noInstance = ComponentBuilder {};
    std::ignore = noInstance.aliasExport(4, "f", Sort::Func);
    CHECK(refusalText(noInstance.pool()) == "unknown instance 4: instance index out of bounds");

    // A type scope aliases only types and instances.
    auto scope = TypeScopeBuilder {};
    std::ignore = scope.alias(isoline::component::binary::AliasDefinition {
        .sort = Sort::Func,
        .target = isoline::component::binary::AliasTarget::Export,
        .instance = 0,
        .name = "f" });
    auto inType = ComponentBuilder {};
    std::ignore = inType.instanceType(std::move(scope));
    CHECK(refusalText(inType.pool())
          == "aliases in a component or instance type may only refer to types or instances");
}

TEST_CASE("Validator.ascribedExports")
{
    // export_to_entity_type (component.rs:2936-2985): an ascribed type the item's type is a subtype of.
    auto const ascribing = [](TypeDefinition ascribed) {
        auto builder = withLibrary();
        auto const type = builder.type(function({}));
        auto const other = builder.type(std::move(ascribed));
        auto const lifted = builder.canonLift(Nothing, {}, type);
        std::ignore =
            builder.exportItem("f", Sort::Func, lifted, ExternDesc { .sort = Sort::Func, .index = other });
        return builder.pool();
    };
    CHECK(accepted(ascribing(function({}))));
    CHECK(refusalText(ascribing(function(u32Params(1))))
          == "ascribed type of export is not compatible with item's type\nexpected 1 parameters, found 0");
}

TEST_CASE("Validator.finishRefusesHiddenResources")
{
    // finish (component.rs:4560-4651): a resource the component defines and its exports name must be
    // exported itself.
    auto builder = withLibrary();
    auto const resource = builder.resource();
    auto declarations = TypeScopeBuilder {};
    auto const inner = declarations.aliasOuter(Sort::Type, 1, resource);
    std::ignore = declarations.exportItem("r", ExternDesc { .sort = Sort::Type, .index = inner });
    auto const instanceType = builder.instanceType(std::move(declarations));
    std::ignore = builder.inlineInstance({ { "r", SortIndex { .sort = Sort::Type, .index = resource } } });
    std::ignore = builder.exportItem(
        "i", Sort::Instance, 0, ExternDesc { .sort = Sort::Instance, .index = instanceType });
    CHECK(accepted(builder.pool()));
}

TEST_CASE("Validator.indexSpaceCaps")
{
    // check_max of each space (wasm-tools' limits): one past the cap is refused, in its words.
    auto limits = ComponentLimits {};
    limits.maxModules = 1;
    limits.maxComponents = 1;
    limits.maxInstances = 1;
    limits.maxExports = 1;
    auto modules = ComponentBuilder {};
    std::ignore = modules.coreModule(modulePreamble());
    std::ignore = modules.coreModule(modulePreamble());
    CHECK(refusalText(modules.pool(), limits) == "modules count exceeds limit of 1");
    auto components = ComponentBuilder {};
    std::ignore = components.nested(ComponentBuilder {});
    std::ignore = components.nested(ComponentBuilder {});
    CHECK(refusalText(components.pool(), limits) == "components count exceeds limit of 1");
    auto instances = ComponentBuilder {};
    std::ignore = instances.coreModule(modulePreamble());
    std::ignore = instances.coreInstantiate(0, {});
    std::ignore = instances.inlineInstance({});
    CHECK(exceededLimit(refusal(instances.pool(), limits)) == ComponentLimit::Instances);
    auto exports = ComponentBuilder {};
    auto const record = exports.type(defined(ListType { .element = PrimitiveValueType::U32 }));
    std::ignore = exports.exportItem("a", Sort::Type, record);
    std::ignore = exports.exportItem("b", Sort::Type, record);
    CHECK(refusalText(exports.pool(), limits) == "exports count exceeds limit of 1");
}

TEST_CASE("Validator.instantiationSizeCapped")
{
    // very-nested.wast:1690-1778 (wasm-tools 1.263.0), the case Task 4 left to instantiation: each
    // component exports ten instances of the previous one, so its type grows tenfold per level, and
    // the instance types of the instantiations measure what their components export.
    auto const levels = [](uint32_t count) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.nested(ComponentBuilder {});
        for (auto const level: std::views::iota(uint32_t { 1 }, count + 1))
        {
            auto nested = ComponentBuilder {};
            auto const previous = nested.aliasOuter(Sort::Component, 1, level - 1);
            for (auto const index: std::views::iota(0, 10))
            {
                auto const instance = nested.instantiate(previous, {});
                std::ignore = nested.exportItem("e" + std::to_string(index), Sort::Instance, instance);
            }
            std::ignore = builder.nested(std::move(nested));
        }
        return builder.pool();
    };
    CHECK(accepted(levels(5)));
    auto const refused = refusal(levels(7));
    CHECK(specMessage(refused) == "effective type size exceeds the limit of 1000000");
    CHECK(exceededLimit(refused) == ComponentLimit::TypeSize);
    // At $m6's eighth instantiation (definition 15, after the alias and seven instantiations and exports):
    // every instantiation of the binary charges its component's type size to one budget (wasm-tools 1.264's
    // instantiate_type_size), which reaches the limit before $m6's own type does at its tenth export.
    CHECK(refused.position
          == isoline::component::binary::DefinitionPosition { .scope = 7, .definition = 15 });
}

TEST_CASE("Validator.coreTypesShareOneSpace")
{
    // The component's core types are one canonical space (carried from Task 6): every module's type
    // section is interned once, so equal types across modules are one id, and a match is an equality.
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(library());
    std::ignore = builder.coreModule(library());
    std::ignore =
        builder.coreType(CoreTypeDefinition { .type = FuncType { .params = { I32 }, .results = {} } });
    auto const result = validated(builder.pool());
    REQUIRE(result.has_value());
    auto const& component = **result;
    CHECK(component.types.coreFunctionTypeCount() == 7);
    REQUIRE(component.coreModules.size() == 2);
    auto const& first = component.types[component.coreModules[0].type];
    auto const& second = component.types[component.coreModules[1].type];
    CHECK(first.exports == second.exports);
}

TEST_CASE("Validator.localResourcesStayLocal")
{
    // finish (component.rs:4560-4651): no import may name a resource the component defines. A type
    // import of it passes the visibility rule (a resource is always nameable) and is refused here.
    auto builder = ComponentBuilder {};
    auto const resource = builder.resource();
    std::ignore =
        builder.import("x", ExternDesc { .sort = Sort::Type, .index = resource, .bound = TypeBound::Equal });
    CHECK(refusalText(builder.pool()) == "local resource type found in imports");

    // An exported instance type names what its exports name: a function of an unexported record is
    // not nameable by an export, though the instance type itself may declare it.
    auto declarations = TypeScopeBuilder {};
    auto const record = declarations.type(
        defined(RecordType { .fields = { LabeledType { .label = "a", .type = PrimitiveValueType::U32 } } }));
    auto const take = declarations.type(function({ LabeledType { .label = "x", .type = at(record) } }));
    std::ignore = declarations.exportItem("f", ExternDesc { .sort = Sort::Func, .index = take });
    auto component = ComponentBuilder {};
    auto const instanceType = component.instanceType(std::move(declarations));
    std::ignore = component.exportItem("t", Sort::Type, instanceType);
    CHECK(refusalText(component.pool()) == "type not valid to be used as export");
    // Exported with its record, it is nameable.
    auto withRecord = TypeScopeBuilder {};
    auto const innerRecord = withRecord.type(
        defined(RecordType { .fields = { LabeledType { .label = "a", .type = PrimitiveValueType::U32 } } }));
    auto const exportedRecord =
        withRecord.exportItem("r", ExternDesc { .sort = Sort::Type, .index = innerRecord });
    auto const innerTake =
        withRecord.type(function({ LabeledType { .label = "x", .type = at(exportedRecord) } }));
    std::ignore = withRecord.exportItem("f", ExternDesc { .sort = Sort::Func, .index = innerTake });
    auto nameable = ComponentBuilder {};
    auto const nameableType = nameable.instanceType(std::move(withRecord));
    std::ignore = nameable.exportItem("t", Sort::Type, nameableType);
    CHECK(accepted(nameable.pool()));
}

TEST_CASE("Validator.coreModuleTypeLimits")
{
    // Module::check_type_ref's table and reference rules (core.rs:719-879).
    auto const importing = [](CoreExternType type) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.coreType(CoreTypeDefinition {
            .type = CoreModuleTypeDefinition {
                .declarations = { CoreTypeDeclaration { .type = FuncType {} },
                                  CoreImportDeclaration { .module = "a", .name = "b", .type = type } } } });
        return builder.pool();
    };
    auto const table = [](Limits limits, isoline::binary::ValueType element = isoline::binary::FuncRef) {
        return CoreExternType { .kind = ExternKind::Table,
                                .table =
                                    isoline::binary::TableType { .element = element, .limits = limits } };
    };
    CHECK(accepted(importing(table(Limits { .min = 1, .max = 2 }))));
    CHECK(refusalText(importing(table(Limits { .min = 3, .max = 2 })))
          == "size minimum must not be greater than maximum");
    CHECK(refusalText(importing(table(Limits { .min = uint64_t { 1 } << 32U, .max = std::nullopt })))
          == "table size must be at most 0xffffffff entries");
    // A concrete reference names a type of the module type's own space.
    CHECK(accepted(importing(table(Limits { .min = 0, .max = std::nullopt },
                                   isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes)))));
    CHECK(refusalText(importing(table(Limits { .min = 0, .max = std::nullopt },
                                      isoline::binary::concreteRef(5, isoline::binary::Nullable::Yes))))
          == "unknown type 5: type index out of bounds");
    // A tag's type has no results.
    CHECK(accepted(importing(CoreExternType { .kind = ExternKind::Tag, .typeIndex = 0 })));
    auto results = ComponentBuilder {};
    std::ignore = results.coreType(CoreTypeDefinition {
        .type = CoreModuleTypeDefinition {
            .declarations = { CoreTypeDeclaration { .type = FuncType { .params = {}, .results = { I32 } } },
                              CoreImportDeclaration {
                                  .module = "a",
                                  .name = "t",
                                  .type = CoreExternType { .kind = ExternKind::Tag, .typeIndex = 0 } } } } });
    CHECK(refusalText(results.pool()) == "invalid exception type: non-empty tag result type");
}

TEST_CASE("Validator.moduleTypeSize")
{
    // Module::type_size (core.rs:598, 630): 1, then 2 plus its parameters and results per function
    // import or export, 1 per other one; refused once it reaches maxTypeSize.
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(library());
    auto limits = ComponentLimits {};
    limits.maxTypeSize = 40;
    auto const refused = refusal(builder.pool(), limits);
    CHECK(exceededLimit(refused) == ComponentLimit::TypeSize);
    CHECK(specMessage(refused) == "effective type size exceeds the limit of 40");
    limits.maxTypeSize = 1'000;
    auto coreModules = CoreModuleValidator {};
    auto const result =
        validateComponent(builder.pool(), ComponentFeatureSet::defaults(), limits, coreModules);
    REQUIRE(result.has_value());
    // 1 + 2 memories + realloc 7 + nothing 2 + number 3 + wide 18 + one 3 + pair 4 + badRealloc 4.
    CHECK((*result)->types[(*result)->coreModules.front().type].measure.effectiveSize == 44);
}

TEST_CASE("Validator.moduleTypeSubtyping")
{
    // module_type (component_types.rs:3796-3831): a module may import less than its ascribed type,
    // never more, and must export what it promises.
    auto importer = ModuleBuilder {};
    importer.type(FuncType {}).importFunction("lib", "nothing", 0).function(0, {}, {}).exportFunction("f", 1);
    auto const ascribing = [&](std::vector<isoline::component::binary::CoreModuleDeclaration> declarations) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.coreType(CoreTypeDefinition {
            .type = CoreModuleTypeDefinition { .declarations = std::move(declarations) } });
        std::ignore = builder.coreModule(moduleBytes(importer));
        std::ignore =
            builder.exportItem("m", Sort::CoreModule, 0, ExternDesc { .sort = Sort::CoreModule, .index = 0 });
        return builder.pool();
    };
    auto const func = CoreExternType { .kind = ExternKind::Func, .typeIndex = 0 };
    CHECK(accepted(ascribing({ CoreTypeDeclaration { .type = FuncType {} },
                               CoreImportDeclaration { .module = "lib", .name = "nothing", .type = func },
                               CoreImportDeclaration { .module = "lib", .name = "other", .type = func },
                               CoreExportDeclaration { .name = "f", .type = func } })));
    CHECK(refusalText(ascribing({ CoreTypeDeclaration { .type = FuncType {} } }))
          == "ascribed type of export is not compatible with item's type\nmissing expected import "
             "`lib::nothing`");
    CHECK(refusalText(ascribing({ CoreTypeDeclaration { .type = FuncType {} },
                                  CoreImportDeclaration { .module = "lib", .name = "nothing", .type = func },
                                  CoreExportDeclaration { .name = "g", .type = func } }))
          == "ascribed type of export is not compatible with item's type\nmissing expected export `g`");
}

TEST_CASE("Validator.moreCaps")
{
    // The component functions and the four core spaces wasm-tools caps besides those of
    // Validator.indexSpaceCaps: one past the cap is refused, in its words.
    auto limits = ComponentLimits {};
    limits.maxFunctions = 1;
    limits.maxCoreTables = 1;
    limits.maxCoreMemories = 1;
    limits.maxCoreGlobals = 1;
    limits.maxCoreTags = 1;
    auto functions = ComponentBuilder {};
    auto const type = functions.type(function({}));
    std::ignore = functions.import("a", ExternDesc { .sort = Sort::Func, .index = type });
    std::ignore = functions.import("b", ExternDesc { .sort = Sort::Func, .index = type });
    CHECK(refusalText(functions.pool(), limits) == "functions count exceeds limit of 1");
    CHECK(refusalText(withLibrary().pool(), limits) == "memories count exceeds limit of 1");

    auto module = ModuleBuilder {};
    module.type(FuncType {})
        .table(TableType { .limits = Limits { .min = 1, .max = std::nullopt } })
        .global(GlobalType { .type = I32 }, { 0x41, 0x00 }) // i32.const 0
        .tag(0)
        .exportEntity("table", ExternKind::Table, 0)
        .exportEntity("global", ExternKind::Global, 0)
        .exportEntity("tag", ExternKind::Tag, 0);
    auto const entities = moduleBytes(module);
    auto const twice = [&](std::string const& name, CoreSort sort) {
        auto builder = ComponentBuilder {};
        std::ignore = builder.coreModule(entities);
        std::ignore = builder.coreInstantiate(0, {});
        std::ignore = builder.aliasCoreExport(0, name, sort);
        std::ignore = builder.aliasCoreExport(0, name, sort);
        return builder.pool();
    };
    CHECK(refusalText(twice("table", CoreSort::Table), limits) == "tables count exceeds limit of 1");
    CHECK(refusalText(twice("global", CoreSort::Global), limits) == "globals count exceeds limit of 1");
    CHECK(refusalText(twice("tag", CoreSort::Tag), limits) == "tags count exceeds limit of 1");
}

TEST_CASE("Validator.repeatedOptions")
{
    // check_options (component.rs:2652-2875): every option once, whatever it is.
    auto lowered = withLibrary();
    auto const type = lowered.type(function({}));
    std::ignore = lowered.import("f", ExternDesc { .sort = Sort::Func, .index = type });
    auto const lowering = [&](std::vector<CanonOption> options) {
        auto builder = lowered;
        std::ignore = builder.canonLower(0, std::move(options));
        return builder.pool();
    };
    CHECK(refusalText(lowering({ option(CanonOptionKind::Memory, 0),
                                 option(CanonOptionKind::Realloc, Realloc),
                                 option(CanonOptionKind::Realloc, Realloc) }))
          == "canonical option `realloc` is specified more than once");
    CHECK(refusalText(lowering(
              { option(CanonOptionKind::Callback, Nothing), option(CanonOptionKind::Callback, Nothing) }))
          == "canonical option `callback` is specified more than once");
    auto lifted = withLibrary();
    auto const result = lifted.type(function({}, PrimitiveValueType::U32));
    std::ignore = lifted.canonLift(
        Number,
        { option(CanonOptionKind::PostReturn, One), option(CanonOptionKind::PostReturn, One) },
        result);
    CHECK(refusalText(lifted.pool()) == "canonical option `post-return` is specified more than once");
}

TEST_CASE("Validator.loweredParametersSpill")
{
    // A lowering of more than 16 flat parameters passes them through memory (ComponentFuncType::lower,
    // component_types.rs:1236-1359), which then needs the memory option; the realloc it does not.
    auto const lowering = [](uint32_t params, std::vector<CanonOption> options) {
        auto builder = withLibrary();
        auto const signature = builder.type(function(u32Params(params)));
        std::ignore = builder.import("f", ExternDesc { .sort = Sort::Func, .index = signature });
        std::ignore = builder.canonLower(0, std::move(options));
        return builder.pool();
    };
    CHECK(accepted(lowering(16, {})));
    CHECK(refusalText(lowering(17, {})) == "canonical option `memory` is required");
    CHECK(accepted(lowering(17, { option(CanonOptionKind::Memory, 0) })));
}

namespace
{
/// withLibrary(), then an instance of @p imports inline exports f0, f1, ... of Nothing (@p prefix in
/// place of f), and @p count instantiations of a module importing each of them from "lib".
[[nodiscard]] ComponentPool coreInstantiations(uint32_t imports,
                                               uint32_t count,
                                               std::string const& prefix = "f")
{
    auto importer = ModuleBuilder {};
    importer.type(FuncType {});
    auto exports = std::vector<CoreInlineExport> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, imports))
    {
        importer.importFunction("lib", prefix + std::to_string(index), 0);
        exports.push_back(CoreInlineExport {
            .name = prefix + std::to_string(index), .sort = CoreSort::Func, .index = Nothing });
    }
    auto builder = withLibrary();
    auto const instance = builder.coreInlineExports(std::move(exports));
    auto const module = builder.coreModule(moduleBytes(importer));
    for ([[maybe_unused]] auto const instantiation: std::views::iota(uint32_t { 0 }, count))
        std::ignore = builder.coreInstantiate(module, { { "lib", instance } });
    return builder.pool();
}

/// The core matching steps of library() instantiated: its nine exports measured.
constexpr auto LibrarySteps = uint64_t { 9 };
} // namespace

TEST_CASE("Validator.coreMatchingBudget")
{
    // Every core import looked up and matched, and every export or inline export measured, is a step
    // of maxCoreMatchingSteps, over all of a validation's core instantiations: k instantiations of a
    // module of n imports cost k x n, and twice the instantiations twice that.
    auto const steps = [](uint32_t imports, uint32_t count) {
        auto const result = validated(coreInstantiations(imports, count));
        REQUIRE(result.has_value());
        return (*result)->work.coreMatchingSteps;
    };
    auto const single = steps(100, 10);
    auto const twice = steps(100, 20);
    INFO(std::format("core matching {} at n, {} at 2n", single, twice));
    // Required, not checked: a validation that charges nothing would run the crafted case below unbounded.
    REQUIRE(single == LibrarySteps + 100 + (uint64_t { 10 } * 100));
    REQUIRE(twice - single == uint64_t { 10 } * 100);

    auto limits = ComponentLimits {};
    limits.maxCoreMatchingSteps = static_cast<uint32_t>(single);
    CHECK(validated(coreInstantiations(100, 10), limits).has_value());
    limits.maxCoreMatchingSteps = static_cast<uint32_t>(single - 1);
    auto const refused = refusal(coreInstantiations(100, 10), limits);
    CHECK(exceededLimit(refused) == ComponentLimit::CoreMatchingSteps);
    CHECK(specMessage(refused) == std::format("core matching steps exceed the limit of {}", single - 1));

    // The crafted case: a module of 100'000 imports instantiated 4'095 times is 4 x 10^8 lookups to
    // wasm-tools. An instantiation of it costs 199'990 steps here, a lookup and the bytes of its names'
    // searches each, after the 198'985 of library() and the inline exports: the default budget of 10^7
    // refuses it at its 50th instantiation, a budget of 10^6, which keeps the suite quick and counts the
    // same, at its fifth. Definitions 0-12 are withLibrary()'s eleven, the inline exports and the module.
    limits.maxCoreMatchingSteps = 1'000'000;
    // The instantiations' type sizes (wasm-tools 1.264's instantiate_type_size) refuse it at that very
    // instantiation too; with that budget out of the way, the matching steps do.
    auto const sized = refusal(coreInstantiations(100'000, 4'095), limits);
    CHECK(exceededLimit(sized) == ComponentLimit::TypeSize);
    CHECK(sized.position.definition == 13 + 4);
    limits.maxTypeSize = std::numeric_limits<uint32_t>::max();
    auto const crafted = refusal(coreInstantiations(100'000, 4'095), limits);
    CHECK(exceededLimit(crafted) == ComponentLimit::CoreMatchingSteps);
    CHECK(crafted.position.definition == 13 + 4);
}

TEST_CASE("Validator.subtypingBudgetSpansValidation")
{
    // One relation serves the whole validation: its steps add up over every ascribed export and
    // every instantiation, and running out of them reports maxSubtypingSteps, not a mismatch.
    auto const ascribing = [](uint32_t exports) {
        auto builder = withLibrary();
        for (auto const index: std::views::iota(uint32_t { 0 }, exports))
        {
            auto const type = builder.type(function(u32Params(16)));
            auto const ascribed = builder.type(function(u32Params(16)));
            auto const lifted = builder.canonLift(Wide, {}, type);
            std::ignore = builder.exportItem("f" + std::to_string(index),
                                             Sort::Func,
                                             lifted,
                                             ExternDesc { .sort = Sort::Func, .index = ascribed });
        }
        return builder.pool();
    };
    auto const one = validated(ascribing(1));
    auto const two = validated(ascribing(2));
    REQUIRE(one.has_value());
    REQUIRE(two.has_value());
    auto const single = (*one)->work.subtypingSteps;
    auto const both = (*two)->work.subtypingSteps;
    INFO(std::format("subtyping {} for one export, {} for two", single, both));
    CHECK(single > 0);
    CHECK(both == 2 * single);

    auto limits = ComponentLimits {};
    limits.maxSubtypingSteps = static_cast<uint32_t>(both);
    CHECK(validated(ascribing(2), limits).has_value());
    limits.maxSubtypingSteps = static_cast<uint32_t>(both - 1);
    auto const refused = refusal(ascribing(2), limits);
    CHECK(exceededLimit(refused) == ComponentLimit::SubtypingSteps);
    CHECK(specMessage(refused) == std::format("subtyping steps exceed the limit of {}", both - 1));

    // An instantiation's arguments are checked by the same relation.
    auto child = ComponentBuilder {};
    auto const childType = child.type(function({}));
    std::ignore = child.import("a", ExternDesc { .sort = Sort::Func, .index = childType });
    auto parent = ComponentBuilder {};
    std::ignore = parent.nested(std::move(child));
    auto const parentType = parent.type(function({}));
    std::ignore = parent.import("f", ExternDesc { .sort = Sort::Func, .index = parentType });
    std::ignore = parent.instantiate(0, { { "a", SortIndex { .sort = Sort::Func, .index = 0 } } });
    limits.maxSubtypingSteps = 0;
    CHECK(exceededLimit(refusal(parent.pool(), limits)) == ComponentLimit::SubtypingSteps);
}

TEST_CASE("Validator.exportLookupWork")
{
    // An instance type's exports are indexed by name once per validation: n aliases of an instance of n
    // exports cost the n entries indexed and n lookups, at n as at 2n, never n x n.
    auto const work = [](uint32_t exports) {
        auto declarations = TypeScopeBuilder {};
        auto const type = declarations.type(function({}));
        for (auto const index: std::views::iota(uint32_t { 0 }, exports))
            std::ignore = declarations.exportItem("f" + std::to_string(index),
                                                  ExternDesc { .sort = Sort::Func, .index = type });
        auto builder = ComponentBuilder {};
        auto const instance = builder.instanceType(std::move(declarations));
        std::ignore = builder.import("i", ExternDesc { .sort = Sort::Instance, .index = instance });
        for (auto const index: std::views::iota(uint32_t { 0 }, exports))
            std::ignore = builder.aliasExport(0, "f" + std::to_string(index), Sort::Func);
        auto const result = validated(builder.pool());
        REQUIRE(result.has_value());
        return (*result)->work.exportLookupSteps;
    };
    auto const single = work(500);
    auto const twice = work(1'000);
    INFO(std::format("export lookup work {} at n, {} at 2n", single, twice));
    CHECK(single == uint64_t { 2 } * 500);
    CHECK(twice == 2 * single);
}

TEST_CASE("Validator.coreMatchingChargesNameBytes")
{
    // A lookup compares its name with up to bit_width(n) others: 100 imports of 100 KB names sharing
    // their prefix, instantiated 4'095 times, are 410'000 lookups but 300 GB compared. The names'
    // bytes are charged, so at a fixed count twice the name length is twice the steps.
    auto const steps = [](std::size_t length) {
        auto const result = validated(coreInstantiations(100, 10, std::string(length, 'n')));
        REQUIRE(result.has_value());
        return (*result)->work.coreMatchingSteps;
    };
    auto const single = steps(10'000);
    auto const twice = steps(20'000);
    INFO(std::format("core matching {} at length n, {} at 2n", single, twice));
    // Ten instantiations of 100 imports, each name searched among 100 exports (bit_width 7).
    CHECK(single >= uint64_t { 10 } * 100 * (10'000 * 7 / 64));
    CHECK(twice * 10 >= single * 19);
    CHECK(twice * 10 <= single * 21);
}

namespace
{
/// A canonical built-in of one immediate and no options.
[[nodiscard]] isoline::component::binary::CanonDefinition resourceBuiltin(
    isoline::component::binary::CanonBuiltin which, uint32_t resource)
{
    return isoline::component::binary::CanonDefinition {
        .builtin = which, .immediates = { resource }, .options = {}, .result = {}
    };
}

/// A module of a table of funcref, an immutable i32 global, a tag of [] and a memory, exported as
/// "t", "g", "e" and "m", and functions "floats" of [f32] -> [f64] and "refs" of [i32 funcref] -> [].
[[nodiscard]] Bytes everyKindLibrary()
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = { isoline::binary::F32 }, .results = { isoline::binary::F64 } })
        .type(FuncType { .params = { I32, isoline::binary::FuncRef }, .results = {} })
        .function(1, {}, { 0x20, 0x00, 0xBB }) // f64.promote_f32 (local.get 0)
        .function(2, {}, {})
        .table(TableType { .element = isoline::binary::FuncRef,
                           .limits = Limits { .min = 1, .max = std::nullopt } })
        .global(GlobalType { .type = I32, .mutability = isoline::binary::Mutability::Const }, { 0x41, 0x00 })
        .tag(0)
        .memory(Limits { .min = 1, .max = std::nullopt })
        .exportEntity("t", ExternKind::Table, 0)
        .exportEntity("g", ExternKind::Global, 0)
        .exportEntity("e", ExternKind::Tag, 0)
        .exportEntity("m", ExternKind::Memory, 0)
        .exportFunction("floats", 0)
        .exportFunction("refs", 1);
    return moduleBytes(builder);
}

/// A component instantiating everyKindLibrary() as core instance 0, its exports aliased: core table 0,
/// global 0, tag 0, memory 0, then core functions floats 0 and refs 1.
[[nodiscard]] ComponentBuilder withEveryKind()
{
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(everyKindLibrary());
    std::ignore = builder.coreInstantiate(0, {});
    std::ignore = builder.aliasCoreExport(0, "t", CoreSort::Table);
    std::ignore = builder.aliasCoreExport(0, "g", CoreSort::Global);
    std::ignore = builder.aliasCoreExport(0, "e", CoreSort::Tag);
    std::ignore = builder.aliasCoreExport(0, "m", CoreSort::Memory);
    std::ignore = builder.aliasCoreExport(0, "floats", CoreSort::Func);
    std::ignore = builder.aliasCoreExport(0, "refs", CoreSort::Func);
    return builder;
}
} // namespace

TEST_CASE("Validator.liftsFloatsAndSpellsReferenceTypes")
{
    // ComponentFuncType::lower's flat f32 and f64 (component_types.rs:1236-1359), and a lifting mismatch
    // spelling a list of two types, a reference among them, as Rust's Debug of ValType does.
    auto floats = withEveryKind();
    auto const promote = floats.type(
        function({ LabeledType { .label = "a", .type = PrimitiveValueType::F32 } }, PrimitiveValueType::F64));
    std::ignore = floats.canonLift(0, {}, promote);
    CHECK(accepted(floats.pool()));

    auto refs = withEveryKind();
    auto const pair = refs.type(function({ LabeledType { .label = "a", .type = PrimitiveValueType::U32 },
                                           LabeledType { .label = "b", .type = PrimitiveValueType::U32 } }));
    std::ignore = refs.canonLift(1, {}, pair);
    CHECK(
        refusalText(refs.pool())
        == "lowered parameter types `[I32, I32]` do not match parameter types `[I32, Ref(funcref)]` of core "
           "function 1");
}

TEST_CASE("Validator.coreInlineExportsOfEveryKind")
{
    // instantiate_core_exports (component.rs:3633-3721) of a table, a global and a tag, which a module
    // then imports from the instance (instantiate_core_module's matching).
    auto const importer = [](GlobalType global) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {})
            .importTable("lib",
                         "t",
                         TableType { .element = isoline::binary::FuncRef,
                                     .limits = Limits { .min = 1, .max = std::nullopt } })
            .importGlobal("lib", "g", global)
            .importTag("lib", "e", 0)
            .importMemory("lib", "m", Limits { .min = 1, .max = std::nullopt });
        return moduleBytes(builder);
    };
    auto const instantiating = [&](GlobalType global) {
        auto builder = withEveryKind();
        std::ignore = builder.coreInlineExports(
            { CoreInlineExport { .name = "t", .sort = CoreSort::Table, .index = 0 },
              CoreInlineExport { .name = "g", .sort = CoreSort::Global, .index = 0 },
              CoreInlineExport { .name = "e", .sort = CoreSort::Tag, .index = 0 },
              CoreInlineExport { .name = "m", .sort = CoreSort::Memory, .index = 0 } });
        std::ignore = builder.coreModule(importer(global));
        std::ignore = builder.coreInstantiate(1, { { "lib", 1 } });
        return builder.pool();
    };
    CHECK(accepted(
        instantiating(GlobalType { .type = I32, .mutability = isoline::binary::Mutability::Const })));
    CHECK(
        refusalText(instantiating(GlobalType { .type = I32, .mutability = isoline::binary::Mutability::Var }))
        == "type mismatch for export `g` of module instantiation argument `lib`\nglobal types differ in "
           "mutability");

    for (auto const& [sort, text]:
         { std::pair { CoreSort::Global, "unknown global 5: global index out of bounds" },
           std::pair { CoreSort::Tag, "unknown tag 5: tag index out of bounds" } })
    {
        INFO(text);
        auto builder = withEveryKind();
        std::ignore =
            builder.coreInlineExports({ CoreInlineExport { .name = "x", .sort = sort, .index = 5 } });
        CHECK(refusalText(builder.pool()) == text);
    }
}

TEST_CASE("Validator.coreFunctionTypesNameEarlierTypes")
{
    // add_core_type (component.rs:510-534): a concrete reference of a core function type names an earlier
    // core type of the scope, which must be a function type.
    auto const typed = [](std::vector<CoreTypeDefinition> types) {
        auto builder = ComponentBuilder {};
        for (auto& type: types)
            std::ignore = builder.coreType(std::move(type));
        return builder.pool();
    };
    auto const takes = [](uint32_t index) {
        return CoreTypeDefinition {
            .type =
                FuncType {
                    .params = { isoline::binary::concreteRef(index, isoline::binary::Nullable::No) },
                    .results = { isoline::binary::concreteRef(index, isoline::binary::Nullable::Yes) } }
        };
    };
    auto const accepted = validated(typed({ CoreTypeDefinition { .type = FuncType {} }, takes(0) }));
    REQUIRE(accepted.has_value());
    CHECK(refusalText(typed({ takes(4) })) == "unknown type 4: type index out of bounds");
    CHECK(refusalText(typed({ CoreTypeDefinition { .type = CoreModuleTypeDefinition {} }, takes(0) }))
          == "type index 0 is a module type, not a sub type");
}

TEST_CASE("Validator.moduleTypeDeclarations")
{
    // create_module_type (component.rs:2987-3045) and Module::check_type_ref (core.rs:680-930): a type
    // space of the module type's own, outer aliases of this scope and the enclosing one, and imports of
    // every kind checked by the core rules.
    using isoline::component::binary::CoreModuleDeclaration;
    auto const moduleType = [](std::vector<CoreModuleDeclaration> declarations,
                               ComponentLimits const& limits = {}) {
        auto builder = ComponentBuilder {};
        std::ignore =
            builder.coreType(CoreTypeDefinition { .type = FuncType { .params = { I32 }, .results = {} } });
        std::ignore = builder.coreType(CoreTypeDefinition {
            .type = CoreModuleTypeDefinition { .declarations = std::move(declarations) } });
        return validated(builder.pool(), limits);
    };
    auto const importing = [](CoreExternType type) {
        return CoreImportDeclaration { .module = "m", .name = "x", .type = type };
    };
    auto const global = [](isoline::binary::ValueType type) {
        return CoreExternType { .kind = ExternKind::Global,
                                .global = GlobalType { .type = type,
                                                       .mutability = isoline::binary::Mutability::Var } };
    };
    auto const memory = [](Limits limits) {
        return CoreExternType { .kind = ExternKind::Memory,
                                .memory = isoline::binary::MemoryType { .limits = limits } };
    };
    auto const message = [](Validated const& result) {
        REQUIRE_FALSE(result.has_value());
        return specMessage(result.error());
    };
    auto const every = moduleType(
        { CoreTypeDeclaration { .type = FuncType {} },
          CoreOuterAliasDeclaration { .outerCount = 0, .outerIndex = 0 },
          CoreOuterAliasDeclaration { .outerCount = 1, .outerIndex = 0 },
          importing(global(I32)),
          CoreImportDeclaration { .module = "m", .name = "y", .type = memory(Limits { .min = 1, .max = 2 }) },
          CoreExportDeclaration { .name = "f",
                                  .type = CoreExternType { .kind = ExternKind::Func, .typeIndex = 2 } } });
    REQUIRE(every.has_value());
    CHECK(message(moduleType({ CoreOuterAliasDeclaration { .outerCount = 0, .outerIndex = 3 } }))
          == "unknown type 3: type index out of bounds");
    CHECK(message(moduleType({ CoreOuterAliasDeclaration { .outerCount = 1, .outerIndex = 7 } }))
          == "unknown type 7: type index out of bounds");
    CHECK(message(moduleType(
              { importing(global(isoline::binary::concreteRef(9, isoline::binary::Nullable::Yes))) }))
          == "unknown type 9: type index out of bounds");
    CHECK(message(moduleType({ importing(memory(Limits { .min = 1, .max = 65537 })) }))
          == "memory size must be at most 0x10000 65536-byte pages");

    // The module type's own type space counts toward maxTypes, by a declaration or an alias; and its
    // type size toward maxTypeSize, by its imports and its exports (Module::type_size).
    auto limits = ComponentLimits {};
    limits.maxTypes = 2;
    for (auto const& third:
         { CoreModuleDeclaration { CoreTypeDeclaration { .type = FuncType {} } },
           CoreModuleDeclaration { CoreOuterAliasDeclaration { .outerCount = 0, .outerIndex = 0 } } })
    {
        auto const refused = moduleType({ CoreTypeDeclaration { .type = FuncType {} },
                                          CoreTypeDeclaration { .type = FuncType {} },
                                          third },
                                        limits);
        REQUIRE_FALSE(refused.has_value());
        CHECK(exceededLimit(refused.error()) == ComponentLimit::Types);
    }
    auto const tableOf = [] {
        return CoreExternType { .kind = ExternKind::Table,
                                .table = TableType { .element = isoline::binary::FuncRef,
                                                     .limits = Limits { .min = 0, .max = std::nullopt } } };
    };
    auto sized = ComponentLimits {};
    sized.maxTypeSize = 3;
    for (auto const& second:
         { CoreModuleDeclaration { CoreImportDeclaration { .module = "m", .name = "b", .type = tableOf() } },
           CoreModuleDeclaration { CoreExportDeclaration { .name = "b", .type = tableOf() } } })
    {
        auto const refused = moduleType(
            { CoreImportDeclaration { .module = "m", .name = "a", .type = tableOf() }, second }, sized);
        REQUIRE_FALSE(refused.has_value());
        CHECK(exceededLimit(refused.error()) == ComponentLimit::TypeSize);
    }
    auto const exportsOnly = moduleType({ CoreExportDeclaration { .name = "a", .type = tableOf() },
                                          CoreExportDeclaration { .name = "b", .type = tableOf() } },
                                        sized);
    REQUIRE_FALSE(exportsOnly.has_value());
    CHECK(exceededLimit(exportsOnly.error()) == ComponentLimit::TypeSize);

    // A declared type of a reference past the module type's space, and a tag of an unknown type.
    CHECK(
        message(moduleType({ CoreTypeDeclaration {
            .type = FuncType { .params = { isoline::binary::concreteRef(9, isoline::binary::Nullable::Yes) },
                               .results = {} } } }))
        == "unknown type 9: type index out of bounds");
    CHECK(message(moduleType({ importing(CoreExternType { .kind = ExternKind::Tag, .typeIndex = 9 }) }))
          == "unknown type 9: type index out of bounds");
}

TEST_CASE("Validator.exportAliasNamesTheSortExpected")
{
    // alias_instance_export (component.rs:3813-3861): an export of another sort than the alias's,
    // named by ComponentExternalKind::desc; an instance exporting a module, a component, a function and
    // a type.
    auto const aliasing = [](std::string name, Sort sort) {
        auto builder = ComponentBuilder {};
        auto const signature = builder.type(function({}));
        auto const imported = builder.import("f", ExternDesc { .sort = Sort::Func, .index = signature });
        auto const list = builder.type(defined(ListType { .element = PrimitiveValueType::U32 }));
        auto const module = builder.coreModule(modulePreamble());
        auto const component = builder.nested(ComponentBuilder {});
        auto const instance =
            builder.inlineInstance({ { "f", SortIndex { .sort = Sort::Func, .index = imported } },
                                     { "t", SortIndex { .sort = Sort::Type, .index = list } },
                                     { "m", SortIndex { .sort = Sort::CoreModule, .index = module } },
                                     { "c", SortIndex { .sort = Sort::Component, .index = component } } });
        std::ignore = builder.aliasExport(instance, std::move(name), sort);
        return builder.pool();
    };
    CHECK(accepted(aliasing("c", Sort::Component)));
    CHECK(refusalText(aliasing("f", Sort::Type)) == "export `f` for instance 0 is not a type");
    CHECK(refusalText(aliasing("t", Sort::CoreModule)) == "export `t` for instance 0 is not a module");
    CHECK(refusalText(aliasing("m", Sort::Component)) == "export `m` for instance 0 is not a component");
    CHECK(refusalText(aliasing("c", Sort::Func)) == "export `c` for instance 0 is not a func");
}

TEST_CASE("Validator.exportItemsAndAscriptions")
{
    // component_export_section (validator.rs:1363-1392): the item, then the type ascribed to it.
    auto past = ComponentBuilder {};
    std::ignore = past.exportItem("t", Sort::Type, 9);
    CHECK(refusalText(past.pool()) == "unknown type 9: type index out of bounds");
    auto badAscription = ComponentBuilder {};
    auto const signature = badAscription.type(function({}));
    auto const imported = badAscription.import("f", ExternDesc { .sort = Sort::Func, .index = signature });
    std::ignore =
        badAscription.exportItem("g", Sort::Func, imported, ExternDesc { .sort = Sort::Func, .index = 9 });
    CHECK(refusalText(badAscription.pool()) == "unknown type 9: type index out of bounds");
    auto component = ComponentBuilder {};
    std::ignore = component.exportItem("c", Sort::Component, component.nested(ComponentBuilder {}));
    CHECK(accepted(component.pool()));
}

TEST_CASE("Validator.canonIndicesChecked")
{
    // Each built-in's operands, out of bounds (lift_function, lower_function, resource_new/drop/rep).
    using isoline::component::binary::CanonBuiltin;
    auto lift = withLibrary();
    std::ignore = lift.canonLift(Nothing, {}, 9);
    CHECK(refusalText(lift.pool()) == "unknown type 9: type index out of bounds");
    auto postReturn = withLibrary();
    auto const result = postReturn.type(function({}, PrimitiveValueType::U32));
    std::ignore = postReturn.canonLift(Number, { option(CanonOptionKind::PostReturn, 99) }, result);
    CHECK(refusalText(postReturn.pool()) == "unknown core function 99: function index out of bounds");
    auto lower = withLibrary();
    std::ignore = lower.canonLower(9, {});
    CHECK(refusalText(lower.pool()) == "unknown function 9: function index out of bounds");
    for (auto const which:
         { CanonBuiltin::ResourceNew, CanonBuiltin::ResourceDrop, CanonBuiltin::ResourceRep })
    {
        auto builder = ComponentBuilder {};
        std::ignore = builder.canon(resourceBuiltin(which, 9));
        CHECK(refusalText(builder.pool()) == "unknown type 9: type index out of bounds");
    }
}

TEST_CASE("Validator.coreInstancesChecked")
{
    // instance_section's room (validator.rs:1091-1115), then the module instantiated.
    auto limits = ComponentLimits {};
    limits.maxInstances = 0;
    auto const capped = validated(withLibrary().pool(), limits);
    REQUIRE_FALSE(capped.has_value());
    CHECK(exceededLimit(capped.error()) == ComponentLimit::Instances);
    auto unknown = ComponentBuilder {};
    std::ignore = unknown.coreInstantiate(5, {});
    CHECK(refusalText(unknown.pool()) == "unknown module 5: module index out of bounds");
    auto outer = ComponentBuilder {};
    auto inner = ComponentBuilder {};
    std::ignore = inner.aliasOuter(Sort::CoreType, 1, 9);
    std::ignore = outer.nested(std::move(inner));
    CHECK(refusalText(outer.pool()) == "unknown type 9: type index out of bounds");
}

TEST_CASE("Validator.visibilityOfExportedTypes")
{
    // validate_and_register_named_types (component.rs:816-913) and the all_valtypes_named rules
    // (component.rs:915-1045, component_types.rs:3108-3165): what an exported type names.
    auto const exportedType = [](auto define) {
        auto builder = ComponentBuilder {};
        auto const resource = builder.resource();
        std::ignore = builder.exportItem("r", Sort::Type, resource);
        std::ignore = builder.exportItem("t", Sort::Type, define(builder, resource + 1));
        return builder.pool();
    };
    // Flags and enums name nothing; a handle names its resource, here exported.
    CHECK(accepted(exportedType([](ComponentBuilder& builder, uint32_t) {
        return builder.type(defined(isoline::component::binary::FlagsType { .labels = { "a" } }));
    })));
    CHECK(accepted(exportedType([](ComponentBuilder& builder, uint32_t) {
        return builder.type(defined(isoline::component::binary::EnumType { .labels = { "a" } }));
    })));
    CHECK(accepted(exportedType([](ComponentBuilder& builder, uint32_t resource) {
        return builder.type(defined(OwnType { .resource = resource }));
    })));
    // A function type, and a tuple of one list twice (typeNamed() meets the list twice in one query).
    CHECK(accepted(exportedType([](ComponentBuilder& builder, uint32_t) {
        auto const list = builder.type(defined(ListType { .element = PrimitiveValueType::U32 }));
        auto const pair = builder.type(
            defined(isoline::component::binary::TupleType { .elements = { at(list), at(list) } }));
        return builder.type(function({ LabeledType { .label = "p", .type = at(pair) } }));
    })));

    // An instance type, whose exports are named within it: a nested instance, an instance type and a
    // function type bound as types, a function of a record it exports.
    auto const instanceOf = [](bool recordExported) {
        auto builder = ComponentBuilder {};
        auto nestedDeclarations = TypeScopeBuilder {};
        auto const nestedType = builder.instanceType(std::move(nestedDeclarations));
        auto declarations = TypeScopeBuilder {};
        auto const nested = declarations.aliasOuter(Sort::Type, 1, nestedType);
        std::ignore = declarations.exportItem("n", ExternDesc { .sort = Sort::Instance, .index = nested });
        std::ignore = declarations.exportItem(
            "nt", ExternDesc { .sort = Sort::Type, .index = nested, .bound = TypeBound::Equal });
        auto const record = declarations.type(defined(
            RecordType { .fields = { LabeledType { .label = "a", .type = PrimitiveValueType::U32 } } }));
        auto named = record;
        if (recordExported)
            named = declarations.exportItem(
                "rec", ExternDesc { .sort = Sort::Type, .index = record, .bound = TypeBound::Equal });
        auto const take = declarations.type(function({ LabeledType { .label = "x", .type = at(named) } }));
        std::ignore = declarations.exportItem(
            "ft", ExternDesc { .sort = Sort::Type, .index = take, .bound = TypeBound::Equal });
        std::ignore = declarations.exportItem("f", ExternDesc { .sort = Sort::Func, .index = take });
        auto const instanceType = builder.instanceType(std::move(declarations));
        std::ignore = builder.exportItem("i", Sort::Type, instanceType);
        return builder.pool();
    };
    CHECK(accepted(instanceOf(true)));
    CHECK(refusalText(instanceOf(false)) == "type not valid to be used as export");

    // An exported instance whose function, lifted here, names an unexported record, within an
    // instance it exports.
    auto unnamed = withLibrary();
    auto const record = unnamed.type(
        defined(RecordType { .fields = { LabeledType { .label = "a", .type = PrimitiveValueType::U32 } } }));
    auto const take = unnamed.type(function({ LabeledType { .label = "x", .type = at(record) } }));
    auto const lifted = unnamed.canonLift(One, {}, take);
    auto const inner = unnamed.inlineInstance({ { "f", SortIndex { .sort = Sort::Func, .index = lifted } } });
    auto const outer =
        unnamed.inlineInstance({ { "inner", SortIndex { .sort = Sort::Instance, .index = inner } } });
    std::ignore = unnamed.exportItem("outer", Sort::Instance, outer);
    CHECK(refusalText(unnamed.pool()) == "instance not valid to be used as export");

    // An instance of inline exports names each export as an extern name.
    auto badName = ComponentBuilder {};
    auto const list = badName.type(defined(ListType { .element = PrimitiveValueType::U32 }));
    std::ignore = badName.inlineInstance({ { "A B", SortIndex { .sort = Sort::Type, .index = list } } });
    CHECK(refusalText(badName.pool())
          == "export name `A B` is not a valid extern name\n`A B` is not in kebab case");
}

TEST_CASE("Validator.exportedResourcePaths")
{
    // explicit_resource_paths (component_types.rs:3034-3106): a local resource is found past an exported
    // instance that holds none; and a component exported whose type defines a resource of its own.
    auto builder = ComponentBuilder {};
    auto const resource = builder.resource();
    auto const signature = builder.type(function({}));
    auto const imported = builder.import("f", ExternDesc { .sort = Sort::Func, .index = signature });
    auto const plain =
        builder.inlineInstance({ { "f", SortIndex { .sort = Sort::Func, .index = imported } } });
    auto const holding =
        builder.inlineInstance({ { "r", SortIndex { .sort = Sort::Type, .index = resource } } });
    std::ignore = builder.exportItem("plain", Sort::Instance, plain);
    std::ignore = builder.exportItem("holding", Sort::Instance, holding);
    auto const validatedPaths = validated(builder.pool());
    REQUIRE(validatedPaths.has_value());
    auto const& type = (**validatedPaths).type;
    REQUIRE(type.definedResources.size() == 1);
    CHECK(type.definedResources.front().path == std::vector<uint32_t> { 1, 0 });

    auto outer = ComponentBuilder {};
    auto child = ComponentBuilder {};
    std::ignore = child.exportItem("r", Sort::Type, child.resource());
    std::ignore = outer.exportItem("c", Sort::Component, outer.nested(std::move(child)));
    auto const nested = validated(outer.pool());
    REQUIRE(nested.has_value());
    REQUIRE((**nested).type.exports.size() == 1);
    auto const* exportedComponent =
        std::get_if<isoline::component::types::ComponentTypeId>(&(**nested).type.exports.front().type);
    REQUIRE(exportedComponent != nullptr);
    auto const& childType = (**nested).types[*exportedComponent];
    REQUIRE(childType.definedResources.size() == 1);
    CHECK(childType.definedResources.front().path == std::vector<uint32_t> { 0 });
    CHECK((**nested).type.definedResources.empty());
}

TEST_CASE("Validator.exportedInstanceTypesMintResources")
{
    // prepare_instance_export (component.rs:1060-1168): a component type's export of an instance type
    // defining a resource defines a fresh one at its path; and the component type's exports are capped.
    auto const componentType = [](ComponentLimits const& limits) {
        auto builder = ComponentBuilder {};
        auto instanceDeclarations = TypeScopeBuilder {};
        std::ignore = instanceDeclarations.exportItem(
            "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
        auto declarations = TypeScopeBuilder {};
        auto const instanceType = declarations.instanceType(std::move(instanceDeclarations));
        std::ignore =
            declarations.exportItem("i", ExternDesc { .sort = Sort::Instance, .index = instanceType });
        std::ignore = builder.componentType(std::move(declarations));
        return validated(builder.pool(), limits);
    };
    auto const minted = componentType({});
    REQUIRE(minted.has_value());
    auto const& types = (**minted).types;
    auto const& declared = types[isoline::component::types::ComponentTypeId { .value = 0 }];
    REQUIRE(declared.exports.size() == 1);
    REQUIRE(declared.definedResources.size() == 1);
    CHECK(declared.definedResources.front().path == std::vector<uint32_t> { 0, 0 });
    // The export is the instance type with the fresh resource in place of the declared one.
    auto const* exported =
        std::get_if<isoline::component::types::InstanceTypeId>(&declared.exports.front().type);
    REQUIRE(exported != nullptr);
    CHECK(types[*exported].definedResources.empty());
    auto const& bound =
        std::get<isoline::component::types::TypeExtern>(types[*exported].exports.front().type);
    CHECK(bound.type == isoline::component::types::AnyTypeId { declared.definedResources.front().resource });
    auto limits = ComponentLimits {};
    limits.maxExports = 0;
    auto const capped = componentType(limits);
    REQUIRE_FALSE(capped.has_value());
    CHECK(exceededLimit(capped.error()) == ComponentLimit::Exports);
}

TEST_CASE("Validator.resourceFunctionNamesItsResource")
{
    // validate_resource_name (component.rs:4885-5090): an exported method on a resource that only an
    // import names has no name among the exports.
    auto builder = ComponentBuilder {};
    auto const resource =
        builder.import("r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    auto const handle = builder.type(defined(BorrowType { .resource = resource }));
    auto const method = builder.type(function({ LabeledType { .label = "self", .type = at(handle) } }));
    auto const imported = builder.import("f", ExternDesc { .sort = Sort::Func, .index = method });
    std::ignore = builder.exportItem("[method]r.f", Sort::Func, imported);
    CHECK(refusalText(builder.pool())
          == "export name `[method]r.f` is not valid\nresource used in function does not have a name in this "
             "context");
}

namespace
{
/// A component of every kind of definition the caps count: core instances of instantiations and of
/// inline exports of every core sort, core function and module types, resources and their built-ins,
/// a lifted and a lowered function, a nested component instantiated, an instance of inline exports, a
/// component type exporting an instance type that defines a resource, and exports of each sort, one of
/// them ascribed a type.
[[nodiscard]] ComponentPool everyCountedDefinition()
{
    using isoline::component::binary::CanonBuiltin;
    using isoline::component::binary::CoreModuleDeclaration;
    auto builder = withEveryKind();
    std::ignore = builder.coreInlineExports(
        { CoreInlineExport { .name = "t", .sort = CoreSort::Table, .index = 0 },
          CoreInlineExport { .name = "g", .sort = CoreSort::Global, .index = 0 },
          CoreInlineExport { .name = "e", .sort = CoreSort::Tag, .index = 0 },
          CoreInlineExport { .name = "m", .sort = CoreSort::Memory, .index = 0 },
          CoreInlineExport { .name = "floats", .sort = CoreSort::Func, .index = 0 } });
    auto importer = ModuleBuilder {};
    importer.type(FuncType { .params = { isoline::binary::F32 }, .results = { isoline::binary::F64 } })
        .type(FuncType {})
        .importFunction("lib", "floats", 0)
        .importTable("lib",
                     "t",
                     TableType { .element = isoline::binary::FuncRef,
                                 .limits = Limits { .min = 1, .max = std::nullopt } })
        .importGlobal(
            "lib", "g", GlobalType { .type = I32, .mutability = isoline::binary::Mutability::Const })
        .importTag("lib", "e", 1)
        .importMemory("lib", "m", Limits { .min = 1, .max = std::nullopt });
    std::ignore = builder.coreModule(moduleBytes(importer));
    std::ignore = builder.coreInstantiate(1, { { "lib", 1 } });

    std::ignore = builder.coreType(CoreTypeDefinition { .type = FuncType {} });
    std::ignore = builder.coreType(CoreTypeDefinition {
        .type = FuncType { .params = { isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes) },
                           .results = {} } });
    std::ignore = builder.coreType(CoreTypeDefinition {
        .type = CoreModuleTypeDefinition {
            .declarations = {
                CoreModuleDeclaration { CoreTypeDeclaration { .type = FuncType {} } },
                CoreModuleDeclaration { CoreOuterAliasDeclaration { .outerCount = 1, .outerIndex = 1 } },
                CoreModuleDeclaration { CoreImportDeclaration {
                    .module = "m",
                    .name = "f",
                    .type = CoreExternType { .kind = ExternKind::Func, .typeIndex = 1 } } },
                CoreModuleDeclaration { CoreExportDeclaration {
                    .name = "g",
                    .type = CoreExternType { .kind = ExternKind::Func, .typeIndex = 0 } } } } } });

    auto const resource = builder.resource();
    for (auto const which:
         { CanonBuiltin::ResourceNew, CanonBuiltin::ResourceDrop, CanonBuiltin::ResourceRep })
        std::ignore = builder.canon(resourceBuiltin(which, resource));
    auto const promote = builder.type(
        function({ LabeledType { .label = "a", .type = PrimitiveValueType::F32 } }, PrimitiveValueType::F64));
    auto const lifted = builder.canonLift(0, {}, promote);
    std::ignore = builder.canonLower(lifted, {});

    auto child = ComponentBuilder {};
    std::ignore = child.exportItem("r", Sort::Type, child.resource());
    auto const component = builder.nested(std::move(child));
    auto const instance = builder.instantiate(component, {});
    auto const inlined =
        builder.inlineInstance({ { "f", SortIndex { .sort = Sort::Func, .index = lifted } },
                                 { "i", SortIndex { .sort = Sort::Instance, .index = instance } } });

    auto instanceDeclarations = TypeScopeBuilder {};
    std::ignore = instanceDeclarations.exportItem(
        "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    auto declarations = TypeScopeBuilder {};
    auto const instanceType = declarations.instanceType(std::move(instanceDeclarations));
    std::ignore = declarations.exportItem("i", ExternDesc { .sort = Sort::Instance, .index = instanceType });
    std::ignore = builder.componentType(std::move(declarations));

    std::ignore = builder.exportItem("r", Sort::Type, resource);
    std::ignore =
        builder.exportItem("f", Sort::Func, lifted, ExternDesc { .sort = Sort::Func, .index = promote });
    std::ignore = builder.exportItem("c", Sort::Component, component);
    std::ignore = builder.exportItem("i", Sort::Instance, inlined);
    return builder.pool();
}

/// One cap of ComponentLimits: the limit it reports and its field.
struct CapRow
{
    ComponentLimit limit;
    uint32_t ComponentLimits::* field;
    uint32_t needed = 0; ///< The least value of the cap that accepts the component.
};

/// Validates @p pool under @p row's cap at 0, 1, … until it is accepted: each value below that is
/// refused by that cap, and the first one accepted is the row's.
void checkRefusedBelowNeed(ComponentPool const& pool, CapRow const& row)
{
    INFO(std::format("limit {}", static_cast<int>(row.limit)));
    auto limits = ComponentLimits {};
    auto needed = std::optional<uint32_t> {};
    for (auto const cap: std::views::iota(uint32_t { 0 }, uint32_t { 100'000 }))
    {
        limits.*row.field = cap;
        auto const result = validated(pool, limits);
        if (result)
        {
            needed = cap;
            break;
        }
        if (exceededLimit(result.error()) != row.limit)
        {
            FAIL_CHECK(std::format("refused at {} otherwise: {}", cap, specMessage(result.error())));
            return;
        }
    }
    REQUIRE(needed.has_value());
    CHECK(*needed == row.needed);
}
} // namespace

TEST_CASE("Validator.everyCapRefusesAtEveryCount")
{
    // Each cap the validator enforces, at every value below what the component takes: refused, and by
    // that cap, wherever its count falls; at what it takes, accepted. What it takes, by count: 2 core
    // modules; 2 components (the nested one and its export); 6 instances (3 core, the instantiation,
    // the inline one and its export); 8 functions (2 aliased core ones, 3 resource built-ins, the
    // lowering, the lifting and its export); 4 exports; one core table, memory, global and tag.
    //
    // The measured caps, by the definition that binds each (a size or depth cap accepts at one past the
    // largest measure, as it refuses `size >= cap` and `depth > cap`):
    // - TypeSize 27: the type sizes the instantiations charge to one budget (wasm-tools 1.264's
    //   instantiate_type_size), 26, outgrow the largest type, everyKindLibrary()'s module type (1 + 1 each
    //   for t, g and m, 2 for the tag e, sized as its function type [] -> [], and 2 + 1 + 1 for floats and
    //   2 + 2 + 0 for refs: 14), which its instantiation charges with the importer's and the nested
    //   component's types.
    // - TypeDepth 4: the root's export "i" of the inline instance, which is 3 deep over the instantiated
    //   instance's 2 over its resource "r"'s 1; the root's own measure takes in each export, so 4.
    // - Types 7: the three core types, the resource, the function type `promote`, the component type and
    //   the export of the resource "r", which adds a type of its own.
    // - ResourceTypes 5: the root's resource, the nested component's, the fresh one its instantiation
    //   mints, the instance type's abstract "r", and the one the component type's export of that
    //   instance type mints.
    // - SubtypingSteps 4: the ascription of `promote` to the export "f", a step for the function, its
    //   parameter's name, the parameter f32 and the result f64 (names under 64 bytes add none).
    // - SubstitutedTypes 4: 1 + its 1 export each for the two substituted instances, the nested
    //   component's instantiation and the component type's exported instance.
    // - CoreMatchingSteps 16: 6 for the library's instantiation (a step per export), 5 for the inline
    //   exports (a step per name) and 5 for the importer's instantiation (a step per import); the
    //   names' bytes add none at these lengths.
    auto const pool = everyCountedDefinition();
    REQUIRE(accepted(pool));
    auto const rows = std::vector<CapRow> {
        { .limit = ComponentLimit::TypeSize, .field = &ComponentLimits::maxTypeSize, .needed = 27 },
        { .limit = ComponentLimit::TypeDepth, .field = &ComponentLimits::maxTypeDepth, .needed = 4 },
        { .limit = ComponentLimit::Types, .field = &ComponentLimits::maxTypes, .needed = 7 },
        { .limit = ComponentLimit::ResourceTypes, .field = &ComponentLimits::maxResourceTypes, .needed = 5 },
        { .limit = ComponentLimit::SubtypingSteps,
          .field = &ComponentLimits::maxSubtypingSteps,
          .needed = 4 },
        { .limit = ComponentLimit::SubstitutedTypes,
          .field = &ComponentLimits::maxSubstitutedTypes,
          .needed = 4 },
        { .limit = ComponentLimit::Modules, .field = &ComponentLimits::maxModules, .needed = 2 },
        { .limit = ComponentLimit::Components, .field = &ComponentLimits::maxComponents, .needed = 2 },
        { .limit = ComponentLimit::Instances, .field = &ComponentLimits::maxInstances, .needed = 6 },
        { .limit = ComponentLimit::Functions, .field = &ComponentLimits::maxFunctions, .needed = 8 },
        { .limit = ComponentLimit::Exports, .field = &ComponentLimits::maxExports, .needed = 4 },
        { .limit = ComponentLimit::CoreTables, .field = &ComponentLimits::maxCoreTables, .needed = 1 },
        { .limit = ComponentLimit::CoreMemories, .field = &ComponentLimits::maxCoreMemories, .needed = 1 },
        { .limit = ComponentLimit::CoreGlobals, .field = &ComponentLimits::maxCoreGlobals, .needed = 1 },
        { .limit = ComponentLimit::CoreTags, .field = &ComponentLimits::maxCoreTags, .needed = 1 },
        { .limit = ComponentLimit::CoreMatchingSteps,
          .field = &ComponentLimits::maxCoreMatchingSteps,
          .needed = 16 },
    };
    for (auto const& row: rows)
        checkRefusedBelowNeed(pool, row);

    // The measure of an instance, a core one instantiated or of inline exports, or a component one of
    // inline exports: its depth over its exports', and its size their sum, which outgrows any one of
    // them when one entity is exported many times.
    // - instantiated 15/2: the instance of everyKindLibrary() is 1 + its entries' 13 = 14, as large as
    //   the module type, which is measured first and so refuses first; 2 deep over its entries.
    // - core inline 82/2: 1 + 20 exports of floats at 2 + 1 + 1 each = 81; 2 deep.
    // - component inline 62/3: 1 + 20 exports of the lifted `promote` at 1 + f32 + f64 each = 61; 3 deep,
    //   over the function's 2 over its primitives' 1.
    auto instantiated = withEveryKind();
    auto coreInline = withEveryKind();
    auto inlineExports = std::vector<CoreInlineExport> {};
    for (auto const index: std::views::iota(0, 20))
        inlineExports.push_back(
            CoreInlineExport { .name = std::format("f{}", index), .sort = CoreSort::Func, .index = 0 });
    std::ignore = coreInline.coreInlineExports(std::move(inlineExports));
    auto componentInline = withEveryKind();
    auto const promote = componentInline.type(
        function({ LabeledType { .label = "a", .type = PrimitiveValueType::F32 } }, PrimitiveValueType::F64));
    auto const lifted = componentInline.canonLift(0, {}, promote);
    auto items = std::vector<std::pair<std::string, SortIndex>> {};
    for (auto const index: std::views::iota(0, 20))
        items.emplace_back(std::format("f{}", index), SortIndex { .sort = Sort::Func, .index = lifted });
    std::ignore = componentInline.inlineInstance(std::move(items));
    struct InstanceRow
    {
        std::string_view name;
        ComponentBuilder const* builder;
        uint32_t typeSize;  ///< The least maxTypeSize that accepts it.
        uint32_t typeDepth; ///< The least maxTypeDepth that accepts it.
    };
    for (auto const& row:
         { InstanceRow { .name = "instantiated", .builder = &instantiated, .typeSize = 15, .typeDepth = 2 },
           InstanceRow { .name = "core inline", .builder = &coreInline, .typeSize = 82, .typeDepth = 2 },
           InstanceRow {
               .name = "component inline", .builder = &componentInline, .typeSize = 62, .typeDepth = 3 } })
    {
        INFO(row.name);
        auto const instancePool = row.builder->pool();
        checkRefusedBelowNeed(instancePool,
                              { .limit = ComponentLimit::TypeSize,
                                .field = &ComponentLimits::maxTypeSize,
                                .needed = row.typeSize });
        checkRefusedBelowNeed(instancePool,
                              { .limit = ComponentLimit::TypeDepth,
                                .field = &ComponentLimits::maxTypeDepth,
                                .needed = row.typeDepth });
    }
}

TEST_CASE("Validator.declaredCoreTypesKeepToTheEngine")
{
    // A declared core type (a core module type's, or a component's own core function type) needs the
    // core feature wasmparser checks it for, the engine's (ICoreModuleValidator::coreFeatures()): each
    // gate refuses without its feature, in wasmparser's words, and admits with every feature.
    using isoline::Feature;
    using isoline::FeatureSet;
    using isoline::binary::AbstractHeapType;
    using isoline::binary::AddressType;
    using isoline::binary::Nullable;
    using isoline::binary::ValueKind;
    using isoline::component::binary::CoreModuleDeclaration;
    using isoline::component::validate::CoreFeatureGate;
    using isoline::component::validate::CoreFeatureGateTable;
    using isoline::component::validate::requiredCoreFeature;
    using isoline::component::validate::ValidationErrorCode;
    auto const reference = [](AbstractHeapType heap, Nullable nullable = Nullable::Yes) {
        return isoline::binary::ValueType { .kind = ValueKind::Ref,
                                            .nullable = nullable,
                                            .heap = { .kind = heap, .typeIndex = 0 } };
    };
    auto const importing = [](CoreExternType type) {
        return std::vector<CoreModuleDeclaration> { CoreTypeDeclaration { .type = FuncType {} },
                                                    CoreImportDeclaration {
                                                        .module = "", .name = "x", .type = type } };
    };
    auto const global = [&](isoline::binary::ValueType type) {
        return importing(CoreExternType { .kind = ExternKind::Global, .global = { .type = type } });
    };
    auto const memory = [&](isoline::binary::MemoryType type) {
        return importing(CoreExternType { .kind = ExternKind::Memory, .memory = type });
    };
    auto const table = CoreExternType { .kind = ExternKind::Table,
                                        .table = { .element = isoline::binary::FuncRef, .limits = {} } };
    auto const oneMemory = CoreExternType { .kind = ExternKind::Memory, .memory = { .limits = {} } };
    // Two imports of one kind, a table or a memory; exports of more would need no feature.
    auto const twice = [](CoreExternType type) {
        return std::vector<CoreModuleDeclaration> {
            CoreImportDeclaration { .module = "", .name = "a", .type = type },
            CoreImportDeclaration { .module = "", .name = "b", .type = type },
            CoreExportDeclaration { .name = "c", .type = type },
            CoreExportDeclaration { .name = "d", .type = type }
        };
    };
    struct Case
    {
        CoreFeatureGate gate;
        std::optional<FuncType> functionType;               ///< A component's own core function type.
        std::vector<CoreModuleDeclaration> declarations {}; ///< Else a core module type of these.
    };
    auto const cases = std::vector<Case> {
        { .gate = CoreFeatureGate::Simd,
          .functionType = FuncType { .params = { isoline::binary::V128 }, .results = {} } },
        { .gate = CoreFeatureGate::ReferenceTypes,
          .functionType = std::nullopt,
          .declarations = global(reference(AbstractHeapType::Extern)) },
        { .gate = CoreFeatureGate::IndexedReference,
          .functionType = std::nullopt,
          .declarations = global(reference(AbstractHeapType::Concrete)) },
        { .gate = CoreFeatureGate::NonNullableReference,
          .functionType = std::nullopt,
          .declarations = global(reference(AbstractHeapType::Func, Nullable::No)) },
        { .gate = CoreFeatureGate::ExceptionReference,
          .functionType = std::nullopt,
          .declarations = global(reference(AbstractHeapType::Exn)) },
        { .gate = CoreFeatureGate::BottomReference,
          .functionType = std::nullopt,
          .declarations = global(reference(AbstractHeapType::NoFunc)) },
        { .gate = CoreFeatureGate::GcReference,
          .functionType = std::nullopt,
          .declarations = global(reference(AbstractHeapType::Eq)) },
        { .gate = CoreFeatureGate::MultiValue,
          .functionType =
              FuncType { .params = {}, .results = { isoline::binary::I32, isoline::binary::I32 } } },
        { .gate = CoreFeatureGate::Table64,
          .functionType = std::nullopt,
          .declarations = importing(CoreExternType {
              .kind = ExternKind::Table,
              .table = { .element = isoline::binary::FuncRef,
                         .limits = { .min = 0, .max = std::nullopt, .addressType = AddressType::I64 } } }) },
        { .gate = CoreFeatureGate::Memory64,
          .functionType = std::nullopt,
          .declarations =
              memory({ .limits = { .min = 0, .max = std::nullopt, .addressType = AddressType::I64 } }) },
        { .gate = CoreFeatureGate::CustomPageSize,
          .functionType = std::nullopt,
          .declarations = memory({ .limits = {}, .pageSizeLog2 = 0 }) },
        { .gate = CoreFeatureGate::Tag,
          .functionType = std::nullopt,
          .declarations = importing(CoreExternType { .kind = ExternKind::Tag, .typeIndex = 0 }) },
        { .gate = CoreFeatureGate::MultipleTables,
          .functionType = std::nullopt,
          .declarations = twice(table) },
        { .gate = CoreFeatureGate::MultipleMemories,
          .functionType = std::nullopt,
          .declarations = twice(oneMemory) },
    };
    REQUIRE(cases.size() == CoreFeatureGateTable.size());
    auto const validatedUnder = [](Case const& row, FeatureSet features) {
        auto builder = ComponentBuilder {};
        if (row.functionType)
            std::ignore = builder.coreType(CoreTypeDefinition { .type = *row.functionType });
        else
        {
            std::ignore = builder.coreType(
                CoreTypeDefinition { .type = CoreModuleTypeDefinition { .declarations = row.declarations } });
            std::ignore = builder.import("m", ExternDesc { .sort = Sort::CoreModule, .index = 0 });
        }
        auto coreModules = CoreModuleValidator { features };
        return validateComponent(
            builder.pool(), ComponentFeatureSet::defaults(), ComponentLimits {}, coreModules);
    };
    for (auto const& row: cases)
    {
        auto const& gate = CoreFeatureGateTable[static_cast<std::size_t>(row.gate)];
        CAPTURE(gate.text);
        CHECK(validatedUnder(row, FeatureSet::all()).has_value());
        auto const refused = validatedUnder(row, FeatureSet::all().without(gate.feature));
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == ValidationErrorCode::CoreFeatureDisabled);
        CHECK(refused.error().subject == static_cast<uint64_t>(row.gate));
        CHECK(specMessage(refused.error()) == gate.text);
        CHECK(requiredCoreFeature(refused.error()) == gate.feature);
    }
    // A table of funcref needs no feature (check_table_type skips it), and another error has none.
    auto const plainTable = Case { .gate = CoreFeatureGate::ReferenceTypes,
                                   .functionType = std::nullopt,
                                   .declarations = importing(CoreExternType {
                                       .kind = ExternKind::Table,
                                       .table = { .element = isoline::binary::FuncRef, .limits = {} } }) };
    CHECK(validatedUnder(plainTable, FeatureSet::all().without(Feature::ReferenceTypes)).has_value());
    // A table of any other element type needs what its element type needs.
    auto const exnTable =
        Case { .gate = CoreFeatureGate::ExceptionReference,
               .functionType = std::nullopt,
               .declarations = importing(CoreExternType {
                   .kind = ExternKind::Table,
                   .table = { .element = reference(AbstractHeapType::Exn), .limits = {} } }) };
    auto const exnGate = CoreFeatureGateTable[static_cast<std::size_t>(CoreFeatureGate::ExceptionReference)];
    auto const refusedTable = validatedUnder(exnTable, FeatureSet::all().without(exnGate.feature));
    REQUIRE_FALSE(refusedTable.has_value());
    CHECK(refusedTable.error().subject == static_cast<uint64_t>(CoreFeatureGate::ExceptionReference));
    // Exports of a second memory add none: only imports count against the cap of one.
    auto const exportsOnly =
        Case { .gate = CoreFeatureGate::MultipleMemories,
               .functionType = std::nullopt,
               .declarations = { CoreExportDeclaration { .name = "c", .type = oneMemory },
                                 CoreExportDeclaration { .name = "d", .type = oneMemory } } };
    CHECK(validatedUnder(exportsOnly, FeatureSet::all().without(Feature::MultiMemory)).has_value());
    CHECK_FALSE(
        requiredCoreFeature(ValidationError { .code = ValidationErrorCode::LimitExceeded, .position = {} })
            .has_value());
}

namespace
{
/// The validation of @p pool under @p features.
[[nodiscard]] Validated validatedUnder(ComponentPool pool, ComponentFeatureSet features)
{
    auto coreModules = CoreModuleValidator {};
    return validateComponent(std::move(pool), features, ComponentLimits {}, coreModules);
}

/// A module of memory "memory64" of i64 addresses, memory "memory" of i32 ones, "realloc64" of
/// [i64 i64 i64 i64] -> [i64] and "realloc32" of [i32 i32 i32 i32] -> [i32].
[[nodiscard]] Bytes memory64Library()
{
    using isoline::binary::I64;
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I64, I64, I64, I64 }, .results = { I64 } })
        .type(FuncType { .params = { I32, I32, I32, I32 }, .results = { I32 } })
        .function(0, {}, { 0x20, 0x00 }) // local.get 0
        .function(1, {}, { 0x20, 0x00 })
        .memory(Limits { .min = 1, .max = std::nullopt, .addressType = isoline::binary::AddressType::I64 })
        .memory(Limits { .min = 1, .max = std::nullopt })
        .exportEntity("memory64", ExternKind::Memory, 0)
        .exportEntity("memory", ExternKind::Memory, 1)
        .exportFunction("realloc64", 0)
        .exportFunction("realloc32", 1);
    return moduleBytes(builder);
}

/// A component of memory64Library() lowering an import "f" of @p type with @p options: core memory 0 is
/// the 64-bit one, 1 the 32-bit one; core function 0 realloc64, 1 realloc32, 2 the lowering of
/// component function 0, the import.
[[nodiscard]] ComponentPool memory64Lowering(TypeDefinition type, std::vector<CanonOption> options)
{
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(memory64Library());
    std::ignore = builder.coreInstantiate(0, {});
    std::ignore = builder.aliasCoreExport(0, "memory64", CoreSort::Memory);
    std::ignore = builder.aliasCoreExport(0, "memory", CoreSort::Memory);
    std::ignore = builder.aliasCoreExport(0, "realloc64", CoreSort::Func);
    std::ignore = builder.aliasCoreExport(0, "realloc32", CoreSort::Func);
    auto const signature = builder.type(std::move(type));
    std::ignore = builder.import("f", ExternDesc { .sort = Sort::Func, .index = signature });
    std::ignore = builder.canonLower(0, std::move(options));
    return builder.pool();
}

/// Validation's features with 🐘.
[[nodiscard]] ComponentFeatureSet memory64Features()
{
    return ComponentFeatureSet::defaults().with(isoline::component::ComponentFeature::Memory64);
}
} // namespace

TEST_CASE("Validator.memory64ReallocSignature")
{
    // check_options with cm64: a realloc's core type is [p p p p] -> [p], p the memory's pointer type.
    auto const stringResult = function({}, PrimitiveValueType::String);
    auto const with = [&](uint32_t memory, uint32_t realloc) {
        return validatedUnder(memory64Lowering(stringResult,
                                               { option(CanonOptionKind::Memory, memory),
                                                 option(CanonOptionKind::Realloc, realloc) }),
                              memory64Features());
    };
    CHECK(with(0, 0).has_value());
    CHECK(with(1, 1).has_value());
    for (auto const& refused: { with(0, 1), with(1, 0) })
    {
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == isoline::component::validate::ValidationErrorCode::ReallocSignature);
        CHECK(specMessage(refused.error())
              == "canonical option `realloc` uses a core function with an incorrect signature");
    }
}

TEST_CASE("Validator.memory64LowerSignature")
{
    // flatten_functype with an i64 memory: a string parameter is an i64 pointer and an i64 length.
    auto const stringParam = function({ LabeledType { .label = "x", .type = PrimitiveValueType::String } });
    auto const result = validatedUnder(memory64Lowering(stringParam, { option(CanonOptionKind::Memory, 0) }),
                                       memory64Features());
    REQUIRE(result.has_value());
    auto const& component = **result;
    auto const& functions = component.scopes.front().coreFunctions;
    REQUIRE(functions.size() == 3);
    CHECK(component.types[functions[2]]
          == FuncType { .params = { isoline::binary::I64, isoline::binary::I64 }, .results = {} });
    // With the 32-bit memory, the same function lowers to i32s.
    auto const narrow = validatedUnder(memory64Lowering(stringParam, { option(CanonOptionKind::Memory, 1) }),
                                       memory64Features());
    REQUIRE(narrow.has_value());
    CHECK((*narrow)->types[(*narrow)->scopes.front().coreFunctions[2]]
          == FuncType { .params = { I32, I32 }, .results = {} });
}

TEST_CASE("Validator.fixedLengthListRules")
{
    // 🔧: at least one element, at most MAX_WASM_FIXED_LENGTH_LIST_ELEMENTS, flattened length times.
    using isoline::component::ComponentFeature;
    using isoline::component::binary::FixedListType;
    using isoline::component::validate::ValidationErrorCode;
    auto const features = ComponentFeatureSet::defaults().with(ComponentFeature::FixedLengthLists);
    auto const listOf = [&](uint32_t length) {
        auto builder = withLibrary();
        auto const list =
            builder.type(defined(FixedListType { .element = PrimitiveValueType::U8, .length = length }));
        auto const signature = builder.type(function({ LabeledType { .label = "x", .type = at(list) } }));
        std::ignore = builder.import("f", ExternDesc { .sort = Sort::Func, .index = signature });
        std::ignore = builder.canonLower(0, {});
        return validatedUnder(builder.pool(), features);
    };
    auto const empty = listOf(0);
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().code == ValidationErrorCode::EmptyFixedList);
    CHECK(specMessage(empty.error()) == "Fixed-length lists must have more than zero elements");
    auto const tooLong = listOf(1'073'741'825);
    REQUIRE_FALSE(tooLong.has_value());
    CHECK(tooLong.error().code == ValidationErrorCode::FixedListTooLong);
    // Its element is a type the component has.
    auto unknownElement = withLibrary();
    std::ignore = unknownElement.type(defined(FixedListType { .element = at(99), .length = 4 }));
    auto const unknown = validatedUnder(unknownElement.pool(), features);
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().code == ValidationErrorCode::TypeIndexOutOfBounds);
    // Lists of lists, each a level deeper, end at the type depth cap.
    auto nested = withLibrary();
    auto inner = ValueTypeRef { PrimitiveValueType::U8 };
    for ([[maybe_unused]] auto const level: std::views::iota(0, 120))
        inner = at(nested.type(defined(FixedListType { .element = inner, .length = 1 })));
    auto const tooDeep = validatedUnder(nested.pool(), features);
    REQUIRE_FALSE(tooDeep.has_value());
    CHECK(tooDeep.error().code == ValidationErrorCode::LimitExceeded);
    auto const four = listOf(4);
    REQUIRE(four.has_value());
    auto const& component = **four;
    CHECK(component.types[component.scopes.front().coreFunctions.back()]
          == FuncType { .params = std::vector(4, I32), .results = {} });
    // Without the feature, refused at its type.
    auto builder = withLibrary();
    std::ignore = builder.type(defined(FixedListType { .element = PrimitiveValueType::U8, .length = 4 }));
    CHECK(refusal(builder.pool()).disabled == ComponentFeature::FixedLengthLists);
}

namespace
{
/// A module of memory "memory", "realloc" of [i32 i32 i32 i32] -> [i32], "callback" of
/// [i32 i32 i32] -> [i32], "badCallback" of [i32 i32] -> [i32], "five" of [i32 x 5] -> [i32],
/// "fiveNothing" of [i32 x 5] -> [] and "nothing" of [] -> [].
[[nodiscard]] Bytes asyncLibrary()
{
    auto builder = ModuleBuilder {};
    builder
        .type(FuncType { .params = { I32, I32, I32, I32 }, .results = { I32 } }) // 0
        .type(FuncType { .params = { I32, I32, I32 }, .results = { I32 } })      // 1
        .type(FuncType { .params = { I32, I32 }, .results = { I32 } })           // 2
        .type(FuncType { .params = std::vector(5, I32), .results = { I32 } })    // 3
        .type(FuncType { .params = std::vector(5, I32), .results = {} })         // 4
        .type(FuncType {})                                                       // 5
        .function(0, {}, { 0x20, 0x00 })                                         // local.get 0
        .function(1, {}, { 0x20, 0x00 })
        .function(2, {}, { 0x20, 0x00 })
        .function(3, {}, { 0x20, 0x00 })
        .function(4, {}, {})
        .function(5, {}, {})
        .memory(Limits { .min = 1, .max = std::nullopt })
        .exportEntity("memory", ExternKind::Memory, 0)
        .exportFunction("realloc", 0)
        .exportFunction("callback", 1)
        .exportFunction("badCallback", 2)
        .exportFunction("five", 3)
        .exportFunction("fiveNothing", 4)
        .exportFunction("nothing", 5);
    return moduleBytes(builder);
}

/// The core function indices of withAsyncLibrary().
enum AsyncLibraryFunction : uint8_t
{
    AsyncRealloc = 0,
    Callback = 1,
    BadCallback = 2,
    Five = 3,
    FiveNothing = 4,
    AsyncNothing = 5,
};

/// A component instantiating asyncLibrary() as core instance 0, its exports aliased: core memory 0
/// "memory", then the core functions of AsyncLibraryFunction.
[[nodiscard]] ComponentBuilder withAsyncLibrary()
{
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(asyncLibrary());
    std::ignore = builder.coreInstantiate(0, {});
    std::ignore = builder.aliasCoreExport(0, "memory", CoreSort::Memory);
    for (auto const* name: { "realloc", "callback", "badCallback", "five", "fiveNothing", "nothing" })
        std::ignore = builder.aliasCoreExport(0, name, CoreSort::Func);
    return builder;
}

/// An `async` function type of @p params and @p result.
[[nodiscard]] TypeDefinition asyncFunction(std::vector<LabeledType> params,
                                           std::optional<ValueTypeRef> result = {})
{
    return TypeDefinition { .type = FunctionTypeDefinition { .asyncness =
                                                                 isoline::component::binary::Asyncness::Async,
                                                             .params = std::move(params),
                                                             .result = result } };
}

/// The features the async canonical definitions validate under: WASI 0.3's.
[[nodiscard]] ComponentFeatureSet asyncFeatures()
{
    return ComponentFeatureSet::wasi03();
}

/// WASI 0.3's features without async (map and implements alone): the set the async gate refuses under,
/// now that wasi03() admits async as Wasmtime 51's default does.
[[nodiscard]] ComponentFeatureSet withoutAsync()
{
    using isoline::component::ComponentFeature;
    return ComponentFeatureSet::defaults().with(ComponentFeature::Map).with(ComponentFeature::Implements);
}

/// The refusal of @p pool under @p features: its code and its message.
[[nodiscard]] std::pair<isoline::component::validate::ValidationErrorCode, std::string> refusalUnder(
    ComponentPool pool, ComponentFeatureSet features)
{
    auto const result = validatedUnder(std::move(pool), features);
    REQUIRE_FALSE(result.has_value());
    return { result.error().code, specMessage(result.error()) };
}

/// The component of withAsyncLibrary() lifting @p core as @p type with @p options.
[[nodiscard]] ComponentPool asyncLifting(uint32_t core, TypeDefinition type, std::vector<CanonOption> options)
{
    auto builder = withAsyncLibrary();
    auto const signature = builder.type(std::move(type));
    std::ignore = builder.canonLift(core, std::move(options), signature);
    return builder.pool();
}

/// The component of withAsyncLibrary() lowering an import "f" of @p type with @p options: the lowering is
/// core function 6.
[[nodiscard]] ComponentPool asyncLowering(TypeDefinition type, std::vector<CanonOption> options)
{
    auto builder = withAsyncLibrary();
    auto const signature = builder.type(std::move(type));
    std::ignore = builder.import("f", ExternDesc { .sort = Sort::Func, .index = signature });
    std::ignore = builder.canonLower(0, std::move(options));
    return builder.pool();
}

/// The component of withAsyncLibrary() defining `task.return` of @p result (a type it defines with
/// @p define, if any) with @p options: the built-in is core function 6.
[[nodiscard]] ComponentPool taskReturning(
    std::function<std::optional<ValueTypeRef>(ComponentBuilder&)> const& define,
    std::vector<CanonOption> options)
{
    auto builder = withAsyncLibrary();
    auto const result = define(builder);
    std::ignore = builder.canon(isoline::component::binary::CanonDefinition {
        .builtin = isoline::component::binary::CanonBuiltin::TaskReturn,
        .immediates = {},
        .options = std::move(options),
        .result = result });
    return builder.pool();
}

/// The core type of the scope's core function @p index in the validated @p component.
[[nodiscard]] FuncType coreFunctionType(Validated const& component, std::size_t index)
{
    REQUIRE(component.has_value());
    auto const& functions = (*component)->scopes.front().coreFunctions;
    REQUIRE(index < functions.size());
    return (*component)->types[functions[index]];
}

/// The component @p text, in the text format (REQUIREd to read).
[[nodiscard]] ComponentPool poolOfText(std::string_view text)
{
    auto const tree = isoline::text::parseSExpressions(text, {});
    REQUIRE(tree.has_value());
    auto const reader =
        isoline::component::text::ComponentReader { {}, ComponentLimits {}, ComponentFeatureSet::defaults() };
    auto pool = reader.read(*tree, tree->firstTopLevel());
    if (!pool)
        FAIL("unreadable: " << isoline::text::specMessage(pool.error()));
    return std::move(*pool);
}

/// The features the task, waitable and thread built-ins validate under: asyncFeatures() with threading and
/// the more async built-ins.
[[nodiscard]] ComponentFeatureSet threadingFeatures()
{
    return asyncFeatures()
        .with(isoline::component::ComponentFeature::Threading)
        .with(isoline::component::ComponentFeature::MoreAsyncBuiltins);
}

/// A component whose core table "t" holds @p element (a core table type's text), with `thread.new-indirect`
/// of the core type @p start over it.
[[nodiscard]] std::string newIndirectOver(std::string_view start, std::string_view element)
{
    return std::format(R"((component
      (core type $start {})
      (core module $libc (table (export "t") {}))
      (core instance $libc (instantiate $libc))
      (core func (canon thread.new-indirect $start (core table $libc "t")))))",
                       start,
                       element);
}
} // namespace

TEST_CASE("ValidatorDefinitions.asyncCanon")
{
    // check_options, check_lift, check_lower, check_asyncness, task_return and ComponentFuncType::lower's
    // async arms (wasmparser 0.263.0 component.rs:284-424, 1326-1500, 2651-2875;
    // component_types.rs:1242-1376).
    using isoline::component::ComponentFeature;
    using isoline::component::validate::ValidationErrorCode;
    auto const async = option(CanonOptionKind::Async);
    auto const callback = [](uint32_t index) {
        return option(CanonOptionKind::Callback, index);
    };
    auto const memory = option(CanonOptionKind::Memory, 0);
    auto const fiveU32ToU32 = asyncFunction(u32Params(5), PrimitiveValueType::U32);

    // The `async` option needs an async function type, lifted or lowered.
    CHECK(refusalUnder(asyncLifting(Five,
                                    function(u32Params(5), PrimitiveValueType::U32),
                                    { async, callback(Callback) }),
                       asyncFeatures())
          == std::pair { ValidationErrorCode::AsyncOptionNeedsAsyncType,
                         std::string { "the `async` canonical option requires an async function type" } });
    CHECK(refusalUnder(asyncLowering(function(u32Params(1)), { async }), asyncFeatures()).first
          == ValidationErrorCode::AsyncOptionNeedsAsyncType);
    CHECK(refusalUnder(asyncLowering(function(u32Params(1)), { async, async }), asyncFeatures())
          == std::pair { ValidationErrorCode::RepeatedOption,
                         std::string { "canonical option `async` is specified more than once" } });

    // An async lift: no post-return, a callback of [i32 i32 i32] -> [i32], or else the stackful feature.
    CHECK(refusalUnder(
              asyncLifting(Five,
                           fiveU32ToU32,
                           { async, callback(Callback), option(CanonOptionKind::PostReturn, AsyncNothing) }),
              asyncFeatures())
          == std::pair { ValidationErrorCode::PostReturnInAsync,
                         std::string { "cannot specify post-return function in async" } });
    CHECK(
        refusalUnder(asyncLifting(Five, fiveU32ToU32, { async, callback(BadCallback) }), asyncFeatures())
        == std::pair {
            ValidationErrorCode::CallbackSignature,
            std::string { "canonical option `callback` uses a core function with an incorrect signature" } });
    CHECK(refusalUnder(asyncLifting(Five, fiveU32ToU32, { async, callback(99) }), asyncFeatures()).first
          == ValidationErrorCode::CoreFunctionIndexOutOfBounds);
    CHECK(refusalUnder(asyncLifting(FiveNothing, fiveU32ToU32, { async }), asyncFeatures())
          == std::pair { ValidationErrorCode::FeatureDisabled,
                         std::string { "requires the component model async stackful feature" } });
    CHECK(validatedUnder(asyncLifting(FiveNothing, fiveU32ToU32, { async }),
                         asyncFeatures().with(ComponentFeature::StackfulAsync))
              .has_value());
    // An accepted callback lift: its core function is [i32 x 5] -> [i32], the result returned by
    // `task.return`, and the function enters the component's function space.
    auto const lifted =
        validatedUnder(asyncLifting(Five, fiveU32ToU32, { async, callback(Callback) }), asyncFeatures());
    REQUIRE(lifted.has_value());
    CHECK((*lifted)->scopes.front().functions.size() == 1);
    CHECK(
        refusalUnder(asyncLifting(FiveNothing, fiveU32ToU32, { async, callback(Callback) }), asyncFeatures())
            .first
        == ValidationErrorCode::LiftResultsMismatch);
    // An async lift's result needs the memory when it holds a pointer or spills past 16 flat values, yet
    // adds nothing to its core signature: the callback code is its one result.
    auto const stringResult = asyncFunction({}, PrimitiveValueType::String);
    CHECK(
        refusalUnder(asyncLifting(AsyncNothing, stringResult, { async, callback(Callback) }), asyncFeatures())
        == std::pair { ValidationErrorCode::MemoryRequired,
                       std::string { "canonical option `memory` is required" } });
    CHECK(refusalUnder(asyncLifting(AsyncNothing, stringResult, { async, callback(Callback), memory }),
                       asyncFeatures())
          == std::pair { ValidationErrorCode::LiftResultsMismatch,
                         std::string { "lowered result types `[I32]` do not match result types `[]` of core "
                                       "function 5" } });
    // The spill is past MaxFlatParams (16), not MaxFlatResults (1): 2 flat values need no memory, 17 do.
    auto const tupleLifting = [&](size_t count) {
        auto builder = withAsyncLibrary();
        auto const tuple = builder.type(defined(isoline::component::binary::TupleType {
            .elements = std::vector<ValueTypeRef>(count, PrimitiveValueType::U32) }));
        auto const signature = builder.type(asyncFunction({}, at(tuple)));
        std::ignore = builder.canonLift(AsyncNothing, { async, callback(Callback) }, signature);
        return builder.pool();
    };
    CHECK(refusalUnder(tupleLifting(17), asyncFeatures()).first == ValidationErrorCode::MemoryRequired);
    CHECK(refusalUnder(tupleLifting(2), asyncFeatures()).first == ValidationErrorCode::LiftResultsMismatch);
    CHECK(validatedUnder(
              asyncLifting(AsyncNothing, asyncFunction({}, PrimitiveValueType::String), { async, memory }),
              asyncFeatures().with(isoline::component::ComponentFeature::StackfulAsync))
              .has_value());

    // An async lower: no callback; its parameters spill past 4 flat values and a result goes through an
    // out pointer, both needing the memory; it returns the subtask's i32 status.
    CHECK(refusalUnder(asyncLowering(fiveU32ToU32, { async, callback(Callback) }), asyncFeatures())
          == std::pair { ValidationErrorCode::CallbackInLower,
                         std::string { "canonical option `callback` cannot be specified for lowerings" } });
    CHECK(refusalUnder(asyncLowering(fiveU32ToU32, { async }), asyncFeatures())
          == std::pair { ValidationErrorCode::MemoryRequired,
                         std::string { "canonical option `memory` is required" } });
    CHECK(refusalUnder(asyncLowering(asyncFunction(u32Params(4), PrimitiveValueType::U32), { async }),
                       asyncFeatures())
              .first
          == ValidationErrorCode::MemoryRequired);
    CHECK(refusalUnder(asyncLowering(asyncFunction(u32Params(5)), { async }), asyncFeatures()).first
          == ValidationErrorCode::MemoryRequired);
    CHECK(coreFunctionType(validatedUnder(asyncLowering(fiveU32ToU32, { async, memory }), asyncFeatures()), 6)
          == FuncType { .params = { I32, I32 }, .results = { I32 } });
    CHECK(coreFunctionType(
              validatedUnder(asyncLowering(asyncFunction(u32Params(4)), { async }), asyncFeatures()), 6)
          == FuncType { .params = { I32, I32, I32, I32 }, .results = { I32 } });
    // A lowered result holding a pointer needs the realloc, async or not.
    CHECK(refusalUnder(asyncLowering(stringResult, { async, memory }), asyncFeatures()).first
          == ValidationErrorCode::ReallocRequired);
    // An async-typed function lowered without `async` lowers as a synchronous one.
    CHECK(coreFunctionType(validatedUnder(asyncLowering(fiveU32ToU32, {}), asyncFeatures()), 6)
          == FuncType { .params = std::vector(5, I32), .results = { I32 } });

    // An async constructor is refused by its name.
    auto constructing = ComponentBuilder {};
    auto const resource = constructing.import(
        "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    auto const own = constructing.type(defined(OwnType { .resource = resource }));
    auto const make = constructing.type(asyncFunction({}, at(own)));
    std::ignore = constructing.import("[constructor]r", ExternDesc { .sort = Sort::Func, .index = make });
    CHECK(refusalUnder(constructing.pool(), asyncFeatures())
          == std::pair {
              ValidationErrorCode::AsyncConstructor,
              std::string {
                  "import name `[constructor]r` is not valid\nconstructor function cannot be async" } });

    // `task.return`: a result without borrows, no realloc, post-return, callback or `async`; its core type
    // lowers func(v: result) synchronously, and returns nothing.
    auto const none = [](ComponentBuilder&) {
        return std::optional<ValueTypeRef> {};
    };
    auto const u32 = [](ComponentBuilder&) {
        return std::optional<ValueTypeRef> { PrimitiveValueType::U32 };
    };
    auto const string = [](ComponentBuilder&) {
        return std::optional<ValueTypeRef> { PrimitiveValueType::String };
    };
    auto const borrowInResult = [](ComponentBuilder& builder) {
        auto const resource = builder.import(
            "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
        auto const borrow = builder.type(defined(BorrowType { .resource = resource }));
        return std::optional<ValueTypeRef> { at(
            builder.type(defined(ResultType { .ok = at(borrow), .error = std::nullopt }))) };
    };
    auto const unknownType = [](ComponentBuilder&) {
        return std::optional<ValueTypeRef> { at(99) };
    };
    CHECK(refusalUnder(taskReturning(unknownType, {}), asyncFeatures()).first
          == ValidationErrorCode::TypeIndexOutOfBounds);
    CHECK(refusalUnder(taskReturning(borrowInResult, {}), asyncFeatures())
          == std::pair { ValidationErrorCode::TaskReturnBorrow,
                         std::string { "`task.return` result cannot contain a `borrow` type" } });
    CHECK(refusalUnder(taskReturning(u32, { memory, option(CanonOptionKind::Realloc, AsyncRealloc) }),
                       asyncFeatures())
          == std::pair { ValidationErrorCode::TaskReturnRealloc,
                         std::string { "cannot specify `realloc` option on `task.return`" } });
    CHECK(refusalUnder(taskReturning(u32, { option(CanonOptionKind::PostReturn, AsyncNothing) }),
                       asyncFeatures())
          == std::pair { ValidationErrorCode::TaskReturnPostReturn,
                         std::string { "cannot specify `post-return` option on `task.return`" } });
    CHECK(refusalUnder(taskReturning(u32, { async }), asyncFeatures())
          == std::pair { ValidationErrorCode::TaskReturnAsync,
                         std::string { "cannot specify `async` option on `task.return`" } });
    CHECK(refusalUnder(taskReturning(u32, { async, callback(Callback) }), asyncFeatures()).first
          == ValidationErrorCode::CallbackInLower);
    CHECK(refusalUnder(taskReturning(string, {}), asyncFeatures()).first
          == ValidationErrorCode::MemoryRequired);
    CHECK(coreFunctionType(validatedUnder(taskReturning(string, { memory }), asyncFeatures()), 6)
          == FuncType { .params = { I32, I32 }, .results = {} });
    CHECK(coreFunctionType(validatedUnder(taskReturning(u32, {}), asyncFeatures()), 6)
          == FuncType { .params = { I32 }, .results = {} });
    CHECK(coreFunctionType(validatedUnder(taskReturning(none, {}), asyncFeatures()), 6) == FuncType {});
}

TEST_CASE("ValidatorDefinitions.withoutAsyncRefusesAsync")
{
    // Without 🔀, async is refused where wasm-tools gates it: the async function type, the `async` option
    // and `task.return`.
    using isoline::component::validate::ValidationErrorCode;
    auto const wasi = withoutAsync();
    CHECK(refusalUnder(
              asyncLifting(Five,
                           asyncFunction(u32Params(5), PrimitiveValueType::U32),
                           { option(CanonOptionKind::Async), option(CanonOptionKind::Callback, Callback) }),
              wasi)
          == std::pair {
              ValidationErrorCode::FeatureDisabled,
              std::string { "async component functions require the component model async feature" } });
    CHECK(refusalUnder(asyncLowering(function(u32Params(1)), { option(CanonOptionKind::Async) }), wasi)
          == std::pair {
              ValidationErrorCode::FeatureDisabled,
              std::string { "canonical option `async` requires the component model async feature" } });
    CHECK(refusalUnder(taskReturning([](ComponentBuilder&) { return std::optional<ValueTypeRef> {}; }, {}),
                       wasi)
          == std::pair { ValidationErrorCode::FeatureDisabled,
                         std::string { "`task.return` requires the component model async feature" } });
}

TEST_CASE("ValidatorDefinitions.asyncBuiltins")
{
    // The task, waitable and thread built-ins (wasmparser 0.262.0 component.rs:1428-1640, 2130-2357): each
    // pushes its core type; context.get/set check their slot and type, async subtask.cancel its gate, and
    // thread.new-indirect its start type and table.
    using isoline::component::ComponentFeature;
    using isoline::component::validate::ValidationErrorCode;
    auto const refusedText = [](std::string_view text, ComponentFeatureSet features) {
        return refusalUnder(poolOfText(text), features);
    };
    auto const coreTypeOf = [](std::string_view text, ComponentFeatureSet features) {
        return coreFunctionType(validatedUnder(poolOfText(text), features), 0);
    };

    // context.get and context.set: slot 0, or slot 1 under 🧵.
    CHECK(refusedText("(component (core func (canon context.get i32 2)))", threadingFeatures())
          == std::pair { ValidationErrorCode::ContextImmediate,
                         std::string { "`context.get` immediate must be zero or one: 2" } });
    CHECK(refusedText("(component (core func (canon context.set i32 100)))", threadingFeatures()).second
          == "`context.set` immediate must be zero or one: 100");
    CHECK(refusedText("(component (core func (canon context.get i32 1)))", asyncFeatures())
          == std::pair { ValidationErrorCode::FeatureDisabled,
                         std::string { "`context.get` immediate must be zero: 1" } });
    CHECK(coreTypeOf("(component (core func (canon context.get i32 1)))", threadingFeatures())
          == FuncType { .params = {}, .results = { I32 } });
    CHECK(coreTypeOf("(component (core func (canon context.set i32 0)))", asyncFeatures())
          == FuncType { .params = { I32 }, .results = {} });
    // Only i32, or i64 under 🐘, and one type per component.
    CHECK(refusedText("(component (core func (canon context.get f32 0)))", threadingFeatures())
          == std::pair { ValidationErrorCode::ContextType,
                         std::string { "`context.get` only supports `i32` or `i64`" } });
    CHECK(
        refusedText("(component (core func (canon context.set i64 0)))", threadingFeatures())
        == std::pair { ValidationErrorCode::FeatureDisabled,
                       std::string { "64-bit `context.set` requires the component model 64-bit feature" } });
    CHECK(
        refusedText("(component (core func (canon context.get i64 0)) (core func (canon context.set i32 0)))",
                    threadingFeatures().with(ComponentFeature::Memory64))
        == std::pair { ValidationErrorCode::ContextTypeMismatch,
                       std::string { "`context.set` type must match previous context type" } });
    CHECK(validatedUnder(poolOfText("(component (core func (canon context.get i32 0)) (component (core func "
                                    "(canon context.set i64 0))))"),
                         threadingFeatures().with(ComponentFeature::Memory64))
              .has_value());

    // subtask.cancel: async only under 🚝.
    CHECK(refusedText("(component (core func (canon subtask.cancel async)))", asyncFeatures())
          == std::pair {
              ValidationErrorCode::FeatureDisabled,
              std::string {
                  "async `subtask.cancel` requires the component model more async builtins feature" } });
    CHECK(coreTypeOf("(component (core func (canon subtask.cancel async)))", threadingFeatures())
          == FuncType { .params = { I32 }, .results = { I32 } });

    // The plain built-ins' core types.
    auto const plain = std::to_array<std::pair<std::string_view, FuncType>>({
        { "backpressure.inc", FuncType {} },
        { "backpressure.dec", FuncType {} },
        { "task.cancel", FuncType {} },
        { "subtask.drop", FuncType { .params = { I32 }, .results = {} } },
        { "waitable-set.new", FuncType { .params = {}, .results = { I32 } } },
        { "waitable-set.drop", FuncType { .params = { I32 }, .results = {} } },
        { "waitable.join", FuncType { .params = { I32, I32 }, .results = {} } },
        { "thread.index", FuncType { .params = {}, .results = { I32 } } },
        { "thread.resume-later", FuncType { .params = { I32 }, .results = {} } },
        { "thread.suspend", FuncType { .params = {}, .results = { I32 } } },
        { "thread.yield", FuncType { .params = {}, .results = { I32 } } },
        { "thread.suspend-then-resume", FuncType { .params = { I32 }, .results = { I32 } } },
        { "thread.yield-then-resume", FuncType { .params = { I32 }, .results = { I32 } } },
        { "thread.suspend-then-promote", FuncType { .params = { I32 }, .results = { I32 } } },
        { "thread.yield-then-promote", FuncType { .params = { I32 }, .results = { I32 } } },
    });
    for (auto const& [name, type]: plain)
    {
        CAPTURE(name);
        CHECK(coreTypeOf(std::format("(component (core func (canon {})))", name), threadingFeatures())
              == type);
    }

    // waitable-set.wait and .poll take the set and a pointer into their memory.
    auto const withMemory = [](std::string_view builtin, std::string_view memory) {
        return std::format(R"((component
          (core module $m (memory (export "m") {}))
          (core instance $i (instantiate $m))
          (alias core export $i "m" (core memory $mem))
          (core func (canon {} (memory $mem)))))",
                           memory,
                           builtin);
    };
    CHECK(
        coreFunctionType(validatedUnder(poolOfText(withMemory("waitable-set.wait", "1")), asyncFeatures()), 0)
        == FuncType { .params = { I32, I32 }, .results = { I32 } });
    CHECK(coreFunctionType(validatedUnder(poolOfText(withMemory("waitable-set.poll", "i64 1")),
                                          asyncFeatures().with(ComponentFeature::Memory64)),
                           0)
          == FuncType { .params = { I32, isoline::binary::I64 }, .results = { I32 } });

    // thread.new-indirect: a start function of one i32 (or i64 under 🐘) returning nothing, a funcref table;
    // any other type is one refusal (wasm-tools 1.264 matches it against that function type).
    CHECK(coreTypeOf(newIndirectOver("(func (param i32))", "1 funcref"), threadingFeatures())
          == FuncType { .params = { I32, I32 }, .results = { I32 } });
    auto const incorrect = std::pair { ValidationErrorCode::ThreadStartType,
                                       std::string { "start function has an incorrect type" } };
    CHECK(refusedText(newIndirectOver("(func (param i64))", "1 funcref"), threadingFeatures()) == incorrect);
    CHECK(refusedText(newIndirectOver("(func)", "1 funcref"), threadingFeatures()) == incorrect);
    CHECK(refusedText(newIndirectOver("(func (param i32 i32))", "1 funcref"), threadingFeatures())
          == incorrect);
    CHECK(coreTypeOf(newIndirectOver("(func (param i64))", "1 funcref"),
                     threadingFeatures().with(ComponentFeature::Memory64))
          == FuncType { .params = { I32, isoline::binary::I64 }, .results = { I32 } });
    CHECK(refusedText(newIndirectOver("(func (param i32) (result i32))", "1 funcref"), threadingFeatures())
          == incorrect);
    CHECK(refusedText(newIndirectOver("(func (param i32))", "1 externref"), threadingFeatures())
          == std::pair { ValidationErrorCode::ThreadTable,
                         std::string { "table is not a 32-bit table of (ref null (func))\nexpected table "
                                       "element type funcref, found externref" } });
    CHECK(refusedText(newIndirectOver("(func (param i32))", "i64 1 funcref"), threadingFeatures())
          == std::pair { ValidationErrorCode::FeatureDisabled,
                         std::string { "64-bit tables require the component model 64-bit feature" } });
    CHECK(coreTypeOf(newIndirectOver("(func (param i32))", "i64 1 funcref"),
                     threadingFeatures().with(ComponentFeature::Memory64))
          == FuncType { .params = { isoline::binary::I64, I32 }, .results = { I32 } });
    CHECK(refusedText(R"((component
            (core type $start (module))
            (core module $libc (table (export "t") 1 funcref))
            (core instance $libc (instantiate $libc))
            (core func (canon thread.new-indirect $start (core table $libc "t")))))",
                      threadingFeatures())
          == std::pair { ValidationErrorCode::NotCoreFunctionType,
                         std::string { "expected a core function type" } });
    CHECK(refusedText(R"((component
            (core type $start (func (param i32)))
            (core func (canon thread.new-indirect $start (core table 0)))))",
                      threadingFeatures())
              .second
          == "unknown table 0: table index out of bounds");
    auto const unknownType = std::string_view { R"((component
            (core module $libc (table (export "t") 1 funcref))
            (core instance $libc (instantiate $libc))
            (core func (canon thread.new-indirect 9 (core table $libc "t")))))" };
    CHECK(refusedText(unknownType, threadingFeatures()).first == ValidationErrorCode::TypeIndexOutOfBounds);
    // Without 🧵, the thread built-ins are refused by their gate.
    CHECK(refusedText(newIndirectOver("(func (param i32))", "1 funcref"), asyncFeatures())
          == std::pair {
              ValidationErrorCode::FeatureDisabled,
              std::string { "`thread.new-indirect` requires the component model threading feature" } });
}

namespace
{
/// A component defining `type $t` as @p type and the core function (canon @p builtin) over it, after the
/// exports of a library: memories "m" and, 64-bit, "m64", and the `realloc`s "r" and "r64".
[[nodiscard]] std::string endBuiltin(std::string_view type, std::string_view builtin)
{
    return std::format(R"((component
      (core module $libc
        (memory (export "m") 1)
        (memory (export "m64") i64 1)
        (func (export "r") (param i32 i32 i32 i32) (result i32) unreachable)
        (func (export "r64") (param i64 i64 i64 i64) (result i64) unreachable))
      (core instance $libc (instantiate $libc))
      (type $t {})
      (core func $f (canon {}))))",
                       type,
                       builtin);
}

/// The refusal of @p text under @p features.
[[nodiscard]] std::pair<isoline::component::validate::ValidationErrorCode, std::string> endRefusal(
    std::string_view text, ComponentFeatureSet features)
{
    return refusalUnder(poolOfText(text), features);
}

/// The core type of @p text's last core function under @p features.
[[nodiscard]] FuncType lastCoreType(std::string_view text, ComponentFeatureSet features)
{
    auto const component = validatedUnder(poolOfText(text), features);
    REQUIRE(component.has_value());
    auto const& functions = (*component)->scopes.front().coreFunctions;
    REQUIRE_FALSE(functions.empty());
    return (*component)->types[functions.back()];
}
} // namespace

TEST_CASE("Validator.streamPayloadRules")
{
    // create_defined_type's Future and Stream arms (wasmparser 0.263.0 component.rs:4120-4178): no payload
    // holds a borrow, at any depth, and no stream is one of `char`, under whatever name.
    using isoline::component::validate::ValidationErrorCode;
    auto const ofResource = [](std::string_view types) {
        return std::format("(component (type $r (resource (rep i32))) {})", types);
    };
    auto const charStream =
        std::pair { ValidationErrorCode::StreamOfChar,
                    std::string {
                        "`stream<char>` is not valid at this time, use `stream<u8>` with a defined by "
                        "encoding instead for now" } };
    CHECK(endRefusal("(component (type (stream char)))", asyncFeatures()) == charStream);
    CHECK(endRefusal("(component (type $t char) (type (stream $t)))", asyncFeatures()) == charStream);
    CHECK(endRefusal("(component (type (func (param \"x\" (stream char)))))", asyncFeatures()) == charStream);

    CHECK(endRefusal("(component (type (stream 9)))", asyncFeatures()).first
          == ValidationErrorCode::TypeIndexOutOfBounds);

    for (auto const word: { "stream", "future" })
    {
        CAPTURE(word);
        auto const borrow = std::pair { ValidationErrorCode::BorrowInPayload,
                                        std::format("`{}` payload cannot contain a `borrow` type", word) };
        for (auto const* const payload:
             { "(borrow $r)",
               "(list (borrow $r))",
               "(tuple u32 (option (result (borrow $r))))",
               R"((record (field "a" (variant (case "b") (case "c" (list (borrow $r)))))))" })
        {
            CAPTURE(payload);
            CHECK(endRefusal(ofResource(std::format("(type ({} {}))", word, payload)), asyncFeatures())
                  == borrow);
        }
        for (auto const* const payload: { "",
                                          "(own $r)",
                                          "string",
                                          "(list char)",
                                          "(stream (own $r))",
                                          "(future (option (stream u8)))" })
        {
            CAPTURE(payload);
            CHECK(validatedUnder(poolOfText(ofResource(std::format("(type ({} {}))", word, payload))),
                                 asyncFeatures())
                      .has_value());
        }
        // A map's value holds no handle, and an end is one.
        CHECK(endRefusal(std::format("(component (type (map u8 (list ({} u8)))))", word), asyncFeatures())
              == std::pair { ValidationErrorCode::HandleInMapValue,
                             std::string { "map value type cannot contain a handle" } });
        // Without 🔀, the gate refuses the type first.
        CHECK(endRefusal(std::format("(component (type ({} char)))", word), withoutAsync())
              == std::pair { ValidationErrorCode::FeatureDisabled,
                             std::format("`{}` requires the component model async feature", word) });
    }
    CHECK(validatedUnder(poolOfText("(component (type (future char)))"), asyncFeatures()).has_value());
}

TEST_CASE("Validator.absentPayloadIsATypeOfItsOwn")
{
    // component_defined_type's Stream and Future arms (wasmparser 0.263.0 component_types.rs:4233-4418): a
    // type with a payload and one without are unrelated, whichever side has it.
    auto const passing = [](std::string_view expected, std::string_view actual) {
        return std::format(R"((component
          (component $C (import "f" (func (param "s" ({})))))
          (import "g" (func $g (param "s" ({}))))
          (instance (instantiate $C (with "f" (func $g))))))",
                           expected,
                           actual);
    };
    for (auto const* const word: { "stream", "future" })
    {
        CAPTURE(word);
        auto const of = std::format("{} u8", word);
        auto const context = std::string { "type mismatch for import `f`\ntype mismatch in function "
                                           "parameter `s`\n" };
        CHECK(endRefusal(passing(word, of), asyncFeatures()).second
              == std::format("{}expected {} type to not be present", context, word));
        CHECK(endRefusal(passing(of, word), asyncFeatures()).second
              == std::format("{}expected {} type, but found none", context, word));
        for (auto const& same: { std::string { word }, of })
            CHECK(validatedUnder(poolOfText(passing(same, same)), asyncFeatures()).has_value());
        // Nested, where the pair is a child of other types.
        CHECK(endRefusal(passing(std::format("{0} ({0})", word), std::format("{0} ({0} u8)", word)),
                         asyncFeatures())
                  .second.ends_with(std::format("expected {} type to not be present", word)));
        // One definition interned once, with no children, as the arena documents it.
        auto const component = validatedUnder(
            poolOfText(std::format("(component (type ({0})) (type (tuple ({0}))))", word)), asyncFeatures());
        REQUIRE(component.has_value());
        auto const type =
            std::get<isoline::component::types::TypeId>((*component)->scopes.front().types.front().type);
        CHECK((*component)->types[type].children.empty());
    }
}

TEST_CASE("Validator.streamBuiltinSignatures")
{
    // The stream and future built-ins' core types (wasmparser 0.263.0 component.rs:1641-2070).
    using isoline::binary::I64;
    using isoline::component::ComponentFeature;
    using isoline::component::validate::ValidationErrorCode;
    auto const features = threadingFeatures().with(ComponentFeature::Memory64);
    struct Row
    {
        std::string_view type;
        std::string_view builtin;
        FuncType signature;
    };
    auto const rows = std::vector<Row> {
        { "(stream u8)", "stream.new $t", { .params = {}, .results = { I64 } } },
        { "(future u8)", "future.new $t", { .params = {}, .results = { I64 } } },
        { "(stream u8)",
          "stream.read $t async (memory (core memory $libc \"m\"))",
          { .params = { I32, I32, I32 }, .results = { I32 } } },
        { "(stream u8)",
          "stream.read $t async (memory (core memory $libc \"m64\"))",
          { .params = { I32, I64, I64 }, .results = { I64 } } },
        { "(stream string)",
          R"(stream.read $t async (memory (core memory $libc "m")) (realloc (core func $libc "r")))",
          { .params = { I32, I32, I32 }, .results = { I32 } } },
        { "(stream string)",
          "stream.write $t async (memory (core memory $libc \"m\"))",
          { .params = { I32, I32, I32 }, .results = { I32 } } },
        { "(stream string)",
          "stream.write $t (memory (core memory $libc \"m64\"))",
          { .params = { I32, I64, I64 }, .results = { I64 } } },
        // An end is a handle: no pointer, so no realloc.
        { "(stream (stream u8))",
          "stream.read $t async (memory (core memory $libc \"m\"))",
          { .params = { I32, I32, I32 }, .results = { I32 } } },
        { "(stream)", "stream.read $t async", { .params = { I32, I32, I32 }, .results = { I32 } } },
        { "(future u8)",
          "future.read $t async (memory (core memory $libc \"m\"))",
          { .params = { I32, I32 }, .results = { I32 } } },
        { "(future u8)",
          "future.read $t async (memory (core memory $libc \"m64\"))",
          { .params = { I32, I64 }, .results = { I32 } } },
        { "(future string)",
          "future.write $t (memory (core memory $libc \"m64\"))",
          { .params = { I32, I64 }, .results = { I32 } } },
        { "(future)", "future.write $t async", { .params = { I32, I32 }, .results = { I32 } } },
        { "(stream u8)", "stream.cancel-read $t", { .params = { I32 }, .results = { I32 } } },
        { "(stream u8)", "stream.cancel-write $t async", { .params = { I32 }, .results = { I32 } } },
        { "(future u8)", "future.cancel-read $t async", { .params = { I32 }, .results = { I32 } } },
        { "(future u8)", "future.cancel-write $t", { .params = { I32 }, .results = { I32 } } },
        { "(stream u8)", "stream.drop-readable $t", { .params = { I32 }, .results = {} } },
        { "(stream u8)", "stream.drop-writable $t", { .params = { I32 }, .results = {} } },
        { "(future u8)", "future.drop-readable $t", { .params = { I32 }, .results = {} } },
        { "(future u8)", "future.drop-writable $t", { .params = { I32 }, .results = {} } },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.type, row.builtin);
        CHECK(lastCoreType(endBuiltin(row.type, row.builtin), features) == row.signature);
    }

    // Each names a type of its own family.
    for (auto const* const operation:
         { "new", "read", "write", "cancel-read", "cancel-write", "drop-readable", "drop-writable" })
    {
        CAPTURE(operation);
        for (auto const* const other: { "(future u8)", "string" })
            CHECK(endRefusal(endBuiltin(other, std::format("stream.{} $t", operation)), features)
                  == std::pair { ValidationErrorCode::StreamTypeRequired,
                                 std::format("`stream.{}` requires a stream type", operation) });
        CHECK(endRefusal(endBuiltin("(stream u8)", std::format("future.{} $t", operation)), features)
              == std::pair { ValidationErrorCode::FutureTypeRequired,
                             std::format("`future.{}` requires a future type", operation) });
    }
    CHECK(endRefusal(endBuiltin("(func)", "stream.new $t"), features).first
          == ValidationErrorCode::NotDefinedType);
    CHECK(endRefusal(endBuiltin("(stream u8)", "stream.new 9"), features).second
          == "unknown type 9: type index out of bounds");

    // A payload needs the memory; a read of one that holds a pointer also the realloc, a write not.
    for (auto const* const read: { "stream.read $t async", "future.read $t async" })
    {
        auto const* const type =
            std::string_view { read }.starts_with("stream") ? "(stream string)" : "(future string)";
        CHECK(endRefusal(endBuiltin(type, read), features).first == ValidationErrorCode::MemoryRequired);
        CHECK(
            endRefusal(endBuiltin(type, std::format("{} (memory (core memory $libc \"m\"))", read)), features)
                .first
            == ValidationErrorCode::ReallocRequired);
    }
    CHECK(endRefusal(endBuiltin("(stream u8)", "stream.write $t async"), features).first
          == ValidationErrorCode::MemoryRequired);
    // They lower: no callback, which is checked after the realloc.
    CHECK(endRefusal(endBuiltin("(stream)", "stream.read $t async (callback (core func $libc \"r\"))"),
                     features)
              .first
          == ValidationErrorCode::CallbackInLower);
    CHECK(endRefusal(endBuiltin("(stream string)",
                                "stream.read $t async (memory (core memory $libc \"m\")) "
                                "(callback (core func $libc \"r\"))"),
                     features)
              .first
          == ValidationErrorCode::ReallocRequired);
}

TEST_CASE("Validator.forwardRequiresStream")
{
    using isoline::component::ComponentFeature;
    using isoline::component::validate::ValidationErrorCode;
    auto const features = asyncFeatures().with(ComponentFeature::Forward);
    auto const joins = FuncType { .params = { I32, I32 }, .results = {} };
    CHECK(lastCoreType(endBuiltin("(stream u8)", "stream.forward $t"), features) == joins);
    CHECK(lastCoreType(endBuiltin("(future u8)", "future.forward $t"), features) == joins);
    CHECK(endRefusal(endBuiltin("(future u8)", "stream.forward $t"), features)
          == std::pair { ValidationErrorCode::StreamTypeRequired,
                         std::string { "`stream.forward` requires a stream type" } });
    CHECK(endRefusal(endBuiltin("(stream u8)", "future.forward $t"), features)
          == std::pair { ValidationErrorCode::FutureTypeRequired,
                         std::string { "`future.forward` requires a future type" } });
    CHECK(endRefusal(endBuiltin("(stream u8)", "stream.forward $t"), asyncFeatures())
          == std::pair { ValidationErrorCode::FeatureDisabled,
                         std::string { "`stream.forward` requires the component model forward feature" } });
    // The async gate first: a type there is no stream without is refused by neither.
    auto const forwardAlone = ComponentFeatureSet::defaults().with(ComponentFeature::Forward);
    for (auto const* const word: { "stream", "future" })
        for (auto const without: std::array { withoutAsync().with(ComponentFeature::Forward), forwardAlone })
            CHECK(endRefusal(endBuiltin("string", std::format("{}.forward $t", word)), without)
                  == std::pair {
                      ValidationErrorCode::FeatureDisabled,
                      std::format("`{}.forward` requires the component model async feature", word) });
}

TEST_CASE("Validator.cancelAsyncNeedsMoreAsyncBuiltins")
{
    // 🚝: an `async` cancel and a read or a write without `async`, the gate before the cancel's type and
    // after the copy's.
    using isoline::component::validate::ValidationErrorCode;
    auto const gated = [](std::string_view form, std::string_view name) {
        return std::pair {
            ValidationErrorCode::FeatureDisabled,
            std::format("{} `{}` requires the component model more async builtins feature", form, name)
        };
    };
    for (auto const* const family: { "stream", "future" })
        for (auto const* const way: { "read", "write" })
        {
            CAPTURE(family, way);
            auto const cancel = std::format("{}.cancel-{}", family, way);
            auto const copy = std::format("{}.{}", family, way);
            auto const type = std::format("({})", family);
            CHECK(endRefusal(endBuiltin(type, cancel + " $t async"), asyncFeatures())
                  == gated("async", cancel));
            CHECK(endRefusal(endBuiltin("string", cancel + " $t async"), asyncFeatures())
                  == gated("async", cancel));
            CHECK(validatedUnder(poolOfText(endBuiltin(type, cancel + " $t")), asyncFeatures()).has_value());
            CHECK(endRefusal(endBuiltin(type, copy + " $t"), asyncFeatures()) == gated("synchronous", copy));
            CHECK(endRefusal(endBuiltin("string", copy + " $t"), asyncFeatures()).first
                  == (std::string_view { family } == "stream" ? ValidationErrorCode::StreamTypeRequired
                                                              : ValidationErrorCode::FutureTypeRequired));
            // The options are checked before the gate, the memory a payload needs after it.
            CHECK(endRefusal(endBuiltin(type, copy + " $t string-encoding=utf8 string-encoding=utf8"),
                             asyncFeatures())
                      .first
                  == ValidationErrorCode::EncodingConflict);
            CHECK(endRefusal(endBuiltin(std::format("({} u8)", family), copy + " $t"), asyncFeatures())
                  == gated("synchronous", copy));
            CHECK(
                validatedUnder(poolOfText(endBuiltin(type, copy + " $t")), threadingFeatures()).has_value());
        }
}

TEST_CASE("Validator.instantiationsAreBudgeted")
{
    // wasm-tools 1.264 (instantiate-type-size.wast): every instantiation charges the type size of what it
    // instantiates, a component's or a core module's, to one budget of maxTypeSize per binary component,
    // which a nested component inherits and hands back when it ends. An empty one's size is 1.
    auto limits = ComponentLimits {};
    limits.maxTypeSize = 3;
    auto const refused = std::string { "effective type size exceeds the limit of 3" };
    CHECK(validated(poolOfText(
                        "(component (component $c) (instance (instantiate $c)) (instance (instantiate $c)))"),
                    limits)
              .has_value());
    CHECK(refusalText(
              poolOfText("(component (component $c) (instance (instantiate $c)) (instance (instantiate $c))"
                         " (instance (instantiate $c)))"),
              limits)
          == refused);
    CHECK(refusalText(poolOfText("(component (core module $m) (core instance (instantiate $m))"
                                 " (core instance (instantiate $m)) (core instance (instantiate $m)))"),
                      limits)
          == refused);
    // Into a nested component, and back out of one.
    CHECK(refusalText(
              poolOfText(
                  "(component (component $c) (instance (instantiate $c))"
                  " (component (component $d) (instance (instantiate $d)) (instance (instantiate $d))))"),
              limits)
          == refused);
    CHECK(refusalText(
              poolOfText("(component (component $c)"
                         " (component (component $d) (instance (instantiate $d)) (instance (instantiate $d)))"
                         " (instance (instantiate $c)))"),
              limits)
          == refused);
}

TEST_CASE("Validator.namesOfANestedInstanceLastForItsInstanceType")
{
    // wasm-tools 1.264 (type-export-restrictions.wast): a type an instance exported from an instance type
    // exports is named for the rest of that instance type, not only within the nested instance.
    CHECK(accepted(poolOfText(R"((component
        (type $I (instance
          (type $J (instance (type $r (record (field "a" u32))) (export "t" (type (eq $r)))))
          (export "inner" (instance $inner (type $J)))
          (alias export $inner "t" (type $t))
          (export "f" (func (param "x" $t)))))
        (import "i" (type (eq $I)))
        (export "j" (type $I))))")));
    CHECK(accepted(poolOfText(R"((component
        (type $I (instance
          (type $K (instance (type $r (record (field "a" u32))) (export "t" (type (eq $r)))))
          (type $J (instance (export "k" (instance (type $K)))))
          (export "inner" (instance $inner (type $J)))
          (alias export $inner "k" (instance $k))
          (alias export $k "t" (type $t))
          (export "f" (func (param "x" $t)))))
        (export "i" (type $I))))")));
    // A type that names it without being exported itself is still unnamed.
    CHECK(refusalText(poolOfText(R"((component
        (type $I (instance
          (type $J (instance (type $r (record (field "a" u32))) (export "t" (type (eq $r)))))
          (export "inner" (instance $inner (type $J)))
          (alias export $inner "t" (type $t))
          (type $r2 (record (field "b" $t)))
          (export "f" (func (param "x" $r2)))))
        (export "i" (type $I))))"))
          == "type not valid to be used as export");
}

TEST_CASE("Validator.liftedBorrowOfAWideLocalResource")
{
    // wasm-tools 1.264 (memory64/resources.wast, ff6e28c4c): a lift receives a borrow of a `(rep i64)`
    // resource its component defines as that i64 representation, in a compound too; a borrow of any other
    // resource, and every borrow a lower passes, is an i32 handle.
    auto const features = ComponentFeatureSet::wasi03().with(isoline::component::ComponentFeature::Memory64);
    auto const lifting = [](std::string_view params, std::string_view core) {
        return poolOfText(std::format(R"((component
          (type $x (resource (rep i64)))
          (import "y" (type $y (sub resource)))
          (core module $m (func (export "f") (param {})))
          (core instance $m (instantiate $m))
          (func (param "x" {}) (canon lift (core func $m "f")))))",
                                      core,
                                      params));
    };
    CHECK(validatedUnder(lifting("(borrow $x)", "i64"), features).has_value());
    CHECK(validatedUnder(lifting("(option (borrow $x))", "i32 i64"), features).has_value());
    CHECK(validatedUnder(lifting("(tuple u32 (borrow $x) (own $x))", "i32 i64 i32"), features).has_value());
    CHECK(validatedUnder(lifting("(borrow $y)", "i32"), features).has_value());
    auto const narrow = validatedUnder(lifting("(borrow $x)", "i32"), features);
    REQUIRE_FALSE(narrow.has_value());
    CHECK(specMessage(narrow.error())
              .starts_with("lowered parameter types `[I64]` do not match parameter types `[I32]`"));
    // A lower passes an i32 handle, the lower of the resource's own component's lift too.
    auto const lowered = validatedUnder(poolOfText(R"((component
          (type $x (resource (rep i64)))
          (core module $m (func (export "f") (param i64)))
          (core instance $m (instantiate $m))
          (func $g (param "x" (borrow $x)) (canon lift (core func $m "f")))
          (core func (canon lower (func $g)))))"),
                                        features);
    REQUIRE(lowered.has_value());
    CHECK(coreFunctionType(lowered, 1) == FuncType { .params = { I32 }, .results = {} });
}
