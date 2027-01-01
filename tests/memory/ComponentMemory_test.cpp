// SPDX-License-Identifier: Apache-2.0

// A component must never make the host run out of memory (spec §7). The component decoder's share of
// that: a vector count reserves nothing, so a count that lies about what follows fails having
// allocated nothing beyond the decoder's copy of its input; and every item it decodes is charged
// against maxDecodedItems before it is read, so input made of the smallest items, which the pool holds
// at many times their size, holds a bounded number of them: definitions, the elements of their vectors,
// type declarations and the type scopes they open alike. The validator's share: types nest only
// through indices, so a hostile type graph is refused at its depth or effective size where it is
// interned, holding no more than the types read so far.

#include <core/async/IExecutor.hpp>
#include <core/async/Offload.hpp>
#include <core/async/Task.hpp>
#include <core/async/testing/ManualExecutor.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/HostStreams.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/api/typed/AsyncTask.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/binary/testing/ComponentFixtures.hpp>
#include <isoline/component/binary/testing/DecoderFixtures.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentPlan.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/testing/Recursion.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/ValidatedComponent.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/component/validate/testing/CoreModuleValidator.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentLimit;
using isoline::component::ComponentLimits;
using isoline::component::binary::ComponentPool;
using isoline::component::binary::decodeComponent;
using isoline::component::binary::DecodeError;
using isoline::component::binary::DecodeErrorCode;
using isoline::component::binary::exceededLimit;
using isoline::component::binary::ExternDesc;
using isoline::component::binary::FunctionTypeDefinition;
using isoline::component::binary::LabeledType;
using isoline::component::binary::ListType;
using isoline::component::binary::OwnType;
using isoline::component::binary::PrimitiveValueType;
using isoline::component::binary::RecordType;
using isoline::component::binary::Sort;
using isoline::component::binary::TypeBound;
using isoline::component::binary::TypeDefinition;
using isoline::component::binary::TypeIndex;
using isoline::component::binary::testing::appendBytes;
using isoline::component::binary::testing::appendLeb128;
using isoline::component::binary::testing::Bytes;
using isoline::component::binary::testing::ComponentBuilder;
using isoline::component::binary::testing::componentOf;
using isoline::component::binary::testing::componentPreamble;
using isoline::component::binary::testing::section;
using isoline::component::binary::testing::TypeScopeBuilder;
using isoline::component::validate::validateComponent;
using isoline::component::validate::ValidationError;
using isoline::component::validate::ValidationWork;
using isoline::component::validate::testing::CoreModuleValidator;
using isoline::testing::AllocationLimit;
using isoline::testing::AllocationScope;

namespace
{

/// Whether the budget let every allocation of a decode through.
enum class Budget : uint8_t
{
    Kept,    ///< Every allocation fit.
    Refused, ///< An allocation was refused (std::bad_alloc).
};

/// What decoding under a budget came to.
struct BudgetedDecode
{
    std::optional<DecodeError> error; ///< The decode error; empty when it decoded.
    Budget budget = Budget::Kept;     ///< Whether the budget refused an allocation.
};

/// Decodes @p bytes under a budget of @p budget bytes. Nothing is asserted under the budget, as an
/// assertion allocates.
BudgetedDecode decodeUnderBudget(Bytes const& bytes, std::size_t budget, ComponentLimits const& limits)
{
    auto outcome = BudgetedDecode {};
    try
    {
        auto const limit = AllocationLimit { budget };
        auto const result = decodeComponent(bytes, ComponentFeatureSet::wasi03(), limits);
        if (!result)
            outcome.error = result.error();
    }
    catch (std::bad_alloc const&)
    {
        outcome.budget = Budget::Refused;
    }
    return outcome;
}

/// The code decoding @p bytes fails with, decoded under a budget of 4 KiB; empty when it succeeds.
std::optional<DecodeErrorCode> codeUnderBudget(Bytes const& bytes)
{
    auto const outcome = decodeUnderBudget(bytes, 4096, ComponentLimits {});
    REQUIRE(outcome.budget == Budget::Kept);
    return outcome.error.transform([](DecodeError const& error) { return error.code; });
}

/// @p count copies of @p item.
Bytes repeated(Bytes const& item, uint32_t count)
{
    auto bytes = Bytes {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        appendBytes(bytes, item);
    return bytes;
}

/// A vector of @p count copies of @p item: its count, then the items.
Bytes vectorOf(Bytes const& item, uint32_t count)
{
    auto bytes = Bytes {};
    appendLeb128(bytes, count);
    appendBytes(bytes, repeated(item, count));
    return bytes;
}

} // namespace

TEST_CASE("ComponentMemory.lyingCountsStayInBudget")
{
    // A count of 2^32 - 1 imports with three bytes left.
    auto lying = Bytes {};
    appendBytes(lying, { 0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0x00, 0x01, 0x61 });
    CHECK(codeUnderBudget(componentOf({ section(10, lying) })) == DecodeErrorCode::UnexpectedEnd);

    // A count equal to the bytes left, of elements that fail at their first byte: a decoder that
    // reserved for the count would hold a thousand definitions.
    auto equal = Bytes {};
    appendLeb128(equal, 1'000);
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1'000))
        equal.push_back(std::byte { 0xFF });
    CHECK(codeUnderBudget(componentOf({ section(10, equal) })) == DecodeErrorCode::InvalidNameKind);
    CHECK(codeUnderBudget(componentOf({ section(5, equal) })) == DecodeErrorCode::InvalidInstanceKind);
}

TEST_CASE("ComponentMemory.smallestItemsHoldAtMostFourTimesTheirInput")
{
    // Each shape is 100'000 of the smallest item of one kind, a few bytes each, which the pool would
    // hold in a definition or vector element many times that size. With maxDecodedItems at 1'000, a
    // decoder that charges every item holds its copy of the input and a thousand items, under 4 x N
    // bytes for an input of N; one that missed a kind would hold 100'000 of them, far over it.
    constexpr auto Items = uint32_t { 100'000 };
    auto limits = ComponentLimits {};
    limits.maxDecodedItems = 1'000;

    auto const custom = section(0, Bytes { std::byte { 0x00 } }); // a custom section named ""
    auto outerAlias = Bytes {};
    appendBytes(outerAlias, { 0x03, 0x02, 0x00, 0x00 }); // (alias outer 0 0 (type))
    auto coreExport = Bytes {};
    appendBytes(coreExport, { 0x00, 0x00, 0x00 }); // (export "" (func 0))
    auto coreArgument = Bytes {};
    appendBytes(coreArgument, { 0x00, 0x12, 0x00 }); // (with "" (instance 0))
    auto inlineExport = Bytes {};
    appendBytes(inlineExport, { 0x00, 0x00, 0x01, 0x00 }); // (export "" (func 0))
    auto instanceArgument = Bytes {};
    appendBytes(instanceArgument, { 0x00, 0x01, 0x00 }); // (with "" (func 0))
    auto import = Bytes {};
    appendBytes(import, { 0x00, 0x00, 0x01, 0x00 }); // (import "" (func (type 0)))
    auto const sibling = section(4, componentPreamble());

    auto coreExports = Bytes {};
    appendBytes(coreExports, { 0x01, 0x01 });
    appendBytes(coreExports, vectorOf(coreExport, Items));
    auto coreArguments = Bytes {};
    appendBytes(coreArguments, { 0x01, 0x00, 0x00 });
    appendBytes(coreArguments, vectorOf(coreArgument, Items));
    auto inlineExports = Bytes {};
    appendBytes(inlineExports, { 0x01, 0x01 });
    appendBytes(inlineExports, vectorOf(inlineExport, Items));
    auto instanceArguments = Bytes {};
    appendBytes(instanceArguments, { 0x01, 0x00, 0x00 });
    appendBytes(instanceArguments, vectorOf(instanceArgument, Items));

    // The type, core type and canonical sections' items: definitions, the elements of their vectors,
    // and the declarations of type scopes, which hold a scope of the pool each when they open one.
    auto typeOf =
        [](std::initializer_list<uint8_t> head, Bytes const& vector, std::initializer_list<uint8_t> tail) {
            auto payload = Bytes {};
            appendBytes(payload, head);
            appendBytes(payload, vector);
            appendBytes(payload, tail);
            return payload;
        };
    auto const bools = vectorOf(Bytes { std::byte { 0x7F } }, Items);
    auto const fields = vectorOf(Bytes { std::byte { 0x00 }, std::byte { 0x7F } }, Items); // "" bool
    auto const cases = vectorOf(Bytes { std::byte { 0x00 }, std::byte { 0x00 }, std::byte { 0x00 } }, Items);
    auto const labels = vectorOf(Bytes { std::byte { 0x00 } }, Items);
    auto const boolDeclarations = vectorOf(Bytes { std::byte { 0x01 }, std::byte { 0x7F } }, Items);
    auto const scopeDeclarations = vectorOf(
        Bytes { std::byte { 0x01 }, std::byte { 0x42 }, std::byte { 0x00 } }, Items); // (type (instance))
    auto coreExportDeclaration = Bytes {};
    appendBytes(coreExportDeclaration, { 0x03, 0x00, 0x00, 0x00 }); // (export "" (func (type 0)))
    auto coreFunctionType = Bytes {};
    appendBytes(coreFunctionType, { 0x60, 0x01, 0x7F, 0x00 });               // (func (param i32))
    auto const backpressure = vectorOf(Bytes { std::byte { 0x24 } }, Items); // (canon backpressure.inc)
    auto const utf8 = vectorOf(Bytes { std::byte { 0x00 } }, Items);         // string-encoding=utf8

    struct Shape
    {
        char const* name;
        Bytes bytes;
    };
    auto const shapes = std::vector<Shape> {
        { .name = "custom sections", .bytes = componentOf({ repeated(custom, Items) }) },
        { .name = "outer aliases", .bytes = componentOf({ section(6, vectorOf(outerAlias, Items)) }) },
        { .name = "core inline exports", .bytes = componentOf({ section(2, coreExports) }) },
        { .name = "core instantiation arguments", .bytes = componentOf({ section(2, coreArguments) }) },
        { .name = "inline exports", .bytes = componentOf({ section(5, inlineExports) }) },
        { .name = "instantiation arguments", .bytes = componentOf({ section(5, instanceArguments) }) },
        { .name = "imports", .bytes = componentOf({ section(10, vectorOf(import, Items)) }) },
        { .name = "sibling components", .bytes = componentOf({ repeated(sibling, Items) }) },
        { .name = "types", .bytes = componentOf({ section(7, bools) }) },
        { .name = "record fields", .bytes = componentOf({ section(7, typeOf({ 0x01, 0x72 }, fields, {})) }) },
        { .name = "variant cases", .bytes = componentOf({ section(7, typeOf({ 0x01, 0x71 }, cases, {})) }) },
        { .name = "tuple elements", .bytes = componentOf({ section(7, typeOf({ 0x01, 0x6F }, bools, {})) }) },
        { .name = "enum labels", .bytes = componentOf({ section(7, typeOf({ 0x01, 0x6D }, labels, {})) }) },
        { .name = "function parameters",
          .bytes = componentOf({ section(7, typeOf({ 0x01, 0x40 }, fields, { 0x01, 0x00 })) }) },
        { .name = "instance type declarations",
          .bytes = componentOf({ section(7, typeOf({ 0x01, 0x42 }, boolDeclarations, {})) }) },
        { .name = "instance type scopes",
          .bytes = componentOf({ section(7, typeOf({ 0x01, 0x42 }, scopeDeclarations, {})) }) },
        { .name = "core types", .bytes = componentOf({ section(3, vectorOf(coreFunctionType, Items)) }) },
        { .name = "module type declarations",
          .bytes = componentOf(
              { section(3, typeOf({ 0x01, 0x50 }, vectorOf(coreExportDeclaration, Items), {})) }) },
        { .name = "canonical definitions", .bytes = componentOf({ section(8, backpressure) }) },
        { .name = "canonical options",
          .bytes = componentOf({ section(8, typeOf({ 0x01, 0x01, 0x00, 0x00 }, utf8, {})) }) },
    };
    for (auto const& shape: shapes)
    {
        INFO(shape.name);
        auto const outcome = decodeUnderBudget(shape.bytes, 4 * shape.bytes.size(), limits);
        CHECK(outcome.budget == Budget::Kept);
        REQUIRE(outcome.error.has_value());
        CHECK(exceededLimit(*outcome.error) == ComponentLimit::DecodedItems);
    }
}

namespace
{

/// A component of @p lists list types, each the list of the one before, over u32.
Bytes listChain(uint32_t lists)
{
    auto builder = ComponentBuilder {};
    auto previous = builder.type(TypeDefinition { .type = PrimitiveValueType::U32 });
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, lists))
        previous =
            builder.type(TypeDefinition { .type = ListType { .element = TypeIndex { .index = previous } } });
    return builder.build();
}

/// A component of @p levels record types, t_i = record { a_i: t_{i-1}, b_i: t_{i-1} } over u32: a type
/// graph of 2 × levels edges whose effective size doubles with every level.
[[nodiscard]] ComponentBuilder doublingRecords(uint32_t levels)
{
    auto builder = ComponentBuilder {};
    auto previous = builder.type(TypeDefinition { .type = PrimitiveValueType::U32 });
    for (auto const level: std::views::iota(uint32_t { 1 }, levels + 1))
    {
        auto const child = TypeIndex { .index = previous };
        previous = builder.type(TypeDefinition {
            .type = RecordType {
                .fields = { LabeledType { .label = std::format("a{}", level), .type = child },
                            LabeledType { .label = std::format("b{}", level), .type = child } } } });
    }
    return builder;
}

/// What validating under a budget came to.
struct BudgetedValidation
{
    std::optional<ValidationError> error; ///< The validation error; empty when it validated.
    Budget budget = Budget::Kept;         ///< Whether the budget refused an allocation.
    ValidationWork work {};               ///< What the validation cost, when it validated.
};

/// Validates @p pool under a budget of @p budget bytes; nothing is asserted under it.
BudgetedValidation validateUnderBudget(ComponentPool pool, std::size_t budget)
{
    auto outcome = BudgetedValidation {};
    auto coreModules = CoreModuleValidator {};
    try
    {
        auto const limit = AllocationLimit { budget };
        auto result = validateComponent(
            std::move(pool), ComponentFeatureSet::defaults(), ComponentLimits {}, coreModules);
        if (!result)
            outcome.error = std::move(result.error());
        else
            outcome.work = (*result)->work;
    }
    catch (std::bad_alloc const&)
    {
        outcome.budget = Budget::Refused;
    }
    return outcome;
}

} // namespace

namespace
{

/// What decoding and validating a component may hold per byte of it, beyond FixedComponentBytes.
///
/// The pool and the arena turn each definition into structs and vectors several times its encoding,
/// and a vector holds up to twice what it uses, more while it grows (by 2 in libstdc++ and libc++, by
/// 1.5 in the MSVC STL, whose debug build adds a proxy per container). Measured under Clang/libstdc++
/// with ASan, a list chain holds about 46 bytes per byte while decoded and validated and shallow
/// records about 37; under MSVC's debug STL about 62 and 41. The bound leaves room above them for
/// any standard library, and stays far below a hold that grows faster than the input: kept copies of
/// what was read so far, one per definition, pass it within the first few thousand definitions.
constexpr auto BytesPerComponentByte = std::size_t { 512 };

/// What decoding and validating may hold whatever the component: the empty component's cost.
constexpr auto FixedComponentBytes = std::size_t { 64 } * 1024;

/// The budget of a component of @p bytes bytes.
[[nodiscard]] constexpr std::size_t componentBudget(std::size_t bytes) noexcept
{
    return FixedComponentBytes + (BytesPerComponentByte * bytes);
}

} // namespace

TEST_CASE("TypeArena.depthCapLinearMemory")
{
    // A list chain 100'000 deep, decoded and validated: refused at depth 101, holding no more than its
    // budget per byte of the component (BytesPerComponentByte), at n and at 2n.
    for (auto const lists: { uint32_t { 50'000 }, uint32_t { 100'000 } })
    {
        auto const bytes = listChain(lists);
        auto outcome = BudgetedValidation {};
        try
        {
            auto coreModules = CoreModuleValidator {};
            auto const limit = AllocationLimit { componentBudget(bytes.size()) };
            auto pool = decodeComponent(bytes, ComponentFeatureSet::defaults(), ComponentLimits {});
            if (pool)
            {
                auto const validated = validateComponent(
                    std::move(*pool), ComponentFeatureSet::defaults(), ComponentLimits {}, coreModules);
                if (!validated)
                    outcome.error = validated.error();
            }
        }
        catch (std::bad_alloc const&)
        {
            outcome.budget = Budget::Refused;
        }
        INFO(std::format("{} lists, {} bytes", lists, bytes.size()));
        CHECK(outcome.budget == Budget::Kept);
        REQUIRE(outcome.error.has_value());
        CHECK(isoline::component::validate::exceededLimit(*outcome.error) == ComponentLimit::TypeDepth);
        CHECK(outcome.error->position.definition == ComponentLimits {}.maxTypeDepth);
    }
}

TEST_CASE("TypeArena.doublingChainInBudget")
{
    // 1'000 levels of t_i = record { a_i: t_{i-1}, b_i: t_{i-1} }, distinct labels per level: refused
    // at effective size, the validation holding under 4 MiB beyond the pool it is handed.
    auto const builder = doublingRecords(1'000);
    auto const outcome = validateUnderBudget(builder.pool(), std::size_t { 4 } << 20U);
    CHECK(outcome.budget == Budget::Kept);
    REQUIRE(outcome.error.has_value());
    CHECK(isoline::component::validate::exceededLimit(*outcome.error) == ComponentLimit::TypeSize);
}

TEST_CASE("Validator.acceptedComponentLinearMemory")
{
    // An accepted component of n shallow records, each its own type (distinct labels): validation holds
    // no more than its budget per byte of the component (BytesPerComponentByte), at n and at 2n.
    for (auto const records: { uint32_t { 50'000 }, uint32_t { 100'000 } })
    {
        auto builder = ComponentBuilder {};
        for (auto const index: std::views::iota(uint32_t { 0 }, records))
            std::ignore = builder.type(TypeDefinition {
                .type = RecordType { .fields = { LabeledType { .label = std::format("f{}", index),
                                                               .type = PrimitiveValueType::U32 } } } });
        auto const budget = componentBudget(builder.build().size());
        auto const outcome = validateUnderBudget(builder.pool(), budget);
        INFO(std::format("{} records, budget {} bytes", records, budget));
        CHECK(outcome.budget == Budget::Kept);
        CHECK_FALSE(outcome.error.has_value());
    }
}

TEST_CASE("Validator.freshInstancesShareTheirNames")
{
    // An instance type of 100 exports with 10 KB names, each a function returning an own of the
    // resource it defines, imported 1'000 times: each import mints the resource afresh and rewrites the
    // types naming it, but shares the names. Copying them would take 1'000 x 100 x 10 KB = 1 GB from
    // 1 MB of input; the validation holds under 32 MiB beyond the pool it is handed.
    auto declarations = TypeScopeBuilder {};
    auto const resource = declarations.exportItem(
        "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    auto const own = declarations.type(TypeDefinition { .type = OwnType { .resource = resource } });
    auto const make = declarations.type(TypeDefinition {
        .type = FunctionTypeDefinition { .params = {}, .result = TypeIndex { .index = own } } });
    for (auto const index: std::views::iota(0, 100))
        std::ignore = declarations.exportItem(std::format("{}-{}", std::string(10'000, 'a'), index),
                                              ExternDesc { .sort = Sort::Func, .index = make });
    auto builder = ComponentBuilder {};
    auto const instance = builder.instanceType(std::move(declarations));
    for (auto const index: std::views::iota(0, 1'000))
        std::ignore = builder.import(std::format("i{}", index),
                                     ExternDesc { .sort = Sort::Instance, .index = instance });
    auto const outcome = validateUnderBudget(builder.pool(), std::size_t { 32 } << 20U);
    CHECK(outcome.budget == Budget::Kept);
    CHECK_FALSE(outcome.error.has_value());
}

TEST_CASE("Validator.manyAliasesLinear")
{
    // 100'000 outer aliases of one type into a nested component, each walked for resources and charged
    // to the component's budget of maxTypeSize: validation holds no more than its budget per byte of
    // the component, at n and at 2n. The memory bound is the budget, not a ratio of the two peaks: the
    // index space is one vector, whose capacity at 2n is up to 3 x its capacity at n with the MSVC
    // STL's growth of 1.5 (measured 2.24 x there), so a 2.2 x ratio would assert the STL, not the
    // validator. Time is the work counted, which no library changes: twice the aliases, twice the work.
    auto const validateWith = [](uint32_t aliases) {
        auto builder = ComponentBuilder {};
        auto const tuple = builder.type(
            TypeDefinition { .type = isoline::component::binary::TupleType {
                                 .elements = { PrimitiveValueType::U32, PrimitiveValueType::U32 } } });
        auto nested = ComponentBuilder {};
        for ([[maybe_unused]] auto const alias: std::views::iota(uint32_t { 0 }, aliases))
            std::ignore = nested.aliasOuter(Sort::Type, 1, tuple);
        std::ignore = builder.nested(std::move(nested));
        auto const budget = componentBudget(builder.build().size());
        auto const outcome = validateUnderBudget(builder.pool(), budget);
        INFO(std::format("{} aliases, budget {} bytes", aliases, budget));
        CHECK(outcome.budget == Budget::Kept);
        CHECK_FALSE(outcome.error.has_value());
        return outcome.work.resourceWalkSteps + outcome.work.subtypingSteps;
    };
    auto const single = validateWith(50'000);
    auto const twice = validateWith(100'000);
    INFO(std::format("work {} at n, {} at 2n", single, twice));
    CHECK(single >= 50'000);
    CHECK(twice * 10 <= single * 21);
}

TEST_CASE("Validator.manyExportAliasesLinear")
{
    // An instance of 50'000 exports, each aliased once: the instance's exports are indexed by name
    // once, so each alias costs O(log n) and the validation holds within its budget at n and 2n (a
    // budget, not a ratio, for the reason Validator.manyAliasesLinear gives).
    auto const validateWith = [](uint32_t exports) {
        auto declarations = TypeScopeBuilder {};
        auto const function = declarations.type(
            TypeDefinition { .type = FunctionTypeDefinition { .params = {}, .result = std::nullopt } });
        for (auto const index: std::views::iota(uint32_t { 0 }, exports))
            std::ignore = declarations.exportItem(std::format("f{}", index),
                                                  ExternDesc { .sort = Sort::Func, .index = function });
        auto builder = ComponentBuilder {};
        auto const instance = builder.instanceType(std::move(declarations));
        std::ignore = builder.import("i", ExternDesc { .sort = Sort::Instance, .index = instance });
        for (auto const index: std::views::iota(uint32_t { 0 }, exports))
            std::ignore = builder.aliasExport(0, std::format("f{}", index), Sort::Func);
        auto const budget = componentBudget(builder.build().size());
        auto const outcome = validateUnderBudget(builder.pool(), budget);
        INFO(std::format("{} exports, budget {} bytes", exports, budget));
        CHECK(outcome.budget == Budget::Kept);
        CHECK_FALSE(outcome.error.has_value());
        return outcome.work.exportLookupSteps;
    };
    // An index per instance: n entries indexed once and n lookups, at n as at 2n.
    auto const single = validateWith(25'000);
    auto const twice = validateWith(50'000);
    INFO(std::format("export lookup work {} at n, {} at 2n", single, twice));
    CHECK(single == 50'000);
    CHECK(twice * 10 <= single * 21);
}

TEST_CASE("Validator.sharedClosedTypeWalkedOnce")
{
    // A closed component type (it binds the resource its functions name) of 2'000 functions, aliased
    // into 1'000 nested components (maxComponents): each alias must check it names no outer resource,
    // which wasm-tools walks every time (1'000 x 2'000 types). Found closed once, it is skipped after:
    // the validation stays within its budget, and its walk grows by a step per component: at n and 2n
    // components, the walk differs by n steps' worth, not by n x 2'000.
    auto const validateWith = [](uint32_t components) {
        auto declarations = TypeScopeBuilder {};
        auto const resource = declarations.import(
            "r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
        auto const own = declarations.type(TypeDefinition { .type = OwnType { .resource = resource } });
        for (auto const index: std::views::iota(0, 2'000))
        {
            auto const function = declarations.type(TypeDefinition {
                .type =
                    FunctionTypeDefinition { .params = { LabeledType { .label = std::format("p{}", index),
                                                                       .type = TypeIndex { .index = own } } },
                                             .result = std::nullopt } });
            std::ignore = declarations.import(std::format("f{}", index),
                                              ExternDesc { .sort = Sort::Func, .index = function });
        }
        auto builder = ComponentBuilder {};
        auto const closed = builder.componentType(std::move(declarations));
        for ([[maybe_unused]] auto const component: std::views::iota(uint32_t { 0 }, components))
        {
            auto nested = ComponentBuilder {};
            std::ignore = nested.aliasOuter(Sort::Type, 1, closed);
            std::ignore = builder.nested(std::move(nested));
        }
        auto const outcome = validateUnderBudget(builder.pool(), componentBudget(builder.build().size()));
        CHECK(outcome.budget == Budget::Kept);
        if (outcome.error)
            FAIL(isoline::component::validate::specMessage(*outcome.error));
        return outcome.work.resourceWalkSteps;
    };
    auto const single = validateWith(500);
    auto const twice = validateWith(1'000);
    INFO(std::format("resource walk {} at n, {} at 2n", single, twice));
    // The type walked once (its 2'000 functions, a parameter each, and their resource) at either size.
    CHECK(single >= 2'000);
    CHECK(twice - single <= uint64_t { 500 } * 4);
}

// Component values (P11 Task 9): every byte a Values holds is charged to its store's LiveBytesBudget
// before the host allocates it, so a guest's deep or wide values are refused by the budget, by name,
// and never reach the host's allocator beyond it; a count that lies is refused before anything grows;
// and whatever path a build leaves by, its charge is released.

namespace
{

using isoline::component::canonical::LiveBytesBudget;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::ValueErrorCode;
using isoline::component::types::DefinedType;
using isoline::component::types::TypeArena;
using isoline::component::types::TypeId;
using isoline::component::types::ValueKind;

/// What a builder holds besides its charged storage: its frame stack (as deep as the type), its root
/// types, an error's path and detail, and a debug standard library's container proxies.
constexpr auto FixedBuilderBytes = std::size_t { 64 } * 1024;

/// The value types the cases build.
struct ValueTypes
{
    TypeArena arena { ComponentLimits {} };
    TypeId string = arena.primitive(ValueKind::String);
    TypeId bytes =
        intern(DefinedType { .kind = ValueKind::List, .children = { arena.primitive(ValueKind::U8) } });
    TypeId strings = intern(DefinedType { .kind = ValueKind::List, .children = { string } });
    TypeId nested = intern(DefinedType { .kind = ValueKind::List, .children = { strings } });
    TypeId map = intern(DefinedType { .kind = ValueKind::Map, .children = { string, string } });
    TypeId records = intern(DefinedType {
        .kind = ValueKind::List,
        .children = { intern(DefinedType { .kind = ValueKind::Record,
                                           .children = { string, arena.primitive(ValueKind::U32) },
                                           .labels = { "s", "n" } }) } });

    [[nodiscard]] TypeId intern(DefinedType type)
    {
        auto const id = arena.intern(std::move(type));
        REQUIRE(id.has_value());
        return *id;
    }
};

/// What a build under a host allocation limit came to.
struct BudgetedBuild
{
    std::optional<ValueErrorCode> error; ///< The builder's error; empty when it built.
    Budget budget = Budget::Kept;        ///< Whether the host limit refused an allocation.
};

} // namespace

TEST_CASE("Values.lyingCountsRefusedBeforeAllocation")
{
    // A count of 2^32 - 1 for a list of bytes (4 GiB of pool), of strings (2^32 nodes), of lists of
    // strings and for a map: each is refused by the store's budget at begin(), while the host lets
    // the builder allocate no more than its fixed bytes.
    auto const types = ValueTypes {};
    for (auto const type: { types.bytes, types.strings, types.nested, types.map })
    {
        auto const budget = std::make_shared<LiveBytesBudget>(ComponentLimits {}.maxLiveValueBytes);
        auto outcome = BudgetedBuild {};
        try
        {
            auto const limit = AllocationLimit { FixedBuilderBytes };
            auto builder = ValueBuilder { types.arena, std::span { &type, 1 }, budget };
            builder.begin(std::numeric_limits<uint32_t>::max());
            if (builder.error())
                outcome.error = builder.error()->code;
        }
        catch (std::bad_alloc const&)
        {
            outcome.budget = Budget::Refused;
        }
        INFO(std::format("type {}", type.value));
        CHECK(outcome.budget == Budget::Kept);
        CHECK(outcome.error == ValueErrorCode::Budget);
        CHECK(budget->live() == 0);
    }
}

TEST_CASE("Values.hostMemoryFollowsTheBudget")
{
    // A list of 10'000 lists of 100 strings of 1 KiB (a GiB in all) against a budget of 4 MiB: the
    // budget refuses a growth by name, the host never holds more than the budget and the builder's
    // fixed bytes, and the refused build's death leaves the budget empty.
    constexpr auto Limit = uint64_t { 4 } << 20U;
    auto const types = ValueTypes {};
    auto const text = std::string(1024, 'v');
    auto const budget = std::make_shared<LiveBytesBudget>(Limit);
    auto outcome = BudgetedBuild {};
    auto peak = std::size_t { 0 };
    {
        auto const scope = AllocationScope {};
        try
        {
            auto const limit = AllocationLimit { Limit + FixedBuilderBytes };
            auto builder = ValueBuilder { types.arena, std::span { &types.nested, 1 }, budget };
            builder.begin(10'000);
            for ([[maybe_unused]] auto const list: std::views::iota(0, 10'000))
            {
                builder.begin(100);
                for ([[maybe_unused]] auto const index: std::views::iota(0, 100))
                    builder.string(text);
                builder.end();
                if (builder.error())
                    break;
            }
            if (builder.error())
                outcome.error = builder.error()->code;
        }
        catch (std::bad_alloc const&)
        {
            outcome.budget = Budget::Refused;
        }
        peak = scope.peakBytes();
    }
    INFO(std::format("host peak {} bytes for a budget of {}", peak, Limit));
    CHECK(outcome.budget == Budget::Kept);
    CHECK(outcome.error == ValueErrorCode::Budget);
    CHECK(peak <= Limit + FixedBuilderBytes);
    CHECK(budget->live() == 0);
}

TEST_CASE("Values.unwindReleasesTheCharge", "[host-memory]")
{
    // The host refuses an allocation the budget allowed (its limit is far below the budget's): the
    // std::bad_alloc leaves the builder's step, the builder is destroyed while it unwinds, and the
    // budget is left as it was before the build.
    auto const types = ValueTypes {};
    auto const text = std::string(100, 'u');
    auto const budget = std::make_shared<LiveBytesBudget>(uint64_t { 64 } << 20U);
    auto outcome = BudgetedBuild {};
    try
    {
        auto const limit = AllocationLimit { std::size_t { 1 } << 20U };
        auto builder = ValueBuilder { types.arena, std::span { &types.strings, 1 }, budget };
        builder.begin(100'000);
        for ([[maybe_unused]] auto const index: std::views::iota(0, 100'000))
            builder.string(text);
        if (builder.error())
            outcome.error = builder.error()->code;
    }
    catch (std::bad_alloc const&)
    {
        outcome.budget = Budget::Refused;
    }
    CHECK(outcome.budget == Budget::Refused);
    CHECK_FALSE(outcome.error.has_value());
    CHECK(budget->live() == 0);
}

TEST_CASE("Values.buildLinearMemory")
{
    // A list of n records of a 16-byte string and a u32, built and held: the host's peak at 2n is
    // at most 2.2 times its peak at n (each storage grows by doubling, so its peak doubles too).
    auto const types = ValueTypes {};
    auto const text = std::string(16, 'r');
    auto const peakFor = [&](uint32_t records) {
        auto const budget = std::make_shared<LiveBytesBudget>(ComponentLimits {}.maxLiveValueBytes);
        auto const scope = AllocationScope {};
        auto builder = ValueBuilder { types.arena, std::span { &types.records, 1 }, budget };
        builder.begin(records);
        for (auto const index: std::views::iota(uint32_t { 0 }, records))
            builder.begin(2).string(text).scalar(index).end();
        builder.end();
        auto const values = builder.finish();
        auto const peakBytes = scope.peakBytes();
        REQUIRE(values.has_value());
        CHECK(values->hostBytes() == budget->live());
        return peakBytes;
    };
    auto const single = peakFor(50'000);
    auto const twice = peakFor(100'000);
    INFO(std::format("peak {} bytes at n, {} at 2n", single, twice));
    CHECK(twice * 10 <= single * 22);
}

// The plans' share: one plan per component definition, each definition a step or none, so planning holds
// memory linear in the component however often it instantiates its children.

using isoline::component::binary::CoreInlineExport;
using isoline::component::binary::CoreSort;
using isoline::component::binary::testing::doublingComponent;
using isoline::component::runtime::buildPlans;

namespace
{

/// The most buildPlans() holds at once for @p builder's component, validated beforehand.
std::size_t planningPeak(ComponentBuilder const& builder)
{
    auto coreModules = CoreModuleValidator {};
    auto const validated =
        validateComponent(builder.pool(), ComponentFeatureSet::wasi03(), ComponentLimits {}, coreModules);
    REQUIRE(validated.has_value());
    auto const scope = AllocationScope {};
    auto const plans = buildPlans(**validated);
    auto const peakBytes = scope.peakBytes();
    CHECK(plans.plans.size() == (*validated)->pool.components.size());
    return peakBytes;
}

} // namespace

TEST_CASE("ComponentPlan.linearInInputMemory")
{
    // n levels each instantiating the previous twice, which inlining would make 2^(n - 1) instances of:
    // planning 2n levels holds at most 2.2 times what n levels hold.
    auto const single = planningPeak(doublingComponent(45));
    auto const twice = planningPeak(doublingComponent(90));
    INFO(std::format("peak {} bytes at n, {} at 2n", single, twice));
    CHECK(twice * 10 <= single * 22);
}

TEST_CASE("ComponentPlan.longNamesCopiedOnce")
{
    // A core instance of n inline exports with 1'000-byte names, each aliased once: a plan copies each
    // name once per definition naming it, so 2n exports hold at most 2.2 times what n hold.
    auto const peakFor = [](uint32_t exports) {
        auto builder = ComponentBuilder {};
        auto const type = builder.type(TypeDefinition { .type = FunctionTypeDefinition {} });
        auto const function = builder.import("f", ExternDesc { .sort = Sort::Func, .index = type });
        auto const lowered = builder.canonLower(function, {});
        auto entries = std::vector<CoreInlineExport> {};
        for (auto const index: std::views::iota(uint32_t { 0 }, exports))
            entries.push_back(CoreInlineExport { .name = std::format("{}{}", std::string(1'000, 'n'), index),
                                                 .sort = CoreSort::Func,
                                                 .index = lowered });
        auto const instance = builder.coreInlineExports(entries);
        for (auto const& entry: entries)
            std::ignore = builder.aliasCoreExport(instance, entry.name, CoreSort::Func);
        return planningPeak(builder);
    };
    auto const single = peakFor(2'000);
    auto const twice = peakFor(4'000);
    INFO(std::format("peak {} bytes at n, {} at 2n", single, twice));
    CHECK(single >= std::size_t { 2'000 } * 2 * 1'000);
    CHECK(twice * 10 <= single * 22);
}

// The whole path's share, each case under a hostile input of the plan's list (Task 24): a component
// loaded through api::Component::load, instantiated in a ComponentStore and called. Each asserts that
// what the host holds grows linearly in the input (at 2n at most 2.2 times what it holds at n, or 3.3
// under the MSVC STL's growth factor), or that a cap the test sets refuses the input before the host
// holds more than the test's budget.

using isoline::component::api::ComponentConfig;
using isoline::component::api::ComponentLoadError;
using isoline::component::binary::CanonBuiltin;
using isoline::component::binary::CanonDefinition;
using isoline::component::binary::CanonOptionKind;
using isoline::component::binary::DefinedValueType;
using isoline::component::canonical::TrapCode;
using isoline::component::runtime::InstantiationFailureKind;
using isoline::component::runtime::StoreState;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::coreModule;
using isoline::component::runtime::testing::functionType;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::measureHop;
using isoline::component::runtime::testing::option;
using isoline::component::runtime::testing::PageBytes;
using isoline::component::runtime::testing::RecursionHarness;
using isoline::component::runtime::testing::RecursionOptions;
using isoline::component::runtime::testing::runOnStack;
using isoline::component::runtime::testing::stackFor;
using isoline::component::runtime::testing::trapCodeOf;
using isoline::component::runtime::testing::u32Result;

namespace
{

/// Whether a load gave a component.
enum class LoadOutcome : uint8_t
{
    Refused, ///< It was refused.
    Loaded,  ///< It loaded.
};

/// What loading one component came to, and what the load held at its peak.
struct MeasuredLoad
{
    LoadOutcome outcome = LoadOutcome::Refused; ///< Whether it loaded.
    std::optional<ComponentLimit> refusedAt;    ///< The cap the load was refused at, if it names one.
    std::size_t peakBytes = 0;                  ///< The most the load held at once.
};

/// The cap a refused load names, if it names one.
[[nodiscard]] std::optional<ComponentLimit> limitOf(ComponentLoadError const& error)
{
    if (auto const* decoding = std::get_if<DecodeError>(&error))
        return exceededLimit(*decoding);
    if (auto const* validating = std::get_if<ValidationError>(&error))
        return isoline::component::validate::exceededLimit(*validating);
    return std::nullopt;
}

/// Loads @p bytes on the Reference engine, measuring what the load holds. Nothing is asserted while it is
/// measured.
[[nodiscard]] MeasuredLoad measureLoad(Bytes const& bytes)
{
    auto engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto loader = isoline::component::api::EngineCoreModuleLoader { engine };
    auto validator = isoline::component::api::EngineCoreModuleValidator { engine };
    auto measured = MeasuredLoad {};
    auto const scope = AllocationScope {};
    {
        auto loaded =
            isoline::component::api::Component::load(engine, bytes, ComponentConfig {}, loader, validator);
        if (loaded)
            measured.outcome = LoadOutcome::Loaded;
        else
            measured.refusedAt = limitOf(loaded.error());
    }
    measured.peakBytes = scope.peakBytes();
    return measured;
}

/// How much more than twice what n holds a linear hold may take at 2n, in tenths: what a container's growth
/// factor allows, since a vector of n elements may sit just past a growth and one of 2n just before the
/// next. libstdc++ and libc++ grow by 2, so their peaks double with the input (2.2, the plan's bound); the
/// MSVC STL grows by 1.5, which takes a linear peak to as much as 3 times at 2n (3.3). A quadratic hold
/// takes 4 times either way.
#ifdef _MSVC_STL_VERSION
constexpr auto LinearTenths = std::size_t { 33 };
#else
constexpr auto LinearTenths = std::size_t { 22 };
#endif

/// Whether @p twice, measured at an input twice @p single's, is within LinearTenths of it.
[[nodiscard]] bool linear(std::size_t single, std::size_t twice)
{
    return twice * 10 <= single * LinearTenths;
}

/// A chain of @p depth components, each but the innermost nesting the next and instantiating it once.
[[nodiscard]] Bytes nestedChain(uint32_t depth)
{
    auto builder = ComponentBuilder {};
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 1 }, depth))
    {
        auto outer = ComponentBuilder {};
        auto const child = outer.nested(std::move(builder));
        std::ignore = outer.instantiate(child, {});
        builder = std::move(outer);
    }
    return builder.build();
}

/// A component defining the resource r and exporting fill(n: u32) -> u32, which makes n handles of r and
/// returns the last one's index, and drop-down(last: u32, n: u32), which drops the n handles last, last - 1,
/// …: the order that frees a table's slots from its top down.
[[nodiscard]] Bytes handleComponent()
{
    auto builder = ComponentBuilder {};
    auto const resource = builder.resource();
    auto const builtin = [&](CanonBuiltin which) {
        return builder.canon(CanonDefinition {
            .builtin = which, .immediates = { resource }, .options = {}, .result = std::nullopt });
    };
    auto const builtins = builder.coreInlineExports({
        CoreInlineExport {
            .name = "new", .sort = CoreSort::Func, .index = builtin(CanonBuiltin::ResourceNew) },
        CoreInlineExport {
            .name = "drop", .sort = CoreSort::Func, .index = builtin(CanonBuiltin::ResourceDrop) },
    });
    auto const instance = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (import "r" "new" (func $new (param i32) (result i32)))
      (import "r" "drop" (func $drop (param i32)))
      (func (export "fill") (param $n i32) (result i32)
        (local $i i32) (local $last i32)
        (block $done
          (loop $next
            (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
            (local.set $last (call $new (local.get $i)))
            (local.set $i (i32.add (local.get $i) (i32.const 1)))
            (br $next)))
        (local.get $last))
      (func (export "drop-down") (param $last i32) (param $n i32)
        (block $done
          (loop $next
            (br_if $done (i32.eqz (local.get $n)))
            (call $drop (local.get $last))
            (local.set $last (i32.sub (local.get $last) (i32.const 1)))
            (local.set $n (i32.sub (local.get $n) (i32.const 1)))
            (br $next)))))
    )")),
                                                  { { "r", builtins } });
    auto const fillType = functionType(builder, { PrimitiveValueType::U32 }, PrimitiveValueType::U32);
    auto const dropType =
        functionType(builder, { PrimitiveValueType::U32, PrimitiveValueType::U32 }, std::nullopt);
    std::ignore = builder.exportItem(
        "fill",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "fill", CoreSort::Func), {}, fillType));
    std::ignore = builder.exportItem(
        "drop-down",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "drop-down", CoreSort::Func), {}, dropType));
    return builder.build();
}

/// A store of handleComponent(), instantiated, under the default caps.
struct HandleHarness
{
    HandleHarness(): harness { handleComponent() }, root { harness.instance() } {}

    /// fill(n).
    [[nodiscard]] isoline::component::runtime::testing::CallOutcome fill(uint32_t count) const
    {
        return call(*harness.store, root, "fill", [&](ValueBuilder& args) { args.scalar(count); });
    }

    /// drop-down(last, n).
    [[nodiscard]] isoline::component::runtime::testing::CallOutcome dropDown(uint32_t last,
                                                                             uint32_t count) const
    {
        return call(
            *harness.store, root, "drop-down", [&](ValueBuilder& args) { args.scalar(last).scalar(count); });
    }

    Harness harness;
    uint32_t root = 0;
};

/// A component exporting list(n: u32) -> list<u8> and text(n: u32) -> string, whose results claim n bytes
/// at offset 16 of a memory of @p pages pages, whatever the memory holds.
[[nodiscard]] Bytes lyingComponent(uint32_t pages)
{
    auto builder = ComponentBuilder {};
    auto const instance = builder.coreInstantiate(builder.coreModule(coreModule(std::format(R"((module
      (memory (export "mem") {})
      (func $claim (param $n i32) (result i32)
        (i32.store (i32.const 0) (i32.const 16))
        (i32.store (i32.const 4) (local.get $n))
        (i32.const 0))
      (export "list" (func $claim))
      (export "text" (func $claim)))
    )",
                                                                                            pages))),
                                                  {});
    auto const options = std::vector { option(CanonOptionKind::Memory,
                                              builder.aliasCoreExport(instance, "mem", CoreSort::Memory)) };
    auto const bytes = builder.type(
        TypeDefinition { .type = DefinedValueType { ListType { .element = PrimitiveValueType::U8 } } });
    std::ignore = builder.exportItem(
        "list",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "list", CoreSort::Func),
                          options,
                          functionType(builder, { PrimitiveValueType::U32 }, TypeIndex { .index = bytes })));
    std::ignore = builder.exportItem(
        "text",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(instance, "text", CoreSort::Func),
                          options,
                          functionType(builder, { PrimitiveValueType::U32 }, PrimitiveValueType::String)));
    return builder.build();
}

} // namespace

TEST_CASE("ComponentMemory.deepTypes")
{
    // A list chain n deep, loaded: refused at its depth (TypeDepth), holding at 2n at most 2.2 times what it
    // holds at n, so a deeper chain costs its bytes and no more.
    auto const single = measureLoad(listChain(50'000));
    auto const twice = measureLoad(listChain(100'000));
    INFO(std::format("peak {} bytes at n, {} at 2n", single.peakBytes, twice.peakBytes));
    CHECK(single.refusedAt == ComponentLimit::TypeDepth);
    CHECK(twice.refusedAt == ComponentLimit::TypeDepth);
    CHECK(linear(single.peakBytes, twice.peakBytes));
}

TEST_CASE("ComponentMemory.doublingGraphs")
{
    // n levels of records, each naming the previous twice, loaded: an effective size of 2^n, refused at
    // maxTypeSize, the load holding at 2n levels at most 2.2 times what it holds at n.
    auto const single = measureLoad(doublingRecords(500).build());
    auto const twice = measureLoad(doublingRecords(1'000).build());
    INFO(std::format("peak {} bytes at n, {} at 2n", single.peakBytes, twice.peakBytes));
    CHECK(single.refusedAt == ComponentLimit::TypeSize);
    CHECK(twice.refusedAt == ComponentLimit::TypeSize);
    CHECK(linear(single.peakBytes, twice.peakBytes));
}

TEST_CASE("ComponentMemory.deepNesting")
{
    // Components nested n deep, each instantiating the next: loaded and instantiated, which walks the
    // nesting on an explicit stack, holding at 2n at most 2.2 times what n holds. One past maxNesting is
    // refused at load, and so is a thousand past it, under the budget of a component of its size.
    auto const instantiated = [](uint32_t depth) {
        auto const bytes = nestedChain(depth);
        auto instances = std::size_t { 0 };
        auto peakBytes = std::size_t { 0 };
        {
            auto const scope = AllocationScope {};
            auto harness = Harness { bytes };
            if (harness.instantiate().has_value())
                instances = harness.store->resources().instances().size();
            peakBytes = scope.peakBytes();
        }
        // Checked outside the measured scope, so that what Catch2 records is not counted.
        CHECK(instances == depth);
        return peakBytes;
    };
    auto const single = instantiated(45);
    auto const twice = instantiated(90);
    INFO(std::format("peak {} bytes at n, {} at 2n", single, twice));
    CHECK(linear(single, twice));

    auto const deepest = ComponentLimits {}.maxNesting;
    CHECK(measureLoad(nestedChain(deepest)).outcome == LoadOutcome::Loaded);
    CHECK(measureLoad(nestedChain(deepest + 1)).refusedAt == ComponentLimit::Nesting);
    auto const hostile = nestedChain(deepest + 1'000);
    auto const refused = measureLoad(hostile);
    CHECK(refused.refusedAt == ComponentLimit::Nesting);
    CHECK(refused.peakBytes <= componentBudget(hostile.size()));
}

namespace
{

/// A core module of @p exports function exports, instantiated @p instances times: about 6 bytes per export
/// and 4 per instantiation, so a load that copied every export into every instance would hold the product.
[[nodiscard]] Bytes manyExportsManyInstances(uint32_t exports, uint32_t instances)
{
    auto text = std::string { "(module (func $f)" };
    for (auto const index: std::views::iota(uint32_t { 0 }, exports))
        text += std::format(" (export \"{}\" (func $f))", index);
    text += ")";
    auto builder = ComponentBuilder {};
    auto const module = builder.coreModule(coreModule(text));
    for ([[maybe_unused]] auto const instance: std::views::iota(uint32_t { 0 }, instances))
        std::ignore = builder.coreInstantiate(module, {});
    return builder.build();
}

} // namespace

TEST_CASE("ComponentMemory.manyExportsInManyInstances")
{
    // The forwarding proof keeps each instance's import origins and looks its exports up through its module:
    // at twice the exports and twice the instances, what the load holds doubles, where a copy of every
    // export per instance would take four times as much (600 x 1,024 copies are some 24 MB).
    constexpr auto Exports = uint32_t { 600 };
    constexpr auto Instances = uint32_t { 1'024 };
    auto const single = measureLoad(manyExportsManyInstances(Exports, Instances));
    auto const twice = measureLoad(manyExportsManyInstances(2 * Exports, 2 * Instances));
    REQUIRE(single.outcome == LoadOutcome::Loaded);
    REQUIRE(twice.outcome == LoadOutcome::Loaded);
    INFO(std::format("peak {} bytes at n, {} at 2n", single.peakBytes, twice.peakBytes));
    CHECK(linear(single.peakBytes, twice.peakBytes));
}

namespace
{

/// A component with many of one kind of definition, and how many times over what they make a store keep may
/// be counted.
struct RecordShape
{
    std::string_view name;              ///< What it has many of.
    std::string_view prelude;           ///< The definitions they use.
    std::string (*one)(uint32_t index); ///< One of them, by its index.
    uint64_t slack;                     ///< The most times over it is counted.
};

/// A core function and a component function that lifts it.
constexpr auto OneFunction = std::string_view { R"(
  (core module $m (memory (export "mem") 0) (func (export "f")))
  (core instance $i (instantiate $m))
  (alias core export $i "mem" (core memory $mem))
  (alias core export $i "f" (core func $f))
  (func $g (canon lift (core func $f)))
  (type $own (resource (rep i32)))
  (type $s (stream u8)))" };

/// The kinds of records a component's definitions make a store keep (component::runtime::ComponentRecords),
/// each with the definitions that make it.
constexpr auto RecordShapes = std::to_array<RecordShape>({
    { .name = "nothing", .prelude = "", .one = [](uint32_t) { return std::string {}; }, .slack = 4 },
    { .name = "component instances",
      .prelude = "(component $c)",
      .one = [](uint32_t) { return std::string { "(instance (instantiate $c))" }; },
      .slack = 4 },
    { .name = "aliases",
      .prelude = OneFunction,
      .one = [](uint32_t) { return std::string { R"((alias core export $i "f" (core func)))" }; },
      .slack = 4 },
    { .name = "core instances",
      .prelude = OneFunction,
      .one = [](uint32_t) { return std::string { "(core instance (instantiate $m))" }; },
      .slack = 4 },
    { .name = "core instances of inline exports",
      .prelude = OneFunction,
      .one =
          [](uint32_t) {
              return std::string { R"((core instance (export "a" (func $f)) (export "b" (func $f))))" };
          },
      .slack = 4 },
    { .name = "instances of inline exports",
      .prelude = OneFunction,
      .one =
          [](uint32_t) {
              return std::string { R"((instance (export "a" (func $g)) (export "b" (func $g))))" };
          },
      .slack = 4 },
    { .name = "exports",
      .prelude = OneFunction,
      .one = [](uint32_t index) { return std::format(R"((export "e{}" (func $g)))", index); },
      .slack = 4 },
    { .name = "lifted functions",
      .prelude = OneFunction,
      .one = [](uint32_t) { return std::string { "(func (canon lift (core func $f) (memory $mem)))" }; },
      .slack = 4 },
    { .name = "lowered functions",
      .prelude = OneFunction,
      .one = [](uint32_t) { return std::string { "(core func (canon lower (func $g) (memory $mem)))" }; },
      .slack = 4 },
    { .name = "resource built-ins",
      .prelude = OneFunction,
      .one = [](uint32_t) { return std::string { "(core func (canon resource.drop $own))" }; },
      .slack = 8 },
    { .name = "task.return",
      .prelude = OneFunction,
      .one =
          [](uint32_t) {
              return std::string { "(core func (canon task.return (result string) (memory $mem)))" };
          },
      .slack = 8 },
    { .name = "context.get",
      .prelude = OneFunction,
      .one = [](uint32_t) { return std::string { "(core func (canon context.get i32 0))" }; },
      .slack = 8 },
    { .name = "stream.read",
      .prelude = OneFunction,
      .one =
          [](uint32_t) { return std::string { "(core func (canon stream.read $s async (memory $mem)))" }; },
      .slack = 8 },
    { .name = "waitable-set.wait",
      .prelude = OneFunction,
      .one = [](uint32_t) { return std::string { "(core func (canon waitable-set.wait (memory $mem)))" }; },
      .slack = 8 },
    { .name = "resource types",
      .prelude = "",
      .one = [](uint32_t) { return std::string { "(type (resource (rep i32)))" }; },
      .slack = 8 },
});

} // namespace

TEST_CASE("ComponentMemory.instanceBytesCoverWhatIsHeld")
{
    // What Limit::InstanceBytes counts for a component instance is no less than what instantiating it
    // allocates, for a component of many of each definition, and little enough more that the limit means
    // something. Of any engine: what the component layer keeps does not depend on it.
    constexpr auto Count = uint32_t { 500 };
    constexpr auto Instances = 6;
    // A store's lists of records grow by blocks, of which the last is part empty.
    auto const slackBytes = isoline::component::runtime::ComponentStore::listSlackBytesBound();
    // An instance of nothing counts for the same on every platform: what the records of one take with the
    // largest standard library. It is held to a figure of its own, as what it allocates says nothing: with
    // libc++ it finds its place in a block that the first instance made. So maxInstanceBytes of serve, 64
    // MiB, still allows 8,000 of them.
    constexpr auto MostOfNothing = uint64_t { 8192 };
    auto const ofNothing = [] {
        auto harness = Harness { isoline::component::runtime::testing::componentOfText("(component)") };
        auto const counted = [&] {
            return harness.store->coreStore().used(isoline::api::Limit::InstanceBytes);
        };
        REQUIRE(harness.instantiate().has_value());
        auto const first = counted();
        REQUIRE(harness.instantiate().has_value());
        return counted() - first;
    }();
    CHECK(ofNothing > 0);
    CHECK(ofNothing <= MostOfNothing);
    for (auto const& shape: RecordShapes)
    {
        CAPTURE(shape.name);
        auto text = std::string { "(component " }.append(shape.prelude);
        for (auto const index: std::views::iota(uint32_t { 0 }, Count))
            text.append("\n").append(shape.one(index));
        text += ")";
        auto harness = Harness { isoline::component::runtime::testing::componentOfText(text) };
        auto const counted = [&] {
            return harness.store->coreStore().used(isoline::api::Limit::InstanceBytes);
        };
        // The first makes what the store holds once.
        REQUIRE(harness.instantiate().has_value());
        auto const before = counted();
        auto const scope = AllocationScope {};
        for ([[maybe_unused]] auto const round: std::views::iota(0, Instances))
            REQUIRE(harness.instantiate().has_value());
        auto const added = counted() - before;
        auto const held = scope.retainedBytes();
        auto const peak = scope.peakBytes();
        CAPTURE(added, held, peak);
        CHECK(added + slackBytes >= held);
        // What an instance of nothing counts for is held to its own figure above.
        REQUIRE(added >= Instances * ofNothing);
        CHECK(added - (Instances * ofNothing) <= held * shape.slack);
        // Nothing much beyond the count is held on the way either.
        CHECK(added + (std::size_t { 64 } << 10) >= peak);
    }
}

TEST_CASE("ComponentMemory.instanceBytesCoverAHostsImports")
{
    // The records of what a host supplies: an instance of many functions and resource types.
    constexpr auto Count = uint32_t { 200 };
    constexpr auto Instances = 6;
    using isoline::component::runtime::HostInstanceImport;
    using isoline::component::runtime::HostResourceIdentity;
    using isoline::component::runtime::HostResourceImport;
    using isoline::component::runtime::ResolvedImports;
    auto text = std::string { "(component (import \"i\" (instance" };
    for (auto const index: std::views::iota(uint32_t { 0 }, Count))
        text += std::format("\n(export \"f{}\" (func)) (export \"r{}\" (type (sub resource)))", index, index);
    text += ")))";
    auto harness = Harness { isoline::component::runtime::testing::componentOfText(text) };
    auto const nothing =
        isoline::component::runtime::testing::hostFunction([](isoline::component::runtime::ComponentStore&,
                                                              isoline::component::canonical::Values const&,
                                                              isoline::component::canonical::ValueBuilder&) {
            return std::expected<void, isoline::api::HostFailure> {};
        });
    // New resource types each time, which the store keeps beside the earlier ones; what the host itself
    // allocates for them is made before it is measured.
    auto rounds = std::vector<ResolvedImports> {};
    for ([[maybe_unused]] auto const round: std::views::iota(0, Instances + 1))
    {
        auto& imports = rounds.emplace_back();
        auto instance = HostInstanceImport {};
        for (auto const index: std::views::iota(uint32_t { 0 }, Count))
        {
            instance.exports.emplace_back(std::format("f{}", index),
                                          static_cast<uint32_t>(imports.values.size()));
            imports.values.emplace_back(nothing);
            instance.exports.emplace_back(std::format("r{}", index),
                                          static_cast<uint32_t>(imports.values.size()));
            imports.values.emplace_back(HostResourceImport {
                .identity =
                    std::make_shared<HostResourceIdentity const>(HostResourceIdentity { .name = "r" }) });
        }
        imports.imports = { static_cast<uint32_t>(imports.values.size()) };
        imports.values.emplace_back(std::move(instance));
    }
    auto const counted = [&] {
        return harness.store->coreStore().used(isoline::api::Limit::InstanceBytes);
    };
    REQUIRE(harness.instantiate(rounds.front()).has_value());
    auto const before = counted();
    auto const scope = AllocationScope {};
    for (auto const& imports: rounds | std::views::drop(1))
        REQUIRE(harness.instantiate(imports).has_value());
    auto const added = counted() - before;
    auto const held = scope.retainedBytes();
    CAPTURE(added, held, scope.peakBytes());
    CHECK(added >= held);
    CHECK(added <= 4 * held);
}

TEST_CASE("ComponentMemory.exponentialInstantiation")
{
    // 40 levels, each instantiating the next twice: 2^39 instances if instantiated whole. The step cap
    // the test sets refuses it, locking the store down, and the host holds at a cap of 2s steps at most 2.2
    // times what it holds at s: what instantiation holds follows the steps it ran, not the instances the
    // component describes.
    auto const bytes = doublingComponent(40).build();
    auto const refusedAt = [&](uint32_t steps) {
        auto limits = ComponentLimits {};
        limits.maxInstantiationSteps = steps;
        limits.maxComponentInstances = 1'000'000; // so the step cap is the one that refuses
        auto harness = Harness { bytes, HarnessOptions { .limits = limits } };
        auto const scope = AllocationScope {};
        auto outcome = harness.instantiate();
        auto const peak = scope.peakBytes();
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().kind == InstantiationFailureKind::LimitExceeded);
        CHECK(std::get<ComponentLimit>(outcome.error().detail) == ComponentLimit::InstantiationSteps);
        CHECK(harness.store->state() == StoreState::LockedDown);
        return peak;
    };
    auto const single = refusedAt(50'000);
    auto const twice = refusedAt(100'000);
    INFO(std::format("peak {} bytes at s, {} at 2s", single, twice));
    CHECK(linear(single, twice));
}

TEST_CASE("ComponentMemory.lyingLengths")
{
    // A guest's results claim more than they hold: lengths past its memory trap OutOfBounds, and lengths
    // within it past the budget the test sets trap LiveValueBytes. Either way the call is refused before
    // the host holds the claim: what it holds stays within the budget's 64 KiB and a call's fixed bytes.
    constexpr auto Pages = uint32_t { 64 }; // 4 MiB
    constexpr auto ValueBudget = uint64_t { 64 } << 10;
    constexpr auto FixedCallBytes = std::size_t { 256 } << 10;
    struct Row
    {
        std::string_view result;
        uint32_t claimed = 0;
        TrapCode trap = TrapCode::Core;
    };
    auto const row = GENERATE(values({
        Row { .result = "list", .claimed = 0xFFFF'FFFF, .trap = TrapCode::OutOfBounds },
        Row { .result = "text", .claimed = 0x7FFF'FFFF, .trap = TrapCode::OutOfBounds },
        Row { .result = "list", .claimed = (Pages * PageBytes) - 16, .trap = TrapCode::LiveValueBytes },
        Row { .result = "text", .claimed = (Pages * PageBytes) - 16, .trap = TrapCode::LiveValueBytes },
    }));
    CAPTURE(row.result, row.claimed);
    auto limits = ComponentLimits {};
    limits.maxLiveValueBytes = ValueBudget;
    auto harness = Harness { lyingComponent(Pages), HarnessOptions { .limits = limits } };
    auto const root = harness.instance();
    auto const scope = AllocationScope {};
    auto outcome =
        call(*harness.store, root, row.result, [&](ValueBuilder& args) { args.scalar(row.claimed); });
    auto const peak = scope.peakBytes();
    CHECK(trapCodeOf(outcome) == row.trap);
    CHECK(peak <= ValueBudget + FixedCallBytes);
    CHECK(harness.store->liveBytes()->live() == 0);
}

TEST_CASE("ComponentMemory.recursiveSelfCalls", "[.][heavy]")
{
    // The plan's full size (Calls.recursiveSelfCallIsBounded runs it at 8 MiB): 100 hops, each passing a
    // list of 200 MiB, under a live-bytes budget of one and a half copies of it. Each hop's arguments are
    // destroyed once lowered, so it fits; and the host holds at 200 MiB at most 2.2 times what it holds at
    // 100 MiB. Hidden: an optimized build runs it (isoline_component_memory_test_heavy), as the sanitizer
    // builds would take far past a timeout copying 40 GB.
    constexpr auto Hops = uint32_t { 100 };
    auto const cost = measureHop(isoline::api::ExecutionEngine::Reference);
    auto const peakFor = [&](uint32_t length) {
        auto recursion = RecursionHarness { RecursionOptions { .maxLiveValueBytes = length + (length / 2),
                                                               .memoryPages = (length / PageBytes) + 2 } };
        auto outcome = isoline::component::runtime::testing::CallOutcome { .result = {} };
        auto const scope = AllocationScope {};
        runOnStack(stackFor(Hops, cost), [&] { outcome = recursion.call(Hops, length); });
        auto const peak = scope.peakBytes();
        CHECK(u32Result(outcome) == length);
        CHECK(recursion.harness.store->state() == StoreState::Live);
        outcome.values.reset();
        CHECK(recursion.harness.store->liveBytes()->live() == 0);
        return peak;
    };
    auto const single = peakFor(uint32_t { 100 } << 20);
    auto const twice = peakFor(uint32_t { 200 } << 20);
    INFO(std::format("peak {} bytes at 100 MiB, {} at 200 MiB", single, twice));
    CHECK(linear(single, twice));
}

TEST_CASE("ComponentMemory.typedUtf16LiftHoldsItsCharge")
{
    // A 100 MiB string in UTF-16 lifted typed (the direct route): the lift charges the store's live-value
    // budget for its source and for its UTF-8 at the most that can take, before either is allocated, then
    // converts into one buffer reserved once, so what the host holds at its peak stays within that charge;
    // a budget of exactly it holds the lift.
    constexpr auto CodeUnits = uint32_t { 50 } << 20;
    constexpr auto SourceBytes = uint64_t { CodeUnits } * 2;
    constexpr auto Utf8Bytes = uint64_t { CodeUnits } * 3;
    constexpr auto ValueSlack = uint64_t { 64 } << 10; // the value's node and root
    constexpr auto FixedCallBytes = std::size_t { 256 } << 10;
    auto harness = isoline::component::api::testing::ApiHarness {};
    auto const component = harness.load(isoline::component::runtime::testing::longUtf16Getter(CodeUnits));
    auto limits = ComponentLimits {};
    limits.maxLiveValueBytes = SourceBytes + Utf8Bytes + ValueSlack;
    auto store = harness.store(limits);
    auto instance = isoline::component::api::testing::instanceOf(
        store.instantiate(component, isoline::component::api::Linker { ComponentConfig {} }));
    auto get = isoline::component::api::typed::TypedFunction<std::string()>::bind(instance, "get");
    REQUIRE(get.has_value());
    auto peak = std::size_t { 0 };
    {
        auto const scope = AllocationScope {};
        auto const text = (*get)();
        peak = scope.peakBytes();
        REQUIRE(text.has_value());
        CHECK(text->size() == Utf8Bytes);
    }
    INFO(std::format("host peak {} bytes for a charge of at most {}", peak, limits.maxLiveValueBytes));
    CHECK(peak <= limits.maxLiveValueBytes + FixedCallBytes);
}

TEST_CASE("ComponentMemory.handleCap")
{
    // A guest makes handles up to the store's cap, the default 1'000'000: the store holds them, and at 2n
    // at most 2.2 times what n holds; one more traps Handles, before a slot is added, and locks the store
    // down.
    auto const cap = ComponentLimits {}.maxHandles;
    auto half = HandleHarness {};
    auto const halfScope = AllocationScope {};
    auto const halfFilled = u32Result(half.fill(cap / 2));
    auto const single = halfScope.retainedBytes();
    CHECK(halfFilled == cap / 2);

    auto full = HandleHarness {};
    auto const fullScope = AllocationScope {};
    auto const fullFilled = u32Result(full.fill(cap));
    auto const twice = fullScope.retainedBytes();
    CHECK(fullFilled == cap);
    INFO(std::format("{} bytes held at n, {} at 2n", single, twice));
    CHECK(linear(single, twice));

    auto const pastScope = AllocationScope {};
    auto const past = full.fill(1);
    auto const retained = pastScope.retainedBytes();
    CHECK(trapCodeOf(past) == TrapCode::Handles);
    CHECK(full.harness.store->state() == StoreState::LockedDown);
    CHECK(retained < twice / 100);
}

TEST_CASE("ComponentMemory.reverseDrops")
{
    // n resources made and dropped from the last down: what it held at 2n is at most 2.2 times what n
    // held, and the slots freed are kept for reuse, so making n again takes them, from the bottom up, and
    // holds a tenth of what the first n did.
    constexpr auto Count = uint32_t { 100'000 };
    auto const madeAndDropped = [](uint32_t count) {
        auto harness = HandleHarness {};
        auto const scope = AllocationScope {};
        auto const last = u32Result(harness.fill(count));
        auto const dropped = harness.dropDown(last, count).result.has_value();
        auto const peak = scope.peakBytes();
        auto const held = scope.retainedBytes();
        CHECK(dropped);
        auto const again = AllocationScope {};
        auto const refilled = u32Result(harness.fill(count));
        auto const reheld = again.retainedBytes();
        CHECK(refilled == last);
        CHECK(reheld * 10 < held);
        CHECK(harness.harness.store->state() == StoreState::Live);
        return peak;
    };
    auto const single = madeAndDropped(Count / 2);
    auto const twice = madeAndDropped(Count);
    INFO(std::format("peak {} bytes at n, {} at 2n", single, twice));
    CHECK(linear(single, twice));
}

namespace
{

/// A stream<u8> producer that is never asked.
class IdleProducer final: public isoline::component::api::IStreamProducer<uint8_t>
{
  public:
    [[nodiscard]] std::expected<isoline::component::api::Progress, isoline::api::HostFailure> produce(
        isoline::component::api::HostComponentContext&,
        isoline::component::api::Destination<uint8_t>&,
        isoline::component::api::Finish,
        isoline::component::api::Waker const&) noexcept override
    {
        return isoline::component::api::Progress::Pending;
    }
};

} // namespace

TEST_CASE("HostStreams.createOutOfHeapMakesNothing", "[host-memory]")
{
    // HostStream::create refused at each allocation in turn, under a budget growing a byte at a time: each
    // refusal leaves the store's ends as they were, until one budget lets it through.
    using Stream = isoline::component::api::HostStream<uint8_t>;
    auto harness = isoline::component::api::testing::ApiHarness {};
    auto store = harness.store({});
    auto producer = std::make_shared<IdleProducer>();
    // One stream made and closed first: the end table and the completion queue have grown, as they keep.
    {
        auto warm = Stream::create(store, producer);
        REQUIRE(warm.has_value());
        REQUIRE(warm->close().has_value());
    }
    auto const& ends = store.runtime().ends();
    auto const live = ends.live();
    auto refusals = 0U;
    auto made = false;
    for (auto const budget: std::views::iota(std::size_t { 0 }, std::size_t { 16384 }))
    {
        try
        {
            auto stream = [&] {
                auto const limit = AllocationLimit { budget };
                return Stream::create(store, producer);
            }();
            REQUIRE(stream.has_value());
            made = true;
            break;
        }
        catch (std::bad_alloc const&)
        {
            ++refusals;
            REQUIRE(ends.live() == live);
            REQUIRE(ends.hostHeld() == 0);
        }
    }
    CHECK(made);
    CHECK(refusals > 0U);
}

namespace
{
/// A body that keeps its text while a job for a pool waits for a thread; a stop does not end it.
struct MeasureOnPool
{
    core::async::IExecutor* pool; ///< Where the job runs.

    [[nodiscard]] core::async::Task<uint32_t> operator()(std::string text) const
    {
        co_return co_await core::async::offload(
            pool, pool, [text = std::move(text)] { return static_cast<uint32_t>(text.size()); });
    }
};
} // namespace

// A host call that is cancelled may run on, as a path operation does that waits for a thread, and its Task
// keeps the arguments. They count against the store's live values meanwhile: starting and cancelling calls
// ends at the budget.
TEST_CASE("ComponentMemory.cancelledCallsHoldTheirArguments")
{
    constexpr auto TextBytes = std::size_t { 64 } << 10U;
    constexpr auto Budget = uint64_t { 1 } << 20U;
    constexpr auto Margin = std::size_t { 512 } << 10U;
    constexpr auto Guest = std::string_view { R"((component
      (import "host" (func $host async (param "x" string) (result u32)))
      (export "host" (func $host))))" };
    namespace componentApi = isoline::component::api;
    isoline::fiber::testing::requireFiberBackends();
    auto pool = core::async::testing::ManualExecutor {};
    auto harness = componentApi::testing::ApiHarness {};
    auto const component = harness.load(
        isoline::component::runtime::testing::componentOfText(Guest),
        componentApi::ComponentConfig { .features = isoline::component::runtime::testing::asyncOptions(
                                                        isoline::api::ExecutionEngine::Reference)
                                                        .features });
    auto linker = componentApi::Linker { componentApi::ComponentConfig {} };
    constexpr auto Names = std::to_array<std::string_view>({ "x" });
    auto const spec = componentApi::typed::asyncFunctionType<uint32_t(std::string)>(linker, {}, Names);
    REQUIRE(spec.has_value());
    REQUIRE(linker
                .defineAsyncFunction("host",
                                     *spec,
                                     componentApi::typed::makeTaskHostFunction<uint32_t(std::string)>(
                                         MeasureOnPool { .pool = &pool }))
                .has_value());
    auto store = harness.store(ComponentLimits { .maxLiveValueBytes = Budget });
    auto instance = store.instantiate(component, linker);
    REQUIRE(instance.has_value());
    auto const function = componentApi::testing::lookup(*instance, "host");
    REQUIRE(function.has_value());

    auto const scope = AllocationScope {};
    auto started = std::size_t { 0 };
    for ([[maybe_unused]] auto const round: std::views::iota(0, 200))
    {
        auto builder = instance->argumentsFor(*function);
        REQUIRE(builder.has_value());
        builder->string(std::string(TextBytes, 'x'));
        auto const arguments = builder->finish();
        if (!arguments)
            break;
        auto pending = store.callAsync(*function, *arguments);
        if (!pending)
            break;
        ++started;
        std::ignore = pending->cancel();
    }
    INFO(std::format("{} calls, {} bytes held", started, scope.peakBytes()));
    CHECK(started > 1);
    CHECK(started < Budget / TextBytes);
    CHECK(scope.peakBytes() <= Budget + Margin);
    CHECK(pool.drain() > 0);
}
