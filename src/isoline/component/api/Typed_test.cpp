// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/binary/testing/ComponentFixtures.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/Strings.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/testing/ResourceDoubles.hpp>
#include <isoline/component/runtime/testing/StackThread.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/testing/ReportedContractChecks.hpp>

using isoline::component::ComponentLimits;
using isoline::component::api::ComponentCallError;
using isoline::component::api::ComponentCallFailure;
using isoline::component::api::ComponentConfig;
using isoline::component::api::ComponentInstance;
using isoline::component::api::ComponentStore;
using isoline::component::api::FunctionTypeSpec;
using isoline::component::api::HostComponentContext;
using isoline::component::api::HostResourceType;
using isoline::component::api::Linker;
using isoline::component::api::LinkerErrorCode;
using isoline::component::api::PendingState;
using isoline::component::api::RunOutcome;
using isoline::component::api::testing::ApiHarness;
using isoline::component::api::testing::instanceOf;
using isoline::component::api::testing::require;
using isoline::component::api::typed::asyncFunctionType;
using isoline::component::api::typed::Borrow;
using isoline::component::api::typed::canMakeTypedHostFunction;
using isoline::component::api::typed::Case;
using isoline::component::api::typed::functionType;
using isoline::component::api::typed::hostBorrow;
using isoline::component::api::typed::hostOwn;
using isoline::component::api::typed::HostResourceTable;
using isoline::component::api::typed::makeTypedAsyncHostFunction;
using isoline::component::api::typed::makeTypedHostFunction;
using isoline::component::api::typed::Own;
using isoline::component::api::typed::ResourceTypes;
using isoline::component::api::typed::StructuralMatch;
using isoline::component::api::typed::TypeContext;
using isoline::component::api::typed::TypedCompletion;
using isoline::component::api::typed::TypedFunction;
using isoline::component::api::typed::TypeOf;
using isoline::component::api::typed::Unit;
using isoline::component::binary::Asyncness;
using isoline::component::binary::BorrowType;
using isoline::component::binary::CanonBuiltin;
using isoline::component::binary::CanonDefinition;
using isoline::component::binary::CanonOption;
using isoline::component::binary::CoreInlineExport;
using isoline::component::binary::CoreSort;
using isoline::component::binary::DefinedValueType;
using isoline::component::binary::EnumType;
using isoline::component::binary::ExternDesc;
using isoline::component::binary::FixedListType;
using isoline::component::binary::FlagsType;
using isoline::component::binary::FunctionTypeDefinition;
using isoline::component::binary::LabeledType;
using isoline::component::binary::ListType;
using isoline::component::binary::MapType;
using isoline::component::binary::OptionType;
using isoline::component::binary::OwnType;
using isoline::component::binary::PrimitiveValueType;
using isoline::component::binary::RecordType;
using isoline::component::binary::ResourceTypeDefinition;
using isoline::component::binary::ResultType;
using isoline::component::binary::Sort;
using isoline::component::binary::TupleType;
using isoline::component::binary::TypeBound;
using isoline::component::binary::TypeDefinition;
using isoline::component::binary::TypeIndex;
using isoline::component::binary::ValueTypeRef;
using isoline::component::binary::VariantCase;
using isoline::component::binary::VariantType;
using isoline::component::binary::testing::ComponentBuilder;
using isoline::component::binary::testing::liftedIdentity;
using isoline::component::canonical::LiveBytesBudget;
using isoline::component::canonical::Ownership;
using isoline::component::canonical::StringEncoding;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::testing::coreModule;
using isoline::component::runtime::testing::embedderFailure;
using isoline::component::runtime::testing::option;
using isoline::component::types::DefinedType;
using isoline::component::types::TypeArena;
using isoline::component::types::TypeId;
using isoline::component::types::ValueKind;

namespace
{

/// A command's output: a record of two fields.
struct CommandOutput
{
    int32_t exitCode = 0;
    std::string output;

    bool operator==(CommandOutput const&) const = default;
};

/// CommandOutput with its second field labelled otherwise.
struct RenamedOutput
{
    int32_t exitCode = 0;
    std::string text;
};

/// CommandOutput with its second field of another type.
struct WideOutput
{
    int32_t exitCode = 0;
    uint32_t output = 0;
};

/// Why a command failed: an enum.
enum class CommandError : uint8_t
{
    NotFound,
    Denied,
};

/// CommandError labelled otherwise.
enum class OtherError : uint8_t
{
    NotFound,
    Refused,
};

/// A host resource type's C++ tag.
struct Pane
{
};

/// Another host resource type's C++ tag.
struct Tab
{
};

/// A guest resource type's C++ tag: no HostResourceType stands for it.
struct GuestThing
{
};

/// A status-line segment's severity.
enum class Severity : uint8_t
{
    Info,
    Warning,
    Error,
};

/// A status-line segment's style: a flags type.
struct Style
{
    uint32_t bits = 0;

    bool operator==(Style const&) const = default;
};

/// Style labelled otherwise.
struct OtherStyle
{
    uint32_t bits = 0;
};

/// A status-line segment: a record of every row's type.
struct Segment
{
    std::string text;
    Severity severity = Severity::Info;
    Style style {};
    std::optional<uint32_t> width;
    std::vector<std::string> tags;
    float ratio = 0;
    double weight = 0;
    char32_t glyph = 0;
    bool visible = false;
    int8_t tiny = 0;
    int16_t small = 0;
    int64_t stamp = 0;
    uint8_t byte = 0;
    uint16_t word = 0;
    uint64_t large = 0;
    std::expected<Unit, std::string> state;
    std::map<std::string, int32_t> counters;
    std::tuple<uint32_t, int32_t> position;

    bool operator==(Segment const&) const = default;
};

/// A flags type of nine labels, whose bits take two bytes in memory.
struct NineFlags
{
    uint32_t bits = 0;
};

/// A flags type of seventeen labels, whose bits take four bytes in memory.
struct SeventeenFlags
{
    uint32_t bits = 0;
};

/// A variant whose cases put an f32, an i32 and an i64 in one slot, which joins them as an i64.
using JoinedNumbers = std::variant<Case<"single", float>, Case<"word", uint32_t>, Case<"long", uint64_t>>;

/// A variant whose first case fills one of its two joined slots, an f32 in an i64: lowering it converts that
/// slot and pads the other.
using PaddedJoin = std::variant<Case<"single", float>, Case<"pair", std::tuple<uint64_t, uint64_t>>>;

/// A variant whose cases put an f64 and an f32 in one slot.
using JoinedFloats = std::variant<Case<"double", double>, Case<"single", float>, Case<"none", Unit>>;

/// A status-line event: a variant of a record, no payload and a tuple.
using Event = std::
    variant<Case<"segment", Segment>, Case<"clear", Unit>, Case<"progress", std::tuple<uint32_t, uint32_t>>>;

/// Event with its second case labelled otherwise.
using OtherEvent = std::
    variant<Case<"segment", Segment>, Case<"reset", Unit>, Case<"progress", std::tuple<uint32_t, uint32_t>>>;

/// Event with its third case of another payload.
using NarrowEvent = std::variant<Case<"segment", Segment>, Case<"clear", Unit>, Case<"progress", uint32_t>>;

} // namespace

namespace isoline::component::api::typed
{

template <>
struct Record<CommandOutput>
{
    static constexpr auto Fields =
        std::tuple { field("exit-code", &CommandOutput::exitCode), field("output", &CommandOutput::output) };
};

template <>
struct Record<RenamedOutput>
{
    static constexpr auto Fields =
        std::tuple { field("exit-code", &RenamedOutput::exitCode), field("text", &RenamedOutput::text) };
};

template <>
struct Record<WideOutput>
{
    static constexpr auto Fields =
        std::tuple { field("exit-code", &WideOutput::exitCode), field("output", &WideOutput::output) };
};

template <>
struct Enum<CommandError>
{
    static constexpr auto Labels = std::to_array<std::string_view>({ "not-found", "denied" });
};

template <>
struct Enum<OtherError>
{
    static constexpr auto Labels = std::to_array<std::string_view>({ "not-found", "refused" });
};

template <>
struct Enum<Severity>
{
    static constexpr auto Labels = std::to_array<std::string_view>({ "info", "warning", "error" });
};

template <>
struct Flags<Style>
{
    static constexpr auto Labels = std::to_array<std::string_view>({ "bold", "italic", "underline" });
};

template <>
struct Flags<OtherStyle>
{
    static constexpr auto Labels = std::to_array<std::string_view>({ "bold", "italic", "blink" });
};

template <>
struct Record<Segment>
{
    static constexpr auto Fields = std::tuple {
        field("text", &Segment::text),         field("severity", &Segment::severity),
        field("style", &Segment::style),       field("width", &Segment::width),
        field("tags", &Segment::tags),         field("ratio", &Segment::ratio),
        field("weight", &Segment::weight),     field("glyph", &Segment::glyph),
        field("visible", &Segment::visible),   field("tiny", &Segment::tiny),
        field("small", &Segment::small),       field("stamp", &Segment::stamp),
        field("byte", &Segment::byte),         field("word", &Segment::word),
        field("large", &Segment::large),       field("state", &Segment::state),
        field("counters", &Segment::counters), field("position", &Segment::position),
    };
};

template <>
struct Flags<NineFlags>
{
    static constexpr auto Labels =
        std::to_array<std::string_view>({ "a", "b", "c", "d", "e", "f", "g", "h", "i" });
};

template <>
struct Flags<SeventeenFlags>
{
    static constexpr auto Labels = std::to_array<std::string_view>(
        { "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q" });
};

} // namespace isoline::component::api::typed

namespace
{

/// The value of an expected that must have one (REQUIREd).
template <typename T, typename E>
[[nodiscard]] T valueOf(std::expected<T, E> outcome)
{
    if constexpr (requires { outcome.error().message(); })
        if (!outcome)
            FAIL(outcome.error().message());
    REQUIRE(outcome.has_value());
    return std::move(*outcome);
}

/// The failure of an expected that must have failed (REQUIREd).
template <typename T>
[[nodiscard]] ComponentCallFailure failureOf(std::expected<T, ComponentCallError> const& outcome)
{
    REQUIRE_FALSE(outcome.has_value());
    return outcome.error().failure;
}

/// The types of a linker's arena, encoded into a component: anonymous types as type definitions, and
/// records, variants, enums and flags imported under fresh names, as an import's or export's type must
/// name them.
class GuestTypes
{
  public:
    GuestTypes(ComponentBuilder& builder, TypeArena const& arena): _builder { &builder }, _arena { &arena } {}

    /// The guest type of @p id.
    [[nodiscard]] ValueTypeRef of(TypeId id)
    {
        if (auto const found = _defined.find(id.value); found != _defined.end())
            return found->second;
        auto ref = define((*_arena)[id]);
        _defined.emplace(id.value, ref);
        return ref;
    }

    /// The guest function type of @p spec.
    [[nodiscard]] uint32_t function(FunctionTypeSpec const& spec)
    {
        auto params = std::vector<LabeledType> {};
        for (auto const& [label, id]: spec.params)
            params.push_back(LabeledType { .label = label, .type = of(id) });
        auto result = std::optional<ValueTypeRef> {};
        if (spec.result)
            result = of(*spec.result);
        return _builder->type(TypeDefinition { .type = FunctionTypeDefinition { .asyncness = Asyncness::Sync,
                                                                                .params = std::move(params),
                                                                                .result = result } });
    }

    /// Encodes the linker resource of @p handle (an own or borrow type) as the guest's @p resource.
    void bindResource(TypeId handle, uint32_t resource)
    {
        _resources.emplace((*_arena)[handle].resource->value, resource);
    }

  private:
    [[nodiscard]] std::optional<ValueTypeRef> optionalOf(std::optional<TypeId> id)
    {
        if (!id)
            return std::nullopt;
        return of(*id);
    }

    [[nodiscard]] ValueTypeRef anonymous(DefinedValueType type)
    {
        return TypeIndex { .index = _builder->type(TypeDefinition { .type = std::move(type) }) };
    }

    [[nodiscard]] ValueTypeRef named(DefinedValueType type)
    {
        auto const defined = _builder->type(TypeDefinition { .type = std::move(type) });
        auto const imported = _builder->import(std::format("t{}", _named++),
                                               ExternDesc { .sort = Sort::Type, .index = defined });
        return TypeIndex { .index = imported };
    }

    [[nodiscard]] std::vector<std::string> labelsOf(DefinedType const& type) const
    {
        auto labels = std::vector<std::string> {};
        for (auto const& label: type.labels)
            labels.push_back(label.str());
        return labels;
    }

    [[nodiscard]] ValueTypeRef define(DefinedType const& type)
    {
        if (type.kind <= ValueKind::String)
            return static_cast<PrimitiveValueType>(type.kind);
        if (type.kind == ValueKind::List)
            return anonymous(ListType { .element = of(*type.children[0]) });
        if (type.kind == ValueKind::FixedList)
            return anonymous(FixedListType { .element = of(*type.children[0]), .length = type.length });
        if (type.kind == ValueKind::Option)
            return anonymous(OptionType { .type = of(*type.children[0]) });
        if (type.kind == ValueKind::Result)
            return anonymous(
                ResultType { .ok = optionalOf(type.children[0]), .error = optionalOf(type.children[1]) });
        if (type.kind == ValueKind::Map)
            return anonymous(MapType { .key = of(*type.children[0]), .value = of(*type.children[1]) });
        if (type.kind == ValueKind::Tuple)
        {
            auto elements = std::vector<ValueTypeRef> {};
            for (auto const& child: type.children)
                elements.push_back(of(*child));
            return anonymous(TupleType { .elements = std::move(elements) });
        }
        if (type.kind == ValueKind::Own)
            return anonymous(OwnType { .resource = _resources.at(type.resource->value) });
        if (type.kind == ValueKind::Borrow)
            return anonymous(BorrowType { .resource = _resources.at(type.resource->value) });
        if (type.kind == ValueKind::Enum)
            return named(EnumType { .labels = labelsOf(type) });
        if (type.kind == ValueKind::Flags)
            return named(FlagsType { .labels = labelsOf(type) });
        auto const labels = labelsOf(type);
        if (type.kind == ValueKind::Record)
        {
            auto fields = std::vector<LabeledType> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, labels.size()))
                fields.push_back(LabeledType { .label = labels[index], .type = of(*type.children[index]) });
            return named(RecordType { .fields = std::move(fields) });
        }
        REQUIRE(type.kind == ValueKind::Variant);
        auto cases = std::vector<VariantCase> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, labels.size()))
            cases.push_back(VariantCase { .label = labels[index], .type = optionalOf(type.children[index]) });
        return named(VariantType { .cases = std::move(cases) });
    }

    ComponentBuilder* _builder;
    TypeArena const* _arena;
    std::map<uint32_t, ValueTypeRef> _defined {};
    std::map<uint32_t, uint32_t> _resources {};
    uint32_t _named = 0;
};

/// A core module with a memory and a bump `realloc` from 8192 up.
constexpr auto MemoryModule = R"((module
  (memory (export "mem") 1)
  (global $next (mut i32) (i32.const 8192))
  (func (export "realloc") (param i32 i32 i32 i32) (result i32)
    (local $at i32)
    (local.set $at (i32.and (i32.add (global.get $next) (i32.sub (local.get 2) (i32.const 1)))
                            (i32.sub (i32.const 0) (local.get 2))))
    (global.set $next (i32.add (local.get $at) (local.get 3)))
    (local.get $at)))
)";

/// The memory and realloc options of the memory module's instance.
[[nodiscard]] std::vector<CanonOption> memoryOptions(ComponentBuilder& builder)
{
    auto const memory = builder.coreInstantiate(builder.coreModule(coreModule(MemoryModule)), {});
    return {
        option(isoline::component::binary::CanonOptionKind::Memory,
               builder.aliasCoreExport(memory, "mem", CoreSort::Memory)),
        option(isoline::component::binary::CanonOptionKind::Realloc,
               builder.aliasCoreExport(memory, "realloc", CoreSort::Func)),
    };
}

/// Each function of @p functions imported under its name and exported as `<name>-relay`, the lift of
/// its lowering: a call of the export lowers its arguments into the guest and lifts them back to the
/// host function, whose results take the way back. Every function flattens to at most 16 parameters and
/// one result, so lift and lowering share their core type.
std::map<std::string, uint32_t> relays(ComponentBuilder& builder,
                                       GuestTypes& guest,
                                       std::vector<std::pair<std::string, FunctionTypeSpec>> const& functions)
{
    auto const options = memoryOptions(builder);
    auto imports = std::map<std::string, uint32_t> {};
    for (auto const& [name, spec]: functions)
    {
        auto const type = guest.function(spec);
        auto const imported = builder.import(name, ExternDesc { .sort = Sort::Func, .index = type });
        imports.emplace(name, imported);
        std::ignore =
            builder.exportItem(name + "-relay",
                               Sort::Func,
                               builder.canonLift(builder.canonLower(imported, options), options, type));
    }
    return imports;
}

/// A host function of a signature, defined in @p linker under @p name.
template <typename Signature, typename F, typename... Resources>
[[nodiscard]] std::pair<std::string, FunctionTypeSpec> defineTyped(
    Linker& linker, std::string name, F body, ResourceTypes<Resources...> const& resources = {})
{
    auto spec = valueOf(functionType<Signature>(linker, resources));
    require(linker.defineFunction(name, spec, makeTypedHostFunction<Signature>(std::move(body))));
    return { std::move(name), std::move(spec) };
}

/// The function bound at @p path (REQUIREd to bind).
template <typename Signature>
[[nodiscard]] TypedFunction<Signature> bound(isoline::component::api::ComponentInstance& instance,
                                             std::string_view path)
{
    auto function = TypedFunction<Signature>::bind(instance, path);
    REQUIRE(function.has_value());
    return std::move(*function);
}

/// @p from's value, moved out where the caller cannot see it, so that reading @p from afterwards (to check
/// what a move leaves) is no use after a move.
template <typename T>
[[nodiscard]] T moveOut(T& from)
{
    return T { std::move(from) };
}

/// A builder of one value of each of @p roots in @p arena.
[[nodiscard]] std::unique_ptr<ValueBuilder> builderOf(TypeArena const& arena,
                                                      std::vector<TypeId> const& roots)
{
    return std::make_unique<ValueBuilder>(arena, roots, std::make_shared<LiveBytesBudget>(1U << 20));
}

/// The type of @p T in @p linker's arena (REQUIREd).
template <typename T>
[[nodiscard]] TypeId typeIn(Linker& linker)
{
    auto const resources = ResourceTypes<> {};
    auto context = TypeContext<> { linker, resources };
    return valueOf(TypeOf<T>::type(context));
}

/// One value of @p T, written by its row into @p linker's arena.
template <typename T>
[[nodiscard]] Values valuesOf(Linker& linker, T const& value)
{
    auto const builder = builderOf(linker.types(), { typeIn<T>(linker) });
    TypeOf<T>::write(*builder, value);
    return valueOf(builder->finish());
}

} // namespace

TEST_CASE("Typed.typeOfMatchesDynamic")
{
    using Signature = std::expected<CommandOutput, CommandError>(
        std::string, std::vector<std::tuple<std::string, std::string>>);
    auto linker = Linker { ComponentConfig {} };
    auto const typed = valueOf(functionType<Signature>(linker));

    auto& types = linker.types();
    auto const interned = [&](DefinedType type) {
        return valueOf(types.intern(std::move(type)));
    };
    auto const string = types.primitive(ValueKind::String);
    auto const output = interned(DefinedType { .kind = ValueKind::Record,
                                               .children = { types.primitive(ValueKind::S32), string },
                                               .labels = { "exit-code", "output" } });
    auto const error = interned(DefinedType { .kind = ValueKind::Enum, .labels = { "not-found", "denied" } });
    auto const result = interned(DefinedType { .kind = ValueKind::Result, .children = { output, error } });
    auto const pair = interned(DefinedType { .kind = ValueKind::Tuple, .children = { string, string } });
    auto const list = interned(DefinedType { .kind = ValueKind::List, .children = { pair } });
    CHECK(typed.params == std::vector<std::pair<std::string, TypeId>> { { "p0", string }, { "p1", list } });
    CHECK(typed.result == result);
    require(linker.defineFunction(
        "run", typed, makeTypedHostFunction<Signature>([](std::string const&, auto const&) noexcept {
            return std::expected<CommandOutput, CommandError> {};
        })));

    // The parameters may be labelled; a void or Unit result is none; Unit is a case without payload.
    auto const names = std::to_array<std::string_view>({ "command", "env" });
    auto const labelled = valueOf(functionType<Signature>(linker, {}, names));
    CHECK(labelled.params
          == std::vector<std::pair<std::string, TypeId>> { { "command", string }, { "env", list } });
    CHECK(valueOf(functionType<void(uint8_t)>(linker)).result == std::nullopt);
    CHECK(valueOf(functionType<Unit()>(linker)).result == std::nullopt);
    CHECK(valueOf(functionType<std::expected<Unit, std::string>()>(linker)).result
          == interned(DefinedType { .kind = ValueKind::Result, .children = { std::nullopt, string } }));
    CHECK(valueOf(functionType<std::map<std::string, std::optional<char32_t>>()>(linker)).result
          == interned(DefinedType {
              .kind = ValueKind::Map,
              .children = { string,
                            interned(DefinedType { .kind = ValueKind::Option,
                                                   .children = { types.primitive(ValueKind::Char) } }) } }));

    // Own and Borrow name the host resource types bound to their C++ types.
    auto const pane = HostResourceType { "pane", nullptr };
    auto const resources = ResourceTypes<Pane> { pane };
    auto const handles = valueOf(functionType<Own<Pane>(Borrow<Pane>)>(linker, resources));
    CHECK(handles.params.front().second == valueOf(linker.borrowType(pane)));
    CHECK(handles.result == valueOf(linker.ownType(pane)));

    // A type past the linker's caps is refused, whether a parameter's, inside a tuple, or the result's.
    auto shallow = Linker { ComponentConfig { .limits = { .maxTypeDepth = 2 } } };
    using Deep = std::vector<std::vector<uint32_t>>;
    for (auto const& refused: { functionType<void(Deep)>(shallow),
                                functionType<void(std::tuple<Deep, uint32_t>)>(shallow),
                                functionType<Deep()>(shallow) })
    {
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == LinkerErrorCode::TypeLimit);
        CHECK(refused.error().detail == "maxTypeDepth");
    }
}

TEST_CASE("Typed.hostFunctionRoundTrip")
{
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto seen = std::vector<std::string> {};
    auto notes = std::vector<uint32_t> {};
    auto const functions = std::vector {
        defineTyped<uint32_t(std::string)>(linker,
                                           "len",
                                           [&seen](std::string const& text) noexcept {
                                               seen.push_back(text);
                                               return static_cast<uint32_t>(text.size());
                                           }),
        defineTyped<uint32_t(char32_t)>(
            linker, "glyph", [](char32_t glyph) noexcept { return static_cast<uint32_t>(glyph); }),
        defineTyped<uint32_t()>(linker, "seven", []() noexcept { return uint32_t { 7 }; }),
        defineTyped<void(uint32_t)>(
            linker, "note", [&notes](uint32_t note) noexcept { notes.push_back(note); }),
        defineTyped<Unit(uint32_t)>(linker,
                                    "mark",
                                    [&notes](HostComponentContext&, uint32_t note) noexcept
                                        -> std::expected<Unit, isoline::api::HostFailure> {
                                        notes.push_back(note + 100);
                                        return Unit {};
                                    }),
        defineTyped<uint32_t(std::string)>(linker,
                                           "fail",
                                           [](HostComponentContext& context, std::string const&) noexcept
                                               -> std::expected<uint32_t, isoline::api::HostFailure> {
                                               CHECK_FALSE(context.store().isLockedDown());
                                               return std::unexpected { embedderFailure(7) };
                                           }),
    };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    relays(builder, guest, functions);
    auto const component = harness.load(builder.build());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));

    auto len = bound<uint32_t(std::string)>(instance, "len-relay");
    CHECK(valueOf(len("hello")) == 5);
    CHECK(valueOf(len(std::string { "wörld" })) == 6);
    CHECK(seen == std::vector<std::string> { "hello", "wörld" });
    auto glyph = bound<uint32_t(char32_t)>(instance, "glyph-relay");
    CHECK(valueOf(glyph(U'x')) == 120);
    // A surrogate is no char: the argument is refused before anything runs.
    auto const surrogate = glyph(char32_t { 0xD800 });
    CHECK(failureOf(surrogate) == ComponentCallFailure::ArgumentMismatch);
    CHECK_FALSE(store.isLockedDown());
    CHECK(valueOf(bound<uint32_t()>(instance, "seven-relay")()) == 7); // no parameters
    REQUIRE(bound<void(uint32_t)>(instance, "note-relay")(3U).has_value());
    CHECK(valueOf(bound<Unit(uint32_t)>(instance, "mark-relay")(4U)) == Unit {});
    CHECK(notes == std::vector<uint32_t> { 3, 104 });

    // A host body's failure ends the call and locks the store down.
    auto const failed = bound<uint32_t(std::string)>(instance, "fail-relay")("x");
    REQUIRE(failureOf(failed) == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&failed.error().detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->code == 7);
    CHECK(failureOf(len("again")) == ComponentCallFailure::LockedDown);
}

namespace
{

/// A callable that may throw.
struct ThrowingBody
{
    uint32_t operator()() const { return 1; }
};

} // namespace

TEST_CASE("Typed.throwingLambdaDoesNotCompile")
{
    auto const throwing = [] {
        return uint32_t { 1 };
    };
    auto const nothrow = []() noexcept {
        return uint32_t { 1 };
    };
    auto const withContext = [](HostComponentContext&, std::string const&) noexcept {
        return uint32_t { 1 };
    };
    auto const fallible = []() noexcept -> std::expected<uint32_t, isoline::api::HostFailure> {
        return 1U;
    };
    STATIC_REQUIRE_FALSE(canMakeTypedHostFunction<uint32_t(), decltype(throwing)>);
    STATIC_REQUIRE_FALSE(canMakeTypedHostFunction<uint32_t(), ThrowingBody>);
    STATIC_REQUIRE(canMakeTypedHostFunction<uint32_t(), decltype(nothrow)>);
    STATIC_REQUIRE(canMakeTypedHostFunction<uint32_t(std::string), decltype(withContext)>);
    STATIC_REQUIRE(canMakeTypedHostFunction<uint32_t(), decltype(fallible)>);
    // A generic body is judged by its call with the parameters.
    auto const genericThrowing = [](auto value) {
        return value;
    };
    auto const genericNothrow = [](auto value) noexcept {
        return value;
    };
    STATIC_REQUIRE_FALSE(canMakeTypedHostFunction<uint32_t(uint32_t), decltype(genericThrowing)>);
    STATIC_REQUIRE(canMakeTypedHostFunction<uint32_t(uint32_t), decltype(genericNothrow)>);
    // A body taking a value whose move may throw is still noexcept: its declaration says so.
    auto const byValue = [](std::map<std::string, std::string> entries) noexcept {
        auto const kept = std::move(entries);
        return static_cast<uint32_t>(kept.size());
    };
    STATIC_REQUIRE(canMakeTypedHostFunction<uint32_t(std::map<std::string, std::string>), decltype(byValue)>);
    // The result must be the signature's, and the parameters the body's.
    STATIC_REQUIRE_FALSE(canMakeTypedHostFunction<uint64_t(), decltype(nothrow)>);
    STATIC_REQUIRE_FALSE(canMakeTypedHostFunction<uint32_t(uint32_t), decltype(nothrow)>);
    STATIC_REQUIRE_FALSE(canMakeTypedHostFunction<uint32_t(), decltype(withContext)>);
    // An own is move-only, a borrow is copyable.
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<Own<Pane>>);
    STATIC_REQUIRE_FALSE(std::is_copy_assignable_v<Own<Pane>>);
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<Own<Pane>>);
    STATIC_REQUIRE(std::is_nothrow_move_assignable_v<Own<Pane>>);
    STATIC_REQUIRE(std::is_copy_constructible_v<Borrow<Pane>>);
}

TEST_CASE("Typed.exportBindChecksType")
{
    auto harness = ApiHarness {};
    auto const component = harness.load(liftedIdentity().build());
    auto const linker = Linker { ComponentConfig {} };
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));

    auto id = bound<uint32_t(uint32_t)>(instance, "id");
    CHECK(valueOf(id(7U)) == 7);
    CHECK_FALSE(TypedFunction<uint64_t(uint32_t)>::bind(instance, "id").has_value());
    CHECK_FALSE(TypedFunction<uint32_t(uint64_t)>::bind(instance, "id").has_value());
    CHECK_FALSE(TypedFunction<uint32_t(uint32_t, uint32_t)>::bind(instance, "id").has_value());
    CHECK_FALSE(TypedFunction<uint32_t()>::bind(instance, "id").has_value());
    CHECK_FALSE(TypedFunction<void(uint32_t)>::bind(instance, "id").has_value());
    CHECK_FALSE(TypedFunction<uint32_t(uint32_t)>::bind(instance, "missing").has_value());

    // Once the store is gone, nothing binds, and a bound function's call is refused.
    auto other = std::optional { harness.store() };
    auto orphan = instanceOf(other->instantiate(component, linker));
    auto orphaned = bound<uint32_t(uint32_t)>(orphan, "id");
    auto const function = isoline::component::api::testing::lookup(orphan, "id");
    REQUIRE(function.has_value());
    CHECK(function->types() == &component.types());
    other.reset();
    CHECK(function->types() == nullptr);
    CHECK_FALSE(TypedFunction<uint32_t(uint32_t)>::bind(orphan, "id").has_value());
    CHECK(failureOf(orphaned(1U)) == ComponentCallFailure::StoreDeleted);
}

namespace
{

/// Events of every case, a segment flattening past 16 core values among them, one of every field at its
/// edge.
[[nodiscard]] std::vector<Event> sampleEvents()
{
    return std::vector<Event> {
        Case<"segment", Segment> { Segment {
            .text = "build ✓",
            .severity = Severity::Warning,
            .style = Style { .bits = 0b101 },
            .width = 12,
            .tags = { "ci", "", "lane-a" },
            .ratio = 0.25F,
            .weight = -1.5,
            .glyph = U'é',
            .visible = true,
            .tiny = -8,
            .small = -300,
            .stamp = -(int64_t { 1 } << 40),
            .byte = 200,
            .word = 60000,
            .large = uint64_t { 1 } << 63,
            .state = Unit {},
            .counters = { { "errors", -1 }, { "warnings", 3 } },
            .position = { 4, -2 },
        } },
        Case<"segment", Segment> { Segment {
            .text = "",
            .severity = Severity::Error,
            .style = Style {},
            .width = std::nullopt,
            .tags = {},
            .ratio = 0,
            .weight = 0,
            .glyph = 0,
            .visible = false,
            .tiny = 0,
            .small = 0,
            .stamp = 0,
            .byte = 0,
            .word = 0,
            .large = 0,
            .state = std::unexpected { std::string { "offline" } },
            .counters = {},
            .position = {},
        } },
        Case<"clear", Unit> {},
        Case<"progress", std::tuple<uint32_t, uint32_t>> { { 3, 7 } },
    };
}

/// The component the event tests call: relay(e: event) -> event calls the host's echo(e: event) -> event,
/// both flattening past 16 values, so the event goes to the guest's memory and back through a parameter
/// pointer and a return pointer.
[[nodiscard]] std::vector<std::byte> relayComponent(Linker& linker, FunctionTypeSpec const& echo)
{
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const type = guest.function(echo);
    auto const imported = builder.import("echo", ExternDesc { .sort = Sort::Func, .index = type });
    auto const options = memoryOptions(builder);
    auto const lowered = builder.coreInlineExports({ CoreInlineExport {
        .name = "echo", .sort = CoreSort::Func, .index = builder.canonLower(imported, options) } });
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (import "h" "echo" (func $echo (param i32 i32)))
      (func (export "relay") (param i32) (result i32)
        (call $echo (local.get 0) (i32.const 4096))
        (i32.const 4096))))")),
                                              { { "h", lowered } });
    std::ignore = builder.exportItem(
        "relay",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "relay", CoreSort::Func), options, type));
    return builder.build();
}

/// A host echo of the Values route: it reads its argument with TypeOf's read() and writes it back with
/// write(), so that the guest's canonical lift and lower (LiftLower.cpp) carry it.
template <typename T>
class ValuesEcho final: public isoline::component::api::IHostComponentFunction
{
  public:
    [[nodiscard]] std::expected<void, isoline::api::HostFailure> call(HostComponentContext&,
                                                                      Values const& args,
                                                                      ValueBuilder& results) noexcept override
    {
        auto value = TypeOf<T>::read(args.root(0));
        if (!value)
            return std::unexpected { embedderFailure() };
        TypeOf<T>::write(results, *value);
        return {};
    }
};

} // namespace

TEST_CASE("Typed.recordEnumFlagsVariant")
{
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto echoed = 0;
    auto const echo = defineTyped<Event(Event)>(linker, "echo", [&echoed](Event event) noexcept {
        ++echoed;
        return event;
    });
    auto const component = harness.load(relayComponent(linker, echo.second));
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));

    auto relay = bound<Event(Event)>(instance, "relay");
    auto const events = sampleEvents();
    for (auto const& event: events)
        CHECK(valueOf(relay(event)) == event);
    CHECK(echoed == 4);
    // Labels and types are the binding's: another case's label, or another payload, binds nothing.
    CHECK_FALSE(TypedFunction<OtherEvent(Event)>::bind(instance, "relay").has_value());
    CHECK_FALSE(TypedFunction<Event(NarrowEvent)>::bind(instance, "relay").has_value());
}

namespace
{

/// Checks that @p T's direct footprint and flattening (TypedAbi.hpp) are the canonical layout of its type
/// (canonical::computeLayouts(), definitions.py's elem_size, alignment and flatten_type).
template <typename T>
void checkDirectShape()
{
    INFO(typeid(T).name());
    auto linker = Linker { ComponentConfig {} };
    auto const resources = ResourceTypes<> {};
    auto context = TypeContext<> { linker, resources };
    auto const type = valueOf(TypeOf<T>::type(context));
    auto const layouts = isoline::component::canonical::computeLayouts(linker.types());
    REQUIRE(layouts.has_value());
    auto const& layout = (*layouts)[type];
    CHECK(TypeOf<T>::shape().size == layout.size);
    CHECK(TypeOf<T>::shape().alignment == layout.alignment);
    auto const flattening = TypeOf<T>::flattening();
    auto const flat =
        std::vector<isoline::component::binary::CoreValueKind> { flattening.begin(), flattening.end() };
    if (layout.flatShape == isoline::component::canonical::FlatShape::Fits)
        CHECK(flat == layout.flat);
    else
    {
        // The layout keeps the first MaxFlatParams + 1 of a flattening past it.
        REQUIRE(flat.size() > layout.flat.size());
        CHECK(std::ranges::equal(std::span { flat }.first(layout.flat.size()), layout.flat));
    }
}

/// checkDirectShape() of each of @p Ts.
template <typename... Ts>
void checkDirectShapes()
{
    (checkDirectShape<Ts>(), ...);
}

} // namespace

TEST_CASE("Typed.directShapesAreTheCanonicalLayouts")
{
    // Every row's footprint and flattening, computed from its C++ type at compile time, is the layout the
    // canonical ABI computes from the component type the row interns: the direct routes lower and lift
    // what a guest's bindings store and load.
    checkDirectShapes<bool,
                      uint8_t,
                      int8_t,
                      uint16_t,
                      int16_t,
                      uint32_t,
                      int32_t,
                      uint64_t,
                      int64_t,
                      float,
                      double,
                      char32_t,
                      std::string,
                      std::vector<uint8_t>,
                      std::vector<std::string>,
                      std::vector<std::tuple<uint8_t, uint64_t>>,
                      std::optional<uint8_t>,
                      std::optional<double>,
                      std::optional<std::string>,
                      std::tuple<>,
                      std::tuple<uint8_t, uint64_t, uint16_t>,
                      std::expected<Unit, std::string>,
                      std::expected<uint8_t, double>,
                      std::expected<Unit, Unit>,
                      std::map<std::string, int32_t>,
                      std::map<uint8_t, std::tuple<uint16_t, uint64_t>>,
                      CommandOutput,
                      CommandError,
                      Severity,
                      Style,
                      NineFlags,
                      SeventeenFlags,
                      Segment,
                      Event,
                      NarrowEvent,
                      JoinedNumbers,
                      JoinedFloats,
                      PaddedJoin>();
    // The string row is no template: its shape, flattening and depth run at run time here.
    CHECK(TypeOf<std::string>::shape().size == 8);
    CHECK(TypeOf<std::string>::flattening().size() == 2);
    CHECK(TypeOf<std::string>::scratchDepth() == 1);
}

namespace
{

/// The core text of a value type's flattening.
[[nodiscard]] std::string_view coreTypeText(isoline::component::binary::CoreValueKind kind)
{
    using isoline::component::binary::CoreValueKind;
    constexpr auto Names = std::to_array<std::pair<CoreValueKind, std::string_view>>({
        { CoreValueKind::I32, "i32" },
        { CoreValueKind::I64, "i64" },
        { CoreValueKind::F32, "f32" },
        { CoreValueKind::F64, "f64" },
    });
    return std::ranges::find(Names, kind, &std::pair<CoreValueKind, std::string_view>::first)->second;
}

/// The component of a relay of @p T's values that pass flat: relay(x: T) -> T calls the host's
/// echo(x: T) -> T with its core arguments, the result returned through a pointer when it spills. Its core
/// signatures are written from TypeOf<T>::flattening(), which validation checks against the type's.
template <typename T>
[[nodiscard]] std::vector<std::byte> flatRelayComponent(Linker& linker, FunctionTypeSpec const& echo)
{
    constexpr auto Flattening = TypeOf<T>::flattening();
    static_assert(Flattening.size() <= isoline::component::canonical::MaxFlatParams);
    auto params = std::string {};
    auto gets = std::string {};
    for (auto const [index, kind]: core::views::enumerate(Flattening))
    {
        params += std::format(" {}", coreTypeText(kind));
        gets += std::format(" (local.get {})", index);
    }
    auto const text = Flattening.size() <= isoline::component::canonical::MaxFlatResults
                          ? std::format(R"((module
      (import "h" "echo" (func $echo (param{0}) (result{1})))
      (func (export "relay") (param{0}) (result{1}) (call $echo{2}))))",
                                        params,
                                        params,
                                        gets)
                          : std::format(R"((module
      (import "h" "echo" (func $echo (param{0} i32)))
      (func (export "relay") (param{0}) (result i32)
        (call $echo{1} (i32.const 4096))
        (i32.const 4096))))",
                                        params,
                                        gets);
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const type = guest.function(echo);
    auto const imported = builder.import("echo", ExternDesc { .sort = Sort::Func, .index = type });
    auto const options = memoryOptions(builder);
    auto const lowered = builder.coreInlineExports({ CoreInlineExport {
        .name = "echo", .sort = CoreSort::Func, .index = builder.canonLower(imported, options) } });
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(text)), { { "h", lowered } });
    std::ignore = builder.exportItem(
        "relay",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "relay", CoreSort::Func), options, type));
    return builder.build();
}

/// Calls @p relay's export both ways with each of @p samples, its host echo of either route: a typed call
/// (the direct route) and a call of the dynamic API (the canonical one), each value coming back as it went.
/// The component and the linker take @p config's gated features.
template <typename T, typename Build>
void checkRoutesMeet(std::vector<T> const& samples, Build const& build, ComponentConfig const& config = {})
{
    auto harness = ApiHarness {};
    for (auto const echoRoute: { std::string_view { "typed" }, std::string_view { "values" } })
    {
        INFO(echoRoute);
        INFO(typeid(T).name());
        auto linker = Linker { config };
        auto const spec = valueOf(functionType<T(T)>(linker));
        if (echoRoute == "typed")
            require(linker.defineFunction(
                "echo", spec, makeTypedHostFunction<T(T)>([](T value) noexcept { return value; })));
        else
            require(linker.defineFunction("echo", spec, std::make_shared<ValuesEcho<T>>()));
        auto const component = harness.load(build(linker, spec), config);
        auto store = harness.store();
        auto instance = instanceOf(store.instantiate(component, linker));
        auto relay = bound<T(T)>(instance, "relay");
        auto const function = instance.function("relay");
        REQUIRE(function.has_value());
        REQUIRE(function->has_value());
        for (auto const& sample: samples)
        {
            // Compared into a bool, not decomposed by Catch2: a tuple's operator<=> takes Catch2's
            // decomposer for a tuple-like operand (Clang 19 with libstdc++ 14).
            auto const relayed = valueOf(relay(sample)) == sample;
            CHECK(relayed);
            auto builder = instance.argumentsFor(**function);
            REQUIRE(builder.has_value());
            TypeOf<T>::write(*builder, sample);
            auto const args = valueOf(builder->finish());
            auto const results = valueOf(instance.call(**function, args));
            auto const read = TypeOf<T>::read(results.root(0)) == std::optional<T> { sample };
            CHECK(read);
        }
    }
}

} // namespace

TEST_CASE("Typed.directRoutesMeetTheCanonicalOnes")
{
    // The typed layer's direct routes lower and lift what the canonical ones (LiftLower.cpp, through
    // canonical::Values) lift and lower: a typed call of a relay reaches a host echo of the Values route,
    // and a call of the dynamic API reaches the typed echo. Values that pass flat take every joined slot a
    // variant has; the events spill to memory both ways.
    checkRoutesMeet<JoinedNumbers>({ Case<"single", float> { -2.5F },
                                     Case<"word", uint32_t> { 0xdead'beef },
                                     Case<"long", uint64_t> { uint64_t { 1 } << 63 } },
                                   &flatRelayComponent<JoinedNumbers>);
    checkRoutesMeet<PaddedJoin>(
        { Case<"single", float> { 1.5F }, Case<"pair", std::tuple<uint64_t, uint64_t>> { { 1, 2 } } },
        &flatRelayComponent<PaddedJoin>);
    checkRoutesMeet<JoinedFloats>(
        { Case<"double", double> { 1e300 }, Case<"single", float> { 0.5F }, Case<"none", Unit> {} },
        &flatRelayComponent<JoinedFloats>);
    checkRoutesMeet<std::expected<uint8_t, double>>({ uint8_t { 200 }, std::unexpected { -0.25 } },
                                                    &flatRelayComponent<std::expected<uint8_t, double>>);
    checkRoutesMeet<std::optional<std::string>>({ std::nullopt, "wörld" },
                                                &flatRelayComponent<std::optional<std::string>>);
    checkRoutesMeet<std::tuple<uint8_t, int64_t, char32_t>>(
        { { 1, -(int64_t { 1 } << 40), U'é' } }, &flatRelayComponent<std::tuple<uint8_t, int64_t, char32_t>>);
    checkRoutesMeet<CommandOutput>({ CommandOutput { .exitCode = -3, .output = "out" } },
                                   &flatRelayComponent<CommandOutput>);
    checkRoutesMeet<Style>({ Style { .bits = 0b101 } }, &flatRelayComponent<Style>);
    checkRoutesMeet<std::vector<std::tuple<std::string, uint16_t>>>(
        { { { "a", 1 }, { "", 65535 } }, {} },
        &flatRelayComponent<std::vector<std::tuple<std::string, uint16_t>>>);
    checkRoutesMeet<std::map<std::string, int32_t>>({ { { "errors", -1 }, { "warnings", 3 } } },
                                                    &flatRelayComponent<std::map<std::string, int32_t>>);
    checkRoutesMeet<Event>(sampleEvents(), &relayComponent);
}

TEST_CASE("Typed.fixedListRow")
{
    // 🔧: std::array<T, N> is `list<T, N>`, laid out as N fields of T and flattened element by element; it
    // crosses the direct route as the canonical one lifts and lowers it, spilled results included.
    using Words = std::array<uint32_t, 3>;
    using Named = std::tuple<std::string, std::array<uint8_t, 2>>;
    STATIC_REQUIRE(TypeOf<Words>::flattening().size() == 3);
    STATIC_REQUIRE(TypeOf<Words>::shape().size == 12);
    STATIC_REQUIRE(TypeOf<Words>::shape().alignment == 4);
    STATIC_REQUIRE(TypeOf<std::array<std::string, 2>>::flattening().size() == 4);
    STATIC_REQUIRE(TypeOf<Named>::shape().size == 12);
    // As the canonical layout and flattening of the types the rows intern.
    checkDirectShape<Words>();
    checkDirectShape<Named>();
    auto const config = ComponentConfig { .features = isoline::component::ComponentFeatureSet::wasi03().with(
                                              isoline::component::ComponentFeature::FixedLengthLists) };
    checkRoutesMeet<Words>({ Words { 1, 0xdead'beef, 3 } }, &flatRelayComponent<Words>, config);
    checkRoutesMeet<Named>(
        { Named { "ab", { 7, 9 } }, Named { "", { 0, 255 } } }, &flatRelayComponent<Named>, config);

    // A list of another length or element type is not the row's.
    auto linker = Linker { config };
    auto const words = typeIn<Words>(linker);
    CHECK(TypeOf<Words>::matches(linker.types(), words));
    CHECK_FALSE(TypeOf<std::array<uint32_t, 2>>::matches(linker.types(), words));
    CHECK_FALSE(TypeOf<std::array<int32_t, 3>>::matches(linker.types(), words));
    CHECK_FALSE(TypeOf<std::vector<uint32_t>>::matches(linker.types(), words));
}

TEST_CASE("Typed.fixedListReadsItsOwnTypeOnly")
{
    using Words = std::array<uint32_t, 3>;
    auto linker =
        Linker { ComponentConfig { .features = isoline::component::ComponentFeatureSet::wasi03().with(
                                       isoline::component::ComponentFeature::FixedLengthLists) } };
    auto const words = valuesOf(linker, Words { 1, 2, 3 });
    CHECK(TypeOf<Words>::read(words.root(0)) == std::optional { Words { 1, 2, 3 } });
    // Another length, another element, and no fixed-length list at all.
    CHECK_FALSE(TypeOf<std::array<uint32_t, 2>>::read(words.root(0)).has_value());
    CHECK_FALSE(TypeOf<std::array<std::string, 3>>::read(words.root(0)).has_value());
    CHECK_FALSE(TypeOf<Words>::read(valuesOf(linker, uint32_t { 7 }).root(0)).has_value());
}

TEST_CASE("Typed.memory64CallerTakesValuesRoute")
{
    // 🐘: the direct route is 32-bit only, so a function lifted with an i64 memory has no direct plan, and
    // its typed caller takes the Values route, which passes the list as an i64 pointer and length.
    using Sum = uint32_t(std::vector<uint8_t>);
    auto harness = ApiHarness {};
    auto const config = ComponentConfig { .features = isoline::component::ComponentFeatureSet::wasi03().with(
                                              isoline::component::ComponentFeature::Memory64) };
    auto linker = Linker { config };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const type = guest.function(valueOf(functionType<Sum>(linker)));
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (memory (export "mem") i64 1)
      (global $next (mut i64) (i64.const 1024))
      (func (export "realloc") (param i64 i64 i64 i64) (result i64)
        (local $at i64)
        (local.set $at (global.get $next))
        (global.set $next (i64.add (local.get $at) (local.get 3)))
        (local.get $at))
      (func (export "sum") (param $at i64) (param $length i64) (result i32)
        (local $total i32)
        (block $done
          (loop $next
            (br_if $done (i64.eqz (local.get $length)))
            (local.set $total (i32.add (local.get $total) (i32.load8_u (local.get $at))))
            (local.set $at (i64.add (local.get $at) (i64.const 1)))
            (local.set $length (i64.sub (local.get $length) (i64.const 1)))
            (br $next)))
        (local.get $total))))")),
                                              {});
    std::ignore = builder.exportItem(
        "sum",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "sum", CoreSort::Func),
                          { option(isoline::component::binary::CanonOptionKind::Memory,
                                   builder.aliasCoreExport(core, "mem", CoreSort::Memory)),
                            option(isoline::component::binary::CanonOptionKind::Realloc,
                                   builder.aliasCoreExport(core, "realloc", CoreSort::Func)) },
                          type));
    auto const component = harness.load(builder.build(), config);
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));

    auto const function = instance.function("sum");
    REQUIRE(function.has_value());
    REQUIRE(function->has_value());
    auto const typedSignature = isoline::component::canonical::CoreSignature {
        .params = { isoline::component::binary::CoreValueKind::I32,
                    isoline::component::binary::CoreValueKind::I32 },
        .results = { isoline::component::binary::CoreValueKind::I32 }
    };
    CHECK_FALSE(instance.planDirect(**function, typedSignature, 1).has_value());
    CHECK(valueOf(bound<Sum>(instance, "sum")(std::vector<uint8_t> { 1, 2, 3 })) == 6);
}

TEST_CASE("Typed.contextReaderTakesValuesRoute")
{
    // An instance whose code reads its thread (context.get/set) has no direct plan: the direct route keeps
    // no thread record (Task 23b), while the Values route's inline call runs under a seatless thread of its
    // own, whose slots start at 0 for each call.
    using Swap = uint32_t(uint32_t);
    auto harness = ApiHarness {};
    auto const config = ComponentConfig { .features = isoline::component::ComponentFeatureSet::wasi03() };
    auto const component = harness.load(isoline::component::runtime::testing::componentOfText(R"wat((component
      (core func $get (canon context.get i32 0))
      (core func $set (canon context.set i32 0))
      (core module $m
        (import "" "get" (func $get (result i32)))
        (import "" "set" (func $set (param i32)))
        (func (export "swap") (param i32) (result i32) (local $old i32)
          (local.set $old (call $get))
          (call $set (local.get 0))
          (local.get $old)))
      (core instance $i (instantiate $m (with "" (instance (export "get" (func $get)) (export "set" (func $set))))))
      (func (export "swap") (param "v" u32) (result u32) (canon lift (core func $i "swap"))))
    )wat"),
                                        config);
    auto const linker = Linker { config };
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    auto const function = instance.function("swap");
    REQUIRE((function.has_value() && function->has_value()));
    using Traits = isoline::component::api::typed::detail::SignatureTraits<Swap>;
    CHECK_FALSE(instance.planDirect(**function, Traits::coreSignature(), Traits::scratchDepth()).has_value());
    auto swap = bound<Swap>(instance, "swap");
    CHECK(valueOf(swap(7U)) == 0);
    CHECK(valueOf(swap(9U)) == 0);
}

TEST_CASE("Typed.mapKeepsLastDuplicate")
{
    // m() -> map<string, u32> returns the guest's [("a", 1), ("a", 2)].
    using Counts = std::map<std::string, uint32_t>;
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const type = guest.function(valueOf(functionType<Counts()>(linker)));
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (memory (export "mem") 1)
      (data (i32.const 16) "a")
      (data (i32.const 32) "\10\00\00\00\01\00\00\00\01\00\00\00\10\00\00\00\01\00\00\00\02\00\00\00")
      (data (i32.const 64) "\20\00\00\00\02\00\00\00")
      (func (export "m") (result i32) (i32.const 64))))")),
                                              {});
    std::ignore = builder.exportItem(
        "m",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "m", CoreSort::Func),
                          { option(isoline::component::binary::CanonOptionKind::Memory,
                                   builder.aliasCoreExport(core, "mem", CoreSort::Memory)) },
                          type));
    auto const component = harness.load(builder.build());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));

    CHECK(valueOf(bound<Counts()>(instance, "m")()) == Counts { { "a", 2 } });
}

TEST_CASE("Typed.hostResourceTableGenerations")
{
    auto table = HostResourceTable<std::string> { 2 };
    CHECK(table.size() == 0);
    auto const first = valueOf(table.insert("one"));
    CHECK(table.size() == 1);
    REQUIRE(table.find(first) != nullptr);
    CHECK(*table.find(first) == "one");
    table.erase(first);
    CHECK(table.size() == 0);
    CHECK(table.find(first) == nullptr);
    auto const second = valueOf(table.insert("two"));
    CHECK(table.slotOf(second) == table.slotOf(first));
    CHECK(second != first);
    CHECK(table.find(first) == nullptr);
    auto const* const two = table.find(second);
    REQUIRE(two != nullptr);
    auto const third = valueOf(table.insert("three"));
    CHECK(table.slotOf(third) != table.slotOf(second));
    CHECK(table.find(second) == two); // an insert moves no object
    CHECK(table.size() == 2);
    auto const full = table.insert("four");
    REQUIRE_FALSE(full.has_value());
    CHECK(table.size() == 2);
    CHECK(full.error().code == TrapCode::Handles);
    CHECK(full.error().message() == "handles count exceeds limit of 2");
    // A stale rep erases nothing; erasing frees the slot for the next insert.
    table.erase(first);
    CHECK(table.size() == 2);
    CHECK(*table.find(second) == "two");
    table.erase(third);
    CHECK(table.slotOf(valueOf(table.insert("five"))) == table.slotOf(third));

    // A rep of a slot never used finds nothing.
    auto wide = HostResourceTable<std::string> { 4 };
    auto const only = valueOf(wide.insert("only"));
    CHECK(wide.find(only | 2) == nullptr);

    // With 2^31 slots a rep keeps one generation bit: a slot is reused once, then retired.
    auto huge = HostResourceTable<std::string> { uint32_t { 1 } << 31 };
    auto const a = valueOf(huge.insert("a"));
    huge.erase(a);
    auto const b = valueOf(huge.insert("b"));
    CHECK(huge.slotOf(b) == huge.slotOf(a));
    CHECK(b != a);
    huge.erase(b);
    // A retired slot holds no object.
    CHECK(huge.size() == 0);
    auto const c = valueOf(huge.insert("c"));
    CHECK(huge.slotOf(c) != huge.slotOf(a));
    CHECK(huge.find(a) == nullptr);
    CHECK(huge.find(b) == nullptr);
}

namespace
{

/// An rvalue of @p value, made where a use after it cannot be seen: the call it is passed to decides
/// whether it is consumed, which the test then reads.
template <typename T>
[[nodiscard]] T&& passed(T& value) noexcept
{
    return std::move(value);
}

/// A host destructor that records each rep it destroys, then runs the test's hook, which may call back into
/// the store as a parent resource's destructor dropping its children would.
class CallbackDestructor final: public isoline::component::runtime::IHostResourceDestructor
{
  public:
    void destroy(uint32_t rep) noexcept override
    {
        destroyed.push_back(rep);
        if (onDestroy)
            onDestroy(rep);
    }

    std::vector<uint32_t> destroyed {};         ///< Each representation destroyed, in order.
    std::function<void(uint32_t)> onDestroy {}; ///< Runs after each destroy; none when empty.
};

/// A component of the host resource types pane and tab, each of whose host functions is relayed as
/// `<name>-relay`, plus peek-relay (it drops the borrow it lends on) and hoard(), which takes two owns from
/// give() and then hands both to forget().
class PaneWorld
{
  public:
    explicit PaneWorld(ComponentLimits const& limits = {}): _limits { limits }
    {
        require(linker.defineResource("pane", pane));
        require(linker.defineResource("tab", tab));
        auto const functions = std::vector {
            defineTyped<uint32_t(Own<Pane>)>(
                linker,
                "take",
                [this](HostComponentContext& context, Own<Pane> own) noexcept {
                    auto const rep = own.hostRep();
                    drops.push_back(isoline::component::api::typed::drop(context.store(), own).has_value());
                    drops.push_back(isoline::component::api::typed::drop(context.store(), own).has_value());
                    return rep;
                },
                resources),
            defineTyped<uint32_t(Own<Pane>)>(
                linker, "forget", [](Own<Pane> const& own) noexcept { return own.hostRep(); }, resources),
            defineTyped<Own<Pane>(uint32_t)>(
                linker,
                "give",
                [this](HostComponentContext& context,
                       uint32_t rep) noexcept -> std::expected<Own<Pane>, isoline::api::HostFailure> {
                    auto made = hostOwn<Pane>(context.store(), resources, rep);
                    if (!made)
                        return std::unexpected { embedderFailure() };
                    return std::move(*made);
                },
                resources),
            defineTyped<Own<Pane>(uint32_t)>(
                linker, "empty", [](uint32_t) noexcept { return Own<Pane> {}; }, resources),
            defineTyped<uint32_t(Own<Pane>)>(
                linker,
                "fail",
                [](Own<Pane> const&) noexcept -> std::expected<uint32_t, isoline::api::HostFailure> {
                    return std::unexpected { embedderFailure(9) };
                },
                resources),
            defineTyped<uint32_t(Own<Tab>)>(
                linker, "take-tab", [](Own<Tab> const& own) noexcept { return own.hostRep(); }, resources),
            defineTyped<uint32_t(Own<Pane>, char32_t)>(
                linker,
                "mark",
                [](Own<Pane> const& own, char32_t) noexcept { return own.hostRep(); },
                resources),
            defineTyped<uint32_t(std::vector<Own<Pane>>)>(
                linker,
                "count",
                [](std::vector<Own<Pane>> const& owns) noexcept {
                    return static_cast<uint32_t>(owns.size());
                },
                resources),
            defineTyped<uint32_t(std::optional<Borrow<Pane>>)>(
                linker,
                "maybe",
                [](std::optional<Borrow<Pane>> const& lent) noexcept { return lent ? lent->hostRep() : 0U; },
                resources),
            defineTyped<void(std::optional<Borrow<Pane>>)>(
                linker, "skip", [](std::optional<Borrow<Pane>> const&) noexcept {}, resources),
            defineTyped<Unit(std::optional<Borrow<Pane>>)>(
                linker,
                "nothing",
                [](std::optional<Borrow<Pane>> const&) noexcept { return Unit {}; },
                resources),
        };
        auto builder = ComponentBuilder {};
        auto guest = GuestTypes { builder, linker.types() };
        auto const paneIndex =
            builder.import("pane", ExternDesc { .sort = Sort::Type, .bound = TypeBound::SubResource });
        guest.bindResource(valueOf(linker.ownType(pane)), paneIndex);
        guest.bindResource(
            valueOf(linker.ownType(tab)),
            builder.import("tab", ExternDesc { .sort = Sort::Type, .bound = TypeBound::SubResource }));
        auto const imports = relays(builder, guest, functions);
        auto const peekType = guest.function(
            defineTyped<uint32_t(Borrow<Pane>)>(
                linker, "peek", [](Borrow<Pane> lent) noexcept { return lent.hostRep(); }, resources)
                .second);
        auto const peekImport = builder.import("peek", ExternDesc { .sort = Sort::Func, .index = peekType });
        auto const lowered = builder.coreInlineExports({
            CoreInlineExport {
                .name = "peek", .sort = CoreSort::Func, .index = builder.canonLower(peekImport, {}) },
            CoreInlineExport {
                .name = "give", .sort = CoreSort::Func, .index = builder.canonLower(imports.at("give"), {}) },
            CoreInlineExport { .name = "forget",
                               .sort = CoreSort::Func,
                               .index = builder.canonLower(imports.at("forget"), {}) },
            CoreInlineExport { .name = "drop",
                               .sort = CoreSort::Func,
                               .index = builder.canon(CanonDefinition { .builtin = CanonBuiltin::ResourceDrop,
                                                                        .immediates = { paneIndex },
                                                                        .options = {},
                                                                        .result = std::nullopt }) },
        });
        auto const core = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
          (import "h" "peek" (func $peek (param i32) (result i32)))
          (import "h" "give" (func $give (param i32) (result i32)))
          (import "h" "forget" (func $forget (param i32) (result i32)))
          (import "h" "drop" (func $drop (param i32)))
          (func (export "peek") (param i32) (result i32) (local $rep i32)
            (local.set $rep (call $peek (local.get 0)))
            (call $drop (local.get 0))
            (local.get $rep))
          (func (export "hoard") (local $first i32) (local $second i32)
            (local.set $first (call $give (i32.const 1)))
            (local.set $second (call $give (i32.const 2)))
            (drop (call $forget (local.get $first)))
            (drop (call $forget (local.get $second))))))")),
                                                  { { "h", lowered } });
        std::ignore = builder.exportItem(
            "peek-relay",
            Sort::Func,
            builder.canonLift(builder.aliasCoreExport(core, "peek", CoreSort::Func), {}, peekType));
        std::ignore =
            builder.exportItem("hoard",
                               Sort::Func,
                               builder.canonLift(builder.aliasCoreExport(core, "hoard", CoreSort::Func),
                                                 {},
                                                 guest.function(valueOf(functionType<void()>(linker)))));
        component.emplace(harness.load(builder.build()));
    }

    PaneWorld(PaneWorld const&) = delete;
    PaneWorld& operator=(PaneWorld const&) = delete;
    PaneWorld(PaneWorld&&) = delete;
    PaneWorld& operator=(PaneWorld&&) = delete;
    ~PaneWorld() = default;

    /// A store of the world's limits.
    [[nodiscard]] ComponentStore store() { return harness.store(_limits); }

    ApiHarness harness {};
    Linker linker { ComponentConfig {} };
    std::shared_ptr<CallbackDestructor> destructor = std::make_shared<CallbackDestructor>();
    HostResourceType pane { "pane", destructor };
    HostResourceType tab { "tab", destructor };
    ResourceTypes<Pane, Tab> resources { pane, tab };
    std::vector<bool> drops {}; ///< take()'s two drops of its own, each whether it succeeded.
    std::optional<isoline::component::api::Component> component {};

  private:
    ComponentLimits _limits;
};

/// A component of the guest resource type r, whose destructor traps for rep 13: make() -> own<r> gives
/// rep 9, make-bad() rep 13.
[[nodiscard]] std::vector<std::byte> guestThings()
{
    auto builder = ComponentBuilder {};
    auto const first = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (func (export "dtor") (param $rep i32)
        (if (i32.eq (local.get $rep) (i32.const 13)) (then unreachable)))))")),
                                               {});
    auto const r = builder.resource(builder.aliasCoreExport(first, "dtor", CoreSort::Func));
    auto const exported = builder.exportItem("r", Sort::Type, r);
    auto const own =
        builder.type(TypeDefinition { .type = DefinedValueType { OwnType { .resource = exported } } });
    auto const builtins = builder.coreInlineExports(
        { CoreInlineExport { .name = "new",
                             .sort = CoreSort::Func,
                             .index = builder.canon(CanonDefinition { .builtin = CanonBuiltin::ResourceNew,
                                                                      .immediates = { r },
                                                                      .options = {},
                                                                      .result = std::nullopt }) } });
    auto const second = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (import "r" "new" (func $new (param i32) (result i32)))
      (func (export "make") (result i32) (call $new (i32.const 9)))
      (func (export "make-bad") (result i32) (call $new (i32.const 13)))))")),
                                                { { "r", builtins } });
    for (auto const* name: { "make", "make-bad" })
        std::ignore =
            builder.exportItem(name,
                               Sort::Func,
                               builder.canonLift(builder.aliasCoreExport(second, name, CoreSort::Func),
                                                 {},
                                                 isoline::component::runtime::testing::functionType(
                                                     builder, {}, TypeIndex { .index = own })));
    return builder.build();
}

} // namespace

TEST_CASE("Typed.passingOneOfTwoOwnsOfOneResourceConsumesIt")
{
    // The host may hold two owns of one resource: a call taking one of them consumes what the store took
    // (the count before less the count after, as typed::drop()), not what it still holds.
    auto world = PaneWorld {};
    auto store = world.store();
    auto instance = instanceOf(store.instantiate(*world.component, world.linker));
    auto take = bound<uint32_t(Own<Pane>)>(instance, "take-relay");
    auto first = valueOf(hostOwn<Pane>(store, world.resources, 11));
    auto second = valueOf(hostOwn<Pane>(store, world.resources, 11));
    auto const value = isoline::component::api::typed::detail::HandleAccess::value(second);
    REQUIRE(store.hostHolds(value) == 2);
    CHECK(valueOf(take(passed(first))) == 11);
    CHECK(first.isEmpty());
    CHECK_FALSE(second.isEmpty());
    CHECK(store.hostHolds(value) == 1);
    REQUIRE(isoline::component::api::typed::drop(store, second).has_value());
    CHECK(second.isEmpty());
    CHECK(store.hostHolds(value) == 0);
}

TEST_CASE("Typed.ownsAreConsumedOnce")
{
    auto world = PaneWorld {};
    auto& resources = world.resources;
    auto& destructor = *world.destructor;
    auto store = world.store();
    auto instance = instanceOf(store.instantiate(*world.component, world.linker));
    auto take = bound<uint32_t(Own<Pane>)>(instance, "take-relay");
    auto peek = bound<uint32_t(Borrow<Pane>)>(instance, "peek-relay");

    // Borrows are lent, of an own or made apart; an own made by the host comes back through the guest.
    auto seven = valueOf(hostOwn<Pane>(store, resources, 7));
    CHECK(valueOf(peek(seven.borrow())) == 7);
    CHECK(valueOf(peek(valueOf(hostBorrow<Pane>(store, resources, 8)))) == 8);
    // A signature with a handle takes the Values route, whose builder refuses a char that is no scalar value
    // before anything runs: the own passed stays the host's.
    auto ten = valueOf(hostOwn<Pane>(store, resources, 10));
    CHECK(failureOf(
              bound<uint32_t(Own<Pane>, char32_t)>(instance, "mark-relay")(passed(ten), char32_t { 0xd800 }))
          == ComponentCallFailure::ArgumentMismatch);
    CHECK_FALSE(ten.isEmpty());
    auto given = valueOf(bound<Own<Pane>(uint32_t)>(instance, "give-relay")(9U));
    CHECK(given.rep() == 9);

    // Passing an own consumes it; the host function's second drop of it is refused, so it is destroyed once.
    CHECK(valueOf(take(passed(seven))) == 7);
    CHECK(seven.isEmpty());
    CHECK(world.drops == std::vector<bool> { true, false });
    CHECK(destructor.destroyed == std::vector<uint32_t> { 7 });
    // An empty own is refused before anything runs, and an lvalue own does not compile.
    CHECK(failureOf(take(passed(seven))) == ComponentCallFailure::ArgumentMismatch);
    STATIC_REQUIRE_FALSE(std::is_invocable_v<TypedFunction<uint32_t(Own<Pane>)>&, Own<Pane>&>);
    STATIC_REQUIRE_FALSE(std::is_invocable_v<TypedFunction<uint32_t(Own<Pane>)>&, Own<Pane> const&&>);
    STATIC_REQUIRE(std::is_invocable_v<TypedFunction<uint32_t(Own<Pane>)>&, Own<Pane>&&>);
    // A host body returning an empty own fails ResultMismatch, and locks the store down.
    {
        auto other = world.store();
        auto otherInstance = instanceOf(other.instantiate(*world.component, world.linker));
        auto const emptied = bound<Own<Pane>(uint32_t)>(otherInstance, "empty-relay")(1U);
        REQUIRE(failureOf(emptied) == ComponentCallFailure::HostFailure);
        CHECK(std::get<isoline::api::HostFailure>(emptied.error().detail).kind
              == isoline::api::HostFailureKind::ResultMismatch);
    }

    auto moved = Own<Pane> {};
    CHECK(moved.isEmpty());
    moved = moveOut(given);
    CHECK(given.isEmpty());
    CHECK(moved.rep() == 9);
    REQUIRE(isoline::component::api::typed::drop(store, moved).has_value());
    CHECK(moved.isEmpty());
    CHECK(failureOf(isoline::component::api::typed::drop(store, moved))
          == ComponentCallFailure::ArgumentMismatch);
    CHECK(destructor.destroyed == std::vector<uint32_t> { 7, 9 });

    // After a failed call, the owns the store still holds stay: twelve came back to the host, whose body
    // failed without dropping it; a refused call leaves its owns as they were.
    auto eleven = valueOf(hostOwn<Pane>(store, resources, 11));
    auto twelve = valueOf(hostOwn<Pane>(store, resources, 12));
    CHECK(failureOf(bound<uint32_t(Own<Pane>)>(instance, "fail-relay")(passed(twelve)))
          == ComponentCallFailure::HostFailure);
    CHECK_FALSE(twelve.isEmpty());
    CHECK(failureOf(take(passed(eleven))) == ComponentCallFailure::LockedDown);
    REQUIRE_FALSE(eleven.isEmpty());
    REQUIRE(isoline::component::api::typed::drop(store, eleven).has_value());
    REQUIRE(isoline::component::api::typed::drop(store, twelve).has_value());
    CHECK(destructor.destroyed == std::vector<uint32_t> { 7, 9, 11, 12 });

    // A refused drop leaves the own as it was too.
    auto thirteen = valueOf(hostOwn<Pane>(store, resources, 13));
    auto kept = moveOut(store);
    CHECK(failureOf(isoline::component::api::typed::drop(store, thirteen))
          == ComponentCallFailure::StoreDeleted);
    CHECK_FALSE(thirteen.isEmpty());
    REQUIRE(isoline::component::api::typed::drop(kept, thirteen).has_value());
    CHECK(destructor.destroyed == std::vector<uint32_t> { 7, 9, 11, 12, 13 });
}

TEST_CASE("Typed.directPlansAndCallsAreRefused")
{
    // A function whose type holds a handle has no direct plan, and a direct call of another store's function
    // is refused before anything runs.
    auto world = PaneWorld {};
    auto store = world.store();
    auto instance = instanceOf(store.instantiate(*world.component, world.linker));
    auto const take = instance.function("take-relay");
    REQUIRE(take.has_value());
    REQUIRE(take->has_value());
    CHECK_FALSE(instance.planDirect(**take, {}, 0).has_value());

    auto other = world.store();
    auto otherInstance = instanceOf(other.instantiate(*world.component, world.linker));
    auto lower = [](isoline::component::canonical::LiftContext&)
        -> std::expected<void, isoline::component::runtime::CallError> {
        return {};
    };
    auto lift = lower;
    auto const called = otherInstance.callDirect(**take,
                                                 isoline::component::runtime::DirectPlan {},
                                                 isoline::component::runtime::DirectValues {},
                                                 lower,
                                                 lift);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure == ComponentCallFailure::ForeignFunction);
}

TEST_CASE("Typed.directCallWithAnotherFunctionsPlanIsAContractViolation", "[.contract]")
{
    // A plan names the function it was made for, which a direct call runs without looking it up again: a
    // call given another function's plan ends the process (ISOLINE_PRECONDITION). Hidden: CTest runs it
    // alone and expects the report (isoline_component_contract_direct_plan_of_another_function).
    isoline::runtime::testing::ReportedContractChecks const checks;
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const functions = std::vector {
        defineTyped<uint32_t(uint32_t)>(linker, "twice", [](uint32_t value) noexcept { return value * 2; }),
        defineTyped<uint32_t(uint32_t)>(linker, "thrice", [](uint32_t value) noexcept { return value * 3; }),
    };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    relays(builder, guest, functions);
    auto const component = harness.load(builder.build());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    auto const twice = instance.function("twice-relay");
    auto const thrice = instance.function("thrice-relay");
    REQUIRE((twice.has_value() && twice->has_value() && thrice.has_value() && thrice->has_value()));
    using Traits = isoline::component::api::typed::detail::SignatureTraits<uint32_t(uint32_t)>;
    auto const plan = instance.planDirect(**thrice, Traits::coreSignature(), Traits::scratchDepth());
    REQUIRE(plan.has_value());
    auto args = std::array<isoline::api::Value, 1> { isoline::api::I32 { 7 } };
    auto results = std::array<isoline::api::Value, 1> {};
    auto lower = [](isoline::component::canonical::LiftContext&)
        -> std::expected<void, isoline::component::runtime::CallError> {
        return {};
    };
    auto lift = lower;
    std::ignore =
        instance.callDirect(**twice,
                            *plan,
                            isoline::component::runtime::DirectValues { .args = args, .results = results },
                            lower,
                            lift);
    FAIL("a direct call with another function's plan returned");
}

TEST_CASE("Typed.directCallWithWrongCoreKindsIsAnError")
{
    // An embedder's lower that writes core values not of the plan's types is refused by the core call before
    // the callee runs: callDirect() fails ArgumentMismatch (a host failure, locking the store down, as any
    // failure past its refusals) instead of ending the process.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const functions = std::vector {
        defineTyped<uint32_t(uint32_t)>(linker, "twice", [](uint32_t value) noexcept { return value * 2; }),
    };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    relays(builder, guest, functions);
    auto const component = harness.load(builder.build());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    auto const twice = instance.function("twice-relay");
    REQUIRE((twice.has_value() && twice->has_value()));
    using Traits = isoline::component::api::typed::detail::SignatureTraits<uint32_t(uint32_t)>;
    auto const plan = instance.planDirect(**twice, Traits::coreSignature(), Traits::scratchDepth());
    REQUIRE(plan.has_value());
    auto args = std::array<isoline::api::Value, 1> { isoline::api::I32 { 7 } };
    auto results = std::array<isoline::api::Value, 1> {};
    auto lower = [&](isoline::component::canonical::LiftContext&)
        -> std::expected<void, isoline::component::runtime::CallError> {
        args[0] = isoline::api::I64 { 7 };
        return {};
    };
    auto lift = [](isoline::component::canonical::LiftContext&)
        -> std::expected<void, isoline::component::runtime::CallError> {
        return {};
    };
    auto const called =
        instance.callDirect(**twice,
                            *plan,
                            isoline::component::runtime::DirectValues { .args = args, .results = results },
                            lower,
                            lift);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&called.error().detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->kind == isoline::api::HostFailureKind::ArgumentMismatch);
    CHECK(failure->mismatch.has_value());
}

TEST_CASE("Typed.directCallObservingATaskIsAContractViolation", "[.contract]")
{
    // A direct call whose plan needs no task pushes none, and its handle operations are the only way to
    // observe one: one asked for ends the process (ISOLINE_PRECONDITION), rather than reach a task that is
    // not there. Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_direct_call_observes_no_task).
    isoline::runtime::testing::ReportedContractChecks const checks;
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const functions = std::vector {
        defineTyped<uint32_t(uint32_t)>(linker, "twice", [](uint32_t value) noexcept { return value * 2; }),
    };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    relays(builder, guest, functions);
    auto const component = harness.load(builder.build());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    auto const twice = instance.function("twice-relay");
    REQUIRE((twice.has_value() && twice->has_value()));
    using Traits = isoline::component::api::typed::detail::SignatureTraits<uint32_t(uint32_t)>;
    auto const plan = instance.planDirect(**twice, Traits::coreSignature(), Traits::scratchDepth());
    REQUIRE(plan.has_value());
    auto args = std::array<isoline::api::Value, 1> { isoline::api::I32 { 7 } };
    auto results = std::array<isoline::api::Value, 1> {};
    auto lower = [](isoline::component::canonical::LiftContext& context)
        -> std::expected<void, isoline::component::runtime::CallError> {
        std::ignore = context.handles.lowerBorrow(isoline::component::types::ResourceTypeId {},
                                                  isoline::component::canonical::ResourceValue {});
        return {};
    };
    auto lift = [](isoline::component::canonical::LiftContext&)
        -> std::expected<void, isoline::component::runtime::CallError> {
        return {};
    };
    std::ignore =
        instance.callDirect(**twice,
                            *plan,
                            isoline::component::runtime::DirectValues { .args = args, .results = results },
                            lower,
                            lift);
    FAIL("a direct call observed a task it does not have");
}

TEST_CASE("Typed.ownsInsideListsOfTuplesAreVisited")
{
    // An own inside a list of tuples is visited, as a host result like WASI's get-directories
    // (list<tuple<own<descriptor>, string>>) holds them: an empty one there is found, so the result is
    // refused.
    auto world = PaneWorld {};
    auto store = world.store();
    std::ignore = instanceOf(store.instantiate(*world.component, world.linker));
    auto values = std::vector<std::tuple<Own<Pane>, std::string>> {};
    CHECK_FALSE(isoline::component::api::typed::detail::holdsEmptyOwn(values));
    values.emplace_back(valueOf(hostOwn<Pane>(store, world.resources, 7)), "seven");
    CHECK_FALSE(isoline::component::api::typed::detail::holdsEmptyOwn(values));
    values.emplace_back(Own<Pane> {}, "empty");
    CHECK(isoline::component::api::typed::detail::holdsEmptyOwn(values));
    REQUIRE(isoline::component::api::typed::drop(store, std::get<0>(values.front())).has_value());
    // A dropped own is empty too.
    values.pop_back();
    CHECK(isoline::component::api::typed::detail::holdsEmptyOwn(values));
}

TEST_CASE("Typed.bindChecksResourceIdentity")
{
    auto world = PaneWorld {};
    auto store = world.store();
    auto instance = instanceOf(store.instantiate(*world.component, world.linker));
    auto const& resources = world.resources;
    // The resource bound to a C++ type must be the one the function names: a parameter's and a result's.
    CHECK(TypedFunction<uint32_t(Own<Pane>)>::bind(instance, "take-relay", resources).has_value());
    CHECK_FALSE(TypedFunction<uint32_t(Own<Tab>)>::bind(instance, "take-relay", resources).has_value());
    CHECK(TypedFunction<uint32_t(Own<Tab>)>::bind(instance, "take-tab-relay", resources).has_value());
    CHECK_FALSE(TypedFunction<uint32_t(Own<Pane>)>::bind(instance, "take-tab-relay", resources).has_value());
    CHECK(TypedFunction<Own<Pane>(uint32_t)>::bind(instance, "give-relay", resources).has_value());
    CHECK_FALSE(TypedFunction<Own<Tab>(uint32_t)>::bind(instance, "give-relay", resources).has_value());
    CHECK_FALSE(TypedFunction<uint32_t(Borrow<Tab>)>::bind(instance, "peek-relay", resources).has_value());
    // A type bound to no host resource type is a guest's: it matches by kind.
    CHECK(TypedFunction<uint32_t(Own<GuestThing>)>::bind(instance, "take-relay", resources).has_value());
    // A host resource type the store has not imported names no handle.
    auto const stranger = ResourceTypes<Pane> { HostResourceType { "pane", nullptr } };
    CHECK_FALSE(TypedFunction<uint32_t(Own<Pane>)>::bind(instance, "take-relay", stranger).has_value());
}

TEST_CASE("Typed.hostOwnsAreBoundedAndTornDown")
{
    SECTION("the store's end destroys the owns the host still holds, once each")
    {
        auto world = PaneWorld {};
        {
            auto store = world.store();
            auto instance = instanceOf(store.instantiate(*world.component, world.linker));
            auto seven = valueOf(hostOwn<Pane>(store, world.resources, 7));
            std::ignore = valueOf(hostOwn<Pane>(store, world.resources, 8));
            CHECK(valueOf(bound<uint32_t(Own<Pane>)>(instance, "forget-relay")(passed(seven))) == 7);
            CHECK_FALSE(seven.isEmpty()); // forget() left it with the host, which still holds it
            REQUIRE(bound<void()>(instance, "hoard")().has_value());
            CHECK(world.destructor->destroyed.empty());
        }
        CHECK(world.destructor->destroyed == std::vector<uint32_t> { 1, 2, 7, 8 });
    }
    SECTION("each entry of the table is charged to the live-bytes budget")
    {
        auto world = PaneWorld {};
        auto store = world.store();
        std::ignore = instanceOf(store.instantiate(*world.component, world.linker));
        auto const& budget = *store.runtime().liveBytes();
        auto const before = budget.live();
        auto first = valueOf(hostOwn<Pane>(store, world.resources, 7));
        CHECK(budget.live() == before + isoline::component::api::HostOwnEntryBytes);
        auto second = valueOf(hostOwn<Pane>(store, world.resources, 7));
        CHECK(budget.live() == before + isoline::component::api::HostOwnEntryBytes);
        CHECK(store.hostHolds(isoline::component::canonical::ResourceValue {
                  .type = valueOf(store.hostResource(world.pane, 7, Ownership::Borrow)).type,
                  .rep = 7,
                  .ownership = Ownership::Own })
              == 2);
        REQUIRE(isoline::component::api::typed::drop(store, first).has_value());
        CHECK(budget.live() == before + isoline::component::api::HostOwnEntryBytes);
        REQUIRE(isoline::component::api::typed::drop(store, second).has_value());
        CHECK(budget.live() == before);
    }
    SECTION("an own past maxHostOwns is refused, wherever it would be held")
    {
        auto world = PaneWorld { ComponentLimits { .maxHostOwns = 1 } };
        auto store = world.store();
        auto instance = instanceOf(store.instantiate(*world.component, world.linker));
        auto one = valueOf(hostOwn<Pane>(store, world.resources, 7));
        auto const refused = hostOwn<Pane>(store, world.resources, 8);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().message() == "host-held owns exceed the limit of 1");
        REQUIRE(isoline::component::api::typed::drop(store, one).has_value());
        // hoard()'s second forget() hands the host a second own while it holds the first: the call fails
        // ResourceExhausted and locks the store down, which destroys the one it could not hold (D13); the
        // store's end destroys the one the host holds.
        auto const hoarded = bound<void()>(instance, "hoard")();
        REQUIRE(failureOf(hoarded) == ComponentCallFailure::ResourceExhausted);
        CHECK(hoarded.error().message()
              == "component store resources exhausted: host-held owns exceed the limit of 1");
        CHECK(store.isLockedDown());
        CHECK(world.destructor->destroyed == std::vector<uint32_t> { 7, 2 });
        store = world.store();
        CHECK(world.destructor->destroyed == std::vector<uint32_t> { 7, 2, 1 });
    }
    SECTION("owns a call returns past maxHostOwns fail it")
    {
        auto harness = ApiHarness {};
        auto const component = harness.load(guestThings());
        auto store = harness.store(ComponentLimits { .maxHostOwns = 0 });
        auto instance = instanceOf(store.instantiate(component, Linker { ComponentConfig {} }));
        auto const made = bound<Own<GuestThing>()>(instance, "make")();
        REQUIRE(failureOf(made) == ComponentCallFailure::ResourceExhausted);
        CHECK(store.isLockedDown());
    }
}

TEST_CASE("Typed.hostOwnEntriesWithinTheBudget")
{
    // The live-bytes budget holds one entry of the host's owns table: a second own of the held rep needs
    // no entry, an own of another rep is refused, and a dropped entry frees the budget for it.
    auto world =
        PaneWorld { ComponentLimits { .maxLiveValueBytes = isoline::component::api::HostOwnEntryBytes } };
    auto store = world.store();
    std::ignore = instanceOf(store.instantiate(*world.component, world.linker));
    auto first = valueOf(hostOwn<Pane>(store, world.resources, 7));
    auto second = valueOf(hostOwn<Pane>(store, world.resources, 7));
    auto const refused = hostOwn<Pane>(store, world.resources, 8);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::component::canonical::TrapCode::LiveValueBytes);
    REQUIRE(isoline::component::api::typed::drop(store, first).has_value());
    REQUIRE(isoline::component::api::typed::drop(store, second).has_value());
    CHECK(hostOwn<Pane>(store, world.resources, 8).has_value());
}

TEST_CASE("Typed.handlesOfAStoreThatIsGone")
{
    auto world = PaneWorld {};
    auto store = std::optional { world.store() };
    auto instance = instanceOf(store->instantiate(*world.component, world.linker));
    auto otherStore = world.store();
    auto other = instanceOf(otherStore.instantiate(*world.component, world.linker));
    // Each export the test names, which it must find.
    auto const exported = [](auto const& of, std::string_view name) {
        auto found = of.function(name);
        REQUIRE(found.has_value());
        REQUIRE(found->has_value());
        return std::move(**found);
    };
    auto const take = std::optional { exported(instance, "take-relay") };
    auto const forget = std::optional { exported(instance, "forget-relay") };
    auto const foreign = std::optional { exported(other, "take-relay") };
    CHECK(*take == exported(instance, "take-relay"));
    CHECK_FALSE(*take == *forget);
    CHECK_FALSE(*take == *foreign);
    REQUIRE(take->type() != nullptr);
    auto const handle = take->type()->params.front().second;
    auto const number = *take->type()->result;
    CHECK(instance.resourceTypeOf(*take, handle).has_value());
    // A type that names no resource, and a function of another store, name no runtime type.
    CHECK_FALSE(instance.resourceTypeOf(*take, number).has_value());
    CHECK_FALSE(instance.resourceTypeOf(*foreign, handle).has_value());
    CHECK(instance.hostResourceTypeOf(world.pane).has_value());

    // A moved-from store is gone for what it names: no interrupter, no instantiation.
    auto moved = std::move(*store);
    CHECK(store->interrupter() == nullptr);
    auto const refused = store->instantiate(*world.component, world.linker);
    REQUIRE_FALSE(refused.has_value());
    REQUIRE(std::holds_alternative<isoline::component::runtime::InstantiationFailure>(refused.error()));
    CHECK(std::get<isoline::component::runtime::InstantiationFailure>(refused.error()).kind
          == isoline::component::runtime::InstantiationFailureKind::Reentrant);

    // Once the store is gone, its handles name nothing.
    store.reset();
    {
        [[maybe_unused]] auto const ended = std::move(moved);
    }
    CHECK(take->types() == nullptr);
    CHECK_FALSE(instance.resourceTypeOf(*take, handle).has_value());
    CHECK_FALSE(instance.hostResourceTypeOf(world.pane).has_value());
}

TEST_CASE("Typed.teardownRefusesReentrantCalls")
{
    // pane 1's destructor drops pane 2, calls a function of the store and makes an own while the store
    // tears down: each is refused, and each destructor runs once.
    auto world = PaneWorld {};
    auto refusals = std::vector<std::string> {};
    auto const tearDown = [&](auto&& end) {
        auto store = std::optional { world.store() };
        auto instance = instanceOf(store->instantiate(*world.component, world.linker));
        auto take = bound<uint32_t(Own<Pane>)>(instance, "take-relay");
        auto first = valueOf(hostOwn<Pane>(*store, world.resources, 1));
        auto second = valueOf(hostOwn<Pane>(*store, world.resources, 2));
        auto* const reached = &*store;
        world.destructor->onDestroy = [&, reached](uint32_t rep) {
            if (rep != 1)
                return;
            auto const dropped = isoline::component::api::typed::drop(*reached, second);
            refusals.push_back(dropped ? "dropped" : dropped.error().message());
            refusals.emplace_back(second.isEmpty() ? "consumed" : "kept");
            auto const called = take(passed(first));
            refusals.push_back(called ? "called" : called.error().message());
            auto const made = hostOwn<Pane>(*reached, world.resources, 3);
            refusals.push_back(made ? "made" : made.error().message());
            refusals.emplace_back(reached->isLockedDown() ? "locked" : "live");
        };
        end(store);
        world.destructor->onDestroy = {};
    };
    auto const expected = std::vector<std::string> {
        "component store is gone", "kept", "component store is gone", "component store is gone", "locked",
    };

    SECTION("by its destruction")
    {
        tearDown([](auto& store) { store.reset(); });
        CHECK(refusals == expected);
        CHECK(world.destructor->destroyed == std::vector<uint32_t> { 1, 2 });
    }
    SECTION("by a move-assignment, which never reaches the store taking its place")
    {
        auto other = world.store();
        std::ignore = instanceOf(other.instantiate(*world.component, world.linker));
        auto kept = valueOf(hostOwn<Pane>(other, world.resources, 2));
        tearDown([&](auto& store) {
            *store = std::move(other);
            // The refused drop did not take the new store's own of the same rep: it is still held there.
            CHECK(isoline::component::api::typed::drop(*store, kept).has_value());
        });
        CHECK(refusals == expected);
        CHECK(world.destructor->destroyed == std::vector<uint32_t> { 1, 2, 2 });
        CHECK(kept.isEmpty());
    }
}

TEST_CASE("Typed.dropThatTrapsConsumes")
{
    // A guest destructor that traps took the own before it ran: the own is consumed, and the store locks
    // down.
    auto harness = ApiHarness {};
    auto const component = harness.load(guestThings());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, Linker { ComponentConfig {} }));
    auto good = valueOf(bound<Own<GuestThing>()>(instance, "make")());
    auto bad = valueOf(bound<Own<GuestThing>()>(instance, "make-bad")());
    REQUIRE(isoline::component::api::typed::drop(store, good).has_value());
    CHECK(good.isEmpty());
    CHECK(failureOf(isoline::component::api::typed::drop(store, bad)) == ComponentCallFailure::Trap);
    CHECK(bad.isEmpty());
    CHECK(store.isLockedDown());
}

TEST_CASE("Typed.guestWideRepIsData")
{
    // A guest's `(rep i64)` resource (🐘) of a representation of 2^32 or more reaches the host whole:
    // Own<R>::rep() and Borrow<R>::rep() return the value the guest chose, which is data, not a
    // precondition.
    auto builder = ComponentBuilder {};
    auto const r = builder.type(TypeDefinition {
        .type = ResourceTypeDefinition { .rep = isoline::binary::I64, .destructor = std::nullopt } });
    auto const exported = builder.exportItem("r", Sort::Type, r);
    auto const own =
        builder.type(TypeDefinition { .type = DefinedValueType { OwnType { .resource = exported } } });
    auto const builtins = builder.coreInlineExports(
        { CoreInlineExport { .name = "new",
                             .sort = CoreSort::Func,
                             .index = builder.canon(CanonDefinition { .builtin = CanonBuiltin::ResourceNew,
                                                                      .immediates = { r },
                                                                      .options = {},
                                                                      .result = std::nullopt }) } });
    auto const maker = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (import "r" "new" (func $new (param i64) (result i32)))
      (func (export "make") (result i32) (call $new (i64.const 0x1_0000_0002)))))")),
                                               { { "r", builtins } });
    std::ignore = builder.exportItem("make",
                                     Sort::Func,
                                     builder.canonLift(builder.aliasCoreExport(maker, "make", CoreSort::Func),
                                                       {},
                                                       isoline::component::runtime::testing::functionType(
                                                           builder, {}, TypeIndex { .index = own })));
    auto const config = ComponentConfig { .features = isoline::component::ComponentFeatureSet::wasi03().with(
                                              isoline::component::ComponentFeature::Memory64) };
    auto harness = ApiHarness {};
    auto const component = harness.load(builder.build(), config);
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, Linker { config }));
    auto made = valueOf(bound<Own<GuestThing>()>(instance, "make")());
    CHECK(made.rep() == 0x1'0000'0002);
    CHECK(made.borrow().rep() == 0x1'0000'0002);
    REQUIRE(isoline::component::api::typed::drop(store, made).has_value());
    CHECK(made.isEmpty());
}

TEST_CASE("Typed.matchesComparesLabels")
{
    auto linker = Linker { ComponentConfig {} };
    auto const structural = StructuralMatch { linker.types() };
    CHECK(TypeOf<CommandOutput>::matches(structural, typeIn<CommandOutput>(linker)));
    CHECK_FALSE(TypeOf<CommandOutput>::matches(structural, typeIn<RenamedOutput>(linker)));
    CHECK_FALSE(TypeOf<CommandOutput>::matches(structural, typeIn<WideOutput>(linker)));
    CHECK_FALSE(TypeOf<CommandOutput>::matches(structural, typeIn<std::tuple<int32_t, std::string>>(linker)));
    CHECK(TypeOf<CommandError>::matches(structural, typeIn<CommandError>(linker)));
    CHECK_FALSE(TypeOf<CommandError>::matches(structural, typeIn<OtherError>(linker)));
    CHECK_FALSE(TypeOf<CommandError>::matches(structural, typeIn<Style>(linker)));
    CHECK(TypeOf<Style>::matches(structural, typeIn<Style>(linker)));
    CHECK_FALSE(TypeOf<Style>::matches(structural, typeIn<OtherStyle>(linker)));
    CHECK_FALSE(TypeOf<Style>::matches(structural, typeIn<CommandError>(linker)));
    CHECK(TypeOf<Event>::matches(structural, typeIn<Event>(linker)));
    CHECK_FALSE(TypeOf<Event>::matches(structural, typeIn<OtherEvent>(linker)));
    CHECK_FALSE(TypeOf<Event>::matches(structural, typeIn<NarrowEvent>(linker)));
    // Kinds, arities and absent payloads.
    CHECK_FALSE(
        TypeOf<std::tuple<uint32_t>>::matches(structural, typeIn<std::tuple<uint32_t, uint32_t>>(linker)));
    CHECK_FALSE(TypeOf<std::optional<uint32_t>>::matches(structural, typeIn<std::vector<uint32_t>>(linker)));
    CHECK_FALSE(TypeOf<std::expected<Unit, uint32_t>>::matches(
        structural, typeIn<std::expected<uint32_t, uint32_t>>(linker)));
    CHECK_FALSE(TypeOf<std::expected<uint32_t, uint32_t>>::matches(
        structural, typeIn<std::expected<Unit, uint32_t>>(linker)));
    CHECK(TypeOf<std::map<std::string, Event>>::matches(structural,
                                                        typeIn<std::map<std::string, Event>>(linker)));
    CHECK_FALSE(TypeOf<std::string>::matches(structural, typeIn<uint32_t>(linker)));
    auto const pane = HostResourceType { "pane", nullptr };
    CHECK(TypeOf<Own<Pane>>::matches(structural, valueOf(linker.ownType(pane))));
    CHECK_FALSE(TypeOf<Own<Pane>>::matches(structural, valueOf(linker.borrowType(pane))));
    CHECK(TypeOf<Borrow<Pane>>::matches(structural, valueOf(linker.borrowType(pane))));
}

TEST_CASE("Typed.readsRefuseOtherTypes")
{
    // Every row reads only a value of its own type, the children included.
    auto linker = Linker { ComponentConfig {} };
    auto const number = valuesOf(linker, uint32_t { 7 });
    auto const view = number.root(0);
    CHECK_FALSE(TypeOf<bool>::read(view));
    CHECK_FALSE(TypeOf<std::string>::read(view));
    CHECK_FALSE(TypeOf<std::vector<uint32_t>>::read(view));
    CHECK_FALSE(TypeOf<std::optional<uint32_t>>::read(view));
    // Clang 19 cannot compare an optional tuple inside Catch2's decomposition.
    CHECK_FALSE(TypeOf<std::tuple<uint32_t>>::read(view).has_value());
    CHECK_FALSE((TypeOf<std::expected<uint32_t, uint32_t>>::read(view)));
    CHECK_FALSE((TypeOf<std::map<uint32_t, uint32_t>>::read(view)));
    CHECK_FALSE(TypeOf<CommandOutput>::read(view));
    CHECK_FALSE(TypeOf<CommandError>::read(view));
    CHECK_FALSE(TypeOf<Style>::read(view));
    CHECK_FALSE(TypeOf<Event>::read(view));
    CHECK_FALSE(TypeOf<Own<Pane>>::read(view));
    CHECK_FALSE(TypeOf<Borrow<Pane>>::read(view));

    CHECK_FALSE(
        TypeOf<std::vector<std::string>>::read(valuesOf(linker, std::vector<uint32_t> { 1 }).root(0)));
    CHECK_FALSE(
        TypeOf<std::optional<std::string>>::read(valuesOf(linker, std::optional<uint32_t> { 1 }).root(0)));
    auto const pair = valuesOf(linker, std::tuple<uint32_t, uint32_t> { 1, 2 });
    // Clang 19 cannot compare an optional tuple inside Catch2's decomposition.
    CHECK_FALSE(TypeOf<std::tuple<std::string, uint32_t>>::read(pair.root(0)).has_value());
    CHECK_FALSE(TypeOf<std::tuple<uint32_t>>::read(pair.root(0)).has_value());
    CHECK_FALSE((TypeOf<std::expected<Unit, std::string>>::read(
        valuesOf(linker, std::expected<uint32_t, std::string> { 1U }).root(0))));
    CHECK_FALSE((TypeOf<std::expected<uint32_t, uint32_t>>::read(
        valuesOf(linker, std::expected<uint32_t, std::string> { std::unexpect, "x" }).root(0))));
    CHECK((TypeOf<std::expected<uint32_t, Unit>>::read(
               valuesOf(linker, std::expected<uint32_t, Unit> { std::unexpect }).root(0))
           == std::expected<uint32_t, Unit> { std::unexpect }));
    CHECK_FALSE((TypeOf<std::map<std::string, std::string>>::read(
        valuesOf(linker, std::map<std::string, uint32_t> { { "a", 1 } }).root(0))));
    auto const output = valuesOf(linker, CommandOutput { .exitCode = 1, .output = "x" });
    CHECK_FALSE(TypeOf<WideOutput>::read(output.root(0)));
    CHECK_FALSE(TypeOf<CommandOutput>::read(valuesOf(linker, Segment {}).root(0)));
    CHECK_FALSE(TypeOf<NarrowEvent>::read(
        valuesOf(linker, Event { Case<"progress", std::tuple<uint32_t, uint32_t>> { { 1, 2 } } }).root(0)));
    CHECK(TypeOf<NarrowEvent>::read(valuesOf(linker, Event { Case<"clear", Unit> {} }).root(0))
          == NarrowEvent { Case<"clear", Unit> {} });

    // A string whose bytes are not text reads as none.
    auto const strings = builderOf(linker.types(), { linker.types().primitive(ValueKind::String) });
    auto bytes = strings->encodedString(StringEncoding::Utf8, 1);
    REQUIRE(bytes.size() == 1);
    bytes[0] = std::byte { 0xFF };
    auto const invalid = valueOf(strings->finish());
    CHECK_FALSE(TypeOf<std::string>::read(invalid.root(0)));
}

TEST_CASE("Typed.integerListsReadInOneCopy")
{
    // A list of integers reads its packed elements in one copy, each at its width: the same values the
    // elements read one by one, and none for a list of another element type, whatever its element count.
    auto linker = Linker { ComponentConfig {} };
    auto const bytes = std::vector<uint8_t> { 0, 1, 0x7F, 0x80, 0xFF };
    CHECK(TypeOf<std::vector<uint8_t>>::read(valuesOf(linker, bytes).root(0)) == bytes);
    auto const signedWords = std::vector<int32_t> { -1, 0, 1, std::numeric_limits<int32_t>::min() };
    CHECK(TypeOf<std::vector<int32_t>>::read(valuesOf(linker, signedWords).root(0)) == signedWords);
    auto const wide = std::vector<uint64_t> { 1, uint64_t { 1 } << 40 };
    CHECK(TypeOf<std::vector<uint64_t>>::read(valuesOf(linker, wide).root(0)) == wide);
    auto const signedBytes = std::vector<int8_t> { -128, -1, 0, 127 };
    CHECK(TypeOf<std::vector<int8_t>>::read(valuesOf(linker, signedBytes).root(0)) == signedBytes);
    auto const halves = std::vector<uint16_t> { 0, 0x1234, 0xFFFF };
    CHECK(TypeOf<std::vector<uint16_t>>::read(valuesOf(linker, halves).root(0)) == halves);
    auto const signedHalves = std::vector<int16_t> { -32768, -1, 32767 };
    CHECK(TypeOf<std::vector<int16_t>>::read(valuesOf(linker, signedHalves).root(0)) == signedHalves);
    auto const signedWide =
        std::vector<int64_t> { std::numeric_limits<int64_t>::min(), -1, int64_t { 1 } << 50 };
    CHECK(TypeOf<std::vector<int64_t>>::read(valuesOf(linker, signedWide).root(0)) == signedWide);
    CHECK(TypeOf<std::vector<uint8_t>>::read(valuesOf(linker, std::vector<uint8_t> {}).root(0))
          == std::vector<uint8_t> {});

    // Of another width, or another signedness at the same width: none.
    auto const words = valuesOf(linker, std::vector<uint32_t> { 1, 2 });
    CHECK_FALSE(TypeOf<std::vector<uint8_t>>::read(words.root(0)));
    CHECK_FALSE(TypeOf<std::vector<uint64_t>>::read(words.root(0)));
    CHECK_FALSE(TypeOf<std::vector<int32_t>>::read(words.root(0)));
    auto const quads = valuesOf(linker, std::vector<uint8_t> { 1, 2, 3, 4, 5, 6, 7, 8 });
    CHECK_FALSE(TypeOf<std::vector<uint32_t>>::read(quads.root(0)));
    CHECK_FALSE(TypeOf<std::vector<uint64_t>>::read(quads.root(0)));
}

TEST_CASE("Typed.hostFunctionChecksArguments")
{
    // A typed host function refuses arguments of another count or type, before its body runs.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto store = harness.store();
    auto context = HostComponentContext { store };
    auto runs = 0;
    auto const function = makeTypedHostFunction<uint32_t(std::string)>([&runs](std::string const&) noexcept {
        ++runs;
        return uint32_t { 1 };
    });
    auto const u32 = linker.types().primitive(ValueKind::U32);
    auto const results = builderOf(linker.types(), { u32 });
    auto const isArgumentMismatch = [](std::expected<void, isoline::api::HostFailure> const& outcome) {
        return !outcome.has_value()
               && outcome.error().kind == isoline::api::HostFailureKind::ArgumentMismatch;
    };
    auto const none = valueOf(builderOf(linker.types(), {})->finish());
    CHECK(isArgumentMismatch(function->call(context, none, *results)));
    CHECK(isArgumentMismatch(function->call(context, valuesOf(linker, uint32_t { 3 }), *results)));
    CHECK(runs == 0);
    REQUIRE(function->call(context, valuesOf(linker, std::string { "abc" }), *results).has_value());
    CHECK(runs == 1);
    CHECK(valueOf(results->finish()).root(0).scalar<uint32_t>() == 1);
}

TEST_CASE("Typed.directRouteChecksWhatCrosses")
{
    // The direct route checks what the Values route's builder checks: an argument that is no value of its
    // type (text that is not UTF-8, an enum or flags value past its labels) is refused before anything runs,
    // and a host result that is none is HostFailure{ResultMismatch}, which locks the store down.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto glyph = char32_t { 'x' };
    auto severity = Severity::Info;
    auto const functions = std::vector {
        defineTyped<uint32_t(std::string)>(
            linker,
            "len",
            [](std::string const& text) noexcept { return static_cast<uint32_t>(text.size()); }),
        defineTyped<uint32_t(Severity)>(
            linker, "rank", [](Severity value) noexcept { return static_cast<uint32_t>(value); }),
        defineTyped<uint32_t(Style)>(linker, "bits", [](Style value) noexcept { return value.bits; }),
        defineTyped<char32_t()>(linker, "glyph", [&glyph]() noexcept { return glyph; }),
        defineTyped<Severity()>(linker, "severity", [&severity]() noexcept { return severity; }),
    };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    relays(builder, guest, functions);
    auto const component = harness.load(builder.build());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));

    auto len = bound<uint32_t(std::string)>(instance, "len-relay");
    CHECK(valueOf(len(std::string { "a\xc3\xa9" })) == 3);
    for (auto const* const text:
         { "\xff", "a\xc3", "\xed\xa0\x80", "\xc0\xaf", "0123456789\x80", "0123456\x80" })
    {
        INFO(text);
        CHECK(failureOf(len(std::string { text })) == ComponentCallFailure::ArgumentMismatch);
    }
    auto rank = bound<uint32_t(Severity)>(instance, "rank-relay");
    CHECK(valueOf(rank(Severity::Error)) == 2);
    CHECK(failureOf(rank(static_cast<Severity>(3))) == ComponentCallFailure::ArgumentMismatch);
    auto bits = bound<uint32_t(Style)>(instance, "bits-relay");
    CHECK(valueOf(bits(Style { .bits = 0b111 })) == 0b111);
    CHECK(failureOf(bits(Style { .bits = 0b1000 })) == ComponentCallFailure::ArgumentMismatch);
    CHECK_FALSE(store.isLockedDown());

    auto glyphs = bound<char32_t()>(instance, "glyph-relay");
    CHECK(valueOf(glyphs()) == U'x');
    auto severities = bound<Severity()>(instance, "severity-relay");
    CHECK(valueOf(severities()) == Severity::Info);
    glyph = char32_t { 0xd800 };
    auto const surrogate = glyphs();
    REQUIRE(failureOf(surrogate) == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&surrogate.error().detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->kind == isoline::api::HostFailureKind::ResultMismatch);
    CHECK(store.isLockedDown());

    // A fresh store: an enum result past its labels is none of its type either.
    auto again = harness.store();
    auto other = instanceOf(again.instantiate(component, linker));
    severity = static_cast<Severity>(5);
    auto const past = bound<Severity()>(other, "severity-relay")();
    REQUIRE(failureOf(past) == ComponentCallFailure::HostFailure);
    CHECK(std::get<isoline::api::HostFailure>(past.error().detail).kind
          == isoline::api::HostFailureKind::ResultMismatch);
}

TEST_CASE("Typed.directRouteRefusesAStringPastItsLength", "[memory]")
{
    // A host string one byte past MaxStringByteLength is no string value: refused before anything runs, as
    // text that is not UTF-8, and the store stays live.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const functions = std::vector { defineTyped<uint32_t(std::string)>(
        linker, "len", [](std::string const& text) noexcept { return static_cast<uint32_t>(text.size()); }) };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    relays(builder, guest, functions);
    auto const component = harness.load(builder.build());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    auto len = bound<uint32_t(std::string)>(instance, "len-relay");

    auto const text =
        std::string(std::size_t { isoline::component::canonical::MaxStringByteLength } + 1, 'a');
    CHECK(failureOf(len(text)) == ComponentCallFailure::ArgumentMismatch);
    CHECK_FALSE(store.isLockedDown());
}

TEST_CASE("Typed.directRouteRefusesABadDiscriminant")
{
    // A guest's enum result past the enum's cases traps InvalidDiscriminant on the direct route's lift; the
    // last case lifts.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const spec = valueOf(functionType<Severity()>(linker));
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const type = guest.function(spec);
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (func (export "last") (result i32) (i32.const 2))
      (func (export "past") (result i32) (i32.const 3))))")),
                                              {});
    for (auto const* const name: { "last", "past" })
        std::ignore = builder.exportItem(
            name,
            Sort::Func,
            builder.canonLift(builder.aliasCoreExport(core, name, CoreSort::Func), {}, type));
    auto const component = harness.load(builder.build());
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    CHECK(valueOf(bound<Severity()>(instance, "last")()) == Severity::Error);
    auto const past = bound<Severity()>(instance, "past")();
    REQUIRE(failureOf(past) == ComponentCallFailure::Trap);
    CHECK(std::get<isoline::component::canonical::Trap>(past.error().detail).code
          == TrapCode::InvalidDiscriminant);
}

namespace
{

using isoline::component::binary::CanonOptionKind;

/// The trap code of a call that must have trapped (REQUIREd).
template <typename T>
[[nodiscard]] TrapCode trapCodeOf(std::expected<T, ComponentCallError> const& outcome)
{
    REQUIRE(failureOf(outcome) == ComponentCallFailure::Trap);
    return std::get<isoline::component::canonical::Trap>(outcome.error().detail).code;
}

/// Whether a crafted getter's lift names its core module's `post` as its post-return.
enum class PostReturnExport : uint8_t
{
    None,
    Post,
};

/// The canonical options of @p core's own memory and `realloc`, and its `post` as post-return when asked.
[[nodiscard]] std::vector<CanonOption> ownOptions(ComponentBuilder& builder,
                                                  uint32_t core,
                                                  PostReturnExport postReturn = PostReturnExport::None)
{
    auto options = std::vector<CanonOption> {
        option(CanonOptionKind::Memory, builder.aliasCoreExport(core, "mem", CoreSort::Memory)),
        option(CanonOptionKind::Realloc, builder.aliasCoreExport(core, "realloc", CoreSort::Func)),
    };
    if (postReturn == PostReturnExport::Post)
        options.push_back(
            option(CanonOptionKind::PostReturn, builder.aliasCoreExport(core, "post", CoreSort::Func)));
    return options;
}

/// A component of one core module, @p text, exporting `get: func() -> T` lifted from its `get` with its own
/// memory and `realloc` (its `post` as post-return when asked), and @p encoding.
template <typename T>
[[nodiscard]] std::vector<std::byte> craftedGetter(Linker& linker,
                                                   std::string_view text,
                                                   PostReturnExport postReturn = PostReturnExport::None,
                                                   CanonOptionKind encoding = CanonOptionKind::Utf8)
{
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const type = guest.function(valueOf(functionType<T()>(linker)));
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(text)), {});
    auto options = ownOptions(builder, core, postReturn);
    options.push_back(option(encoding));
    std::ignore = builder.exportItem(
        "get",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "get", CoreSort::Func), options, type));
    return builder.build();
}

/// A component exporting `take: func(elements: T) -> u32`, a list type, which returns the list's length,
/// lifted with four pages of memory and a bump `realloc`.
template <typename T>
[[nodiscard]] std::vector<std::byte> craftedTaker(Linker& linker)
{
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const type = guest.function(valueOf(functionType<uint32_t(T)>(linker)));
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (memory (export "mem") 4)
      (global $next (mut i32) (i32.const 8192))
      (func (export "realloc") (param i32 i32 i32 i32) (result i32)
        (local $at i32)
        (local.set $at (global.get $next))
        (global.set $next (i32.add (local.get $at) (local.get 3)))
        (local.get $at))
      (func (export "take") (param i32 i32) (result i32) (local.get 1)))
    )")),
                                              {});
    auto options = ownOptions(builder, core);
    std::ignore = builder.exportItem(
        "take",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "take", CoreSort::Func), options, type));
    return builder.build();
}

/// The core module of a crafted getter: one page of memory holding @p data at 2048 (a data string), a
/// `realloc` past it, and `get` returning @p result.
[[nodiscard]] std::string getterModule(std::string_view result,
                                       std::string_view data,
                                       std::string_view extra = {})
{
    return std::format(R"((module
      (memory (export "mem") 2)
      (data (i32.const 2048) "{}")
      (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 32768))
      (func (export "get") (result i32) {})
      {}))",
                       data,
                       result,
                       extra);
}

/// Lifts get() as @p T from a fresh store and returns the outcome.
template <typename T>
[[nodiscard]] std::expected<T, ComponentCallError> crafted(std::string_view result,
                                                           std::string_view data,
                                                           ComponentLimits const& limits = {},
                                                           CanonOptionKind encoding = CanonOptionKind::Utf8)
{
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const component =
        harness.load(craftedGetter<T>(linker, getterModule(result, data), PostReturnExport::None, encoding));
    auto store = harness.store(limits);
    auto instance = instanceOf(store.instantiate(component, linker));
    return bound<T()>(instance, "get")();
}

} // namespace

namespace
{

/// The outcomes of `u32(Arg)` host functions of the cap @p cap, one typed (the direct route) and one of
/// canonical::Values (the Values route), called through relays with each of @p args in turn, typed first:
/// none for a call that returned, else its trap.
template <typename Arg>
[[nodiscard]] std::vector<std::optional<TrapCode>> routeOutcomes(uint64_t cap, std::vector<Arg> const& args)
{
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto spec = valueOf(functionType<uint32_t(Arg)>(linker));
    spec.maxCallBytes = cap;
    require(
        linker.defineFunction("typed", spec, makeTypedHostFunction<uint32_t(Arg)>([](Arg const&) noexcept {
                                  return uint32_t { 1 };
                              })));
    require(linker.defineFunction("values",
                                  spec,
                                  isoline::component::api::testing::hostFunction(
                                      [](HostComponentContext&, Values const&, ValueBuilder& results)
                                          -> std::expected<void, isoline::api::HostFailure> {
                                          results.scalar(uint64_t { 1 });
                                          return {};
                                      })));
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    relays(builder,
           guest,
           std::vector { std::pair { std::string { "typed" }, spec },
                         std::pair { std::string { "values" }, spec } });
    auto const component = harness.load(builder.build());
    auto outcomes = std::vector<std::optional<TrapCode>> {};
    for (auto const* const name: { "typed-relay", "values-relay" })
    {
        for (auto const& arg: args)
        {
            auto store = harness.store();
            auto instance = instanceOf(store.instantiate(component, linker));
            auto const outcome = bound<uint32_t(Arg)>(instance, name)(Arg { arg });
            outcomes.push_back(outcome ? std::nullopt : std::optional { trapCodeOf(outcome) });
        }
    }
    return outcomes;
}

} // namespace

TEST_CASE("Typed.directRouteHoldsTheCallCap")
{
    // A host function's own cap (FunctionTypeSpec::maxCallBytes) bounds the arguments it lifts in one unit on
    // both routes, within the store's budget: each value as a Values holds it, its node, a string's range
    // and bytes, a case's payload, and a root per argument. So the same arguments pass, or trap
    // HostCallBytes, on both routes (outcomes typed first, then Values).
    using isoline::component::api::typed::detail::NodeBytes;
    using isoline::component::api::typed::detail::RangeBytes;
    using isoline::component::api::typed::detail::RootBytes;
    auto const passes = std::optional<TrapCode> {};
    auto const refused = std::optional { TrapCode::HostCallBytes };
    using Outcomes = std::vector<std::optional<TrapCode>>;

    // A 16-byte string passes neither under a cap of 16; under 16 more than its overhead, 16 bytes pass and
    // 17 do not.
    auto const strings = std::vector { std::string(16, 'a'), std::string(17, 'a') };
    CHECK((routeOutcomes(16, strings) == Outcomes { refused, refused, refused, refused }));
    constexpr auto StringOverhead = NodeBytes + RangeBytes + RootBytes;
    CHECK((routeOutcomes(16 + StringOverhead, strings) == Outcomes { passes, refused, passes, refused }));
    // A number is its node and root, even with no bytes besides.
    auto const numbers = std::vector { uint32_t { 7 } };
    CHECK((routeOutcomes(NodeBytes + RootBytes - 1, numbers) == Outcomes { refused, refused }));
    CHECK((routeOutcomes(NodeBytes + RootBytes, numbers) == Outcomes { passes, passes }));
    // A case's payload is a node more: none passes where some does not.
    auto const options = std::vector { std::optional<uint32_t> {}, std::optional<uint32_t> { 7 } };
    CHECK((routeOutcomes((2 * NodeBytes) + RootBytes - 1, options)
           == Outcomes { passes, refused, passes, refused }));
    CHECK(
        (routeOutcomes((2 * NodeBytes) + RootBytes, options) == Outcomes { passes, passes, passes, passes }));
    // A list's elements are values too: a list of one two-byte string is two nodes, two ranges and the bytes.
    // The Values route's growth slack is the one divergence: its ranges grow from one to two, holding both
    // while they move, so it needs a range more at the edge.
    auto const lists = std::vector<std::vector<std::string>> { { "ab" } };
    constexpr auto ListBytes = (2 * (NodeBytes + RangeBytes)) + RootBytes + 2;
    CHECK((routeOutcomes(ListBytes - 1, lists) == Outcomes { refused, refused }));
    CHECK((routeOutcomes(ListBytes, lists) == Outcomes { passes, refused }));
    CHECK((routeOutcomes(ListBytes + RangeBytes, lists) == Outcomes { passes, passes }));
    // A list of numbers holds them packed, at their width.
    auto const packed = std::vector<std::vector<uint32_t>> { { 1, 2, 3 } };
    constexpr auto PackedBytes = NodeBytes + RangeBytes + RootBytes + (3 * sizeof(uint32_t));
    CHECK((routeOutcomes(PackedBytes - 1, packed) == Outcomes { refused, refused }));
    CHECK((routeOutcomes(PackedBytes, packed) == Outcomes { passes, passes }));
}

TEST_CASE("Typed.directLiftTraps")
{
    // What a guest hands back on the direct route is checked as the canonical lift checks it: each case
    // returns a pointer to crafted bytes at 2048 (a list's or a string's pair, then their contents).
    using Strings = std::vector<std::string>;
    // The result pointer: misaligned, and past the memory.
    CHECK(trapCodeOf(crafted<Strings>("(i32.const 2049)", "")) == TrapCode::UnalignedPointer);
    CHECK(trapCodeOf(crafted<Strings>("(i32.const 131068)", "")) == TrapCode::OutOfBounds);
    // A list of one string: in bounds and valid, past the memory, not UTF-8, and its second of two past it.
    CHECK(
        valueOf(crafted<Strings>("(i32.const 2048)", R"(\08\08\00\00\01\00\00\00\10\08\00\00\02\00\00\00hi)"))
        == Strings { "hi" });
    CHECK(trapCodeOf(
              crafted<Strings>("(i32.const 2048)", R"(\08\08\00\00\01\00\00\00\00\00\ff\ff\04\00\00\00)"))
          == TrapCode::OutOfBounds);
    CHECK(trapCodeOf(
              crafted<Strings>("(i32.const 2048)", R"(\08\08\00\00\01\00\00\00\10\08\00\00\01\00\00\00\ff)"))
          == TrapCode::InvalidEncoding);
    using Pairs = std::vector<std::tuple<std::string, std::string>>;
    CHECK(trapCodeOf(
              crafted<Pairs>("(i32.const 2048)",
                             R"(\08\08\00\00\01\00\00\00\00\00\ff\ff\04\00\00\00\00\00\00\00\00\00\00\00)"))
          == TrapCode::OutOfBounds);
    // A list whose elements lie past the memory, and one the store's budget cannot hold.
    using Bytes = std::vector<std::tuple<uint8_t, uint8_t>>;
    CHECK(trapCodeOf(crafted<Bytes>("(i32.const 2048)", R"(\00\00\ff\ff\10\00\00\00)"))
          == TrapCode::OutOfBounds);
    CHECK(trapCodeOf(crafted<Bytes>(
              "(i32.const 2048)", R"(\00\00\00\00\64\00\00\00)", ComponentLimits { .maxLiveValueBytes = 64 }))
          == TrapCode::LiveValueBytes);
    // A map past the memory, one the budget cannot hold, and one whose key is no text.
    using Counters = std::map<std::string, int32_t>;
    CHECK(trapCodeOf(crafted<Counters>("(i32.const 2048)", R"(\00\00\ff\ff\04\00\00\00)"))
          == TrapCode::OutOfBounds);
    CHECK(trapCodeOf(crafted<Counters>(
              "(i32.const 2048)", R"(\00\00\00\00\40\00\00\00)", ComponentLimits { .maxLiveValueBytes = 64 }))
          == TrapCode::LiveValueBytes);
    CHECK(trapCodeOf(crafted<Counters>("(i32.const 2048)",
                                       R"(\08\08\00\00\01\00\00\00\14\08\00\00\01\00\00\00\05\00\00\00\ff)"))
          == TrapCode::InvalidEncoding);
    // Cases past their type's: an option's, a result's, a variant's, an enum's in a list; and a char that is
    // no scalar value.
    CHECK(trapCodeOf(crafted<std::optional<uint8_t>>("(i32.const 2048)", R"(\05)"))
          == TrapCode::InvalidDiscriminant);
    CHECK(trapCodeOf(crafted<std::expected<uint8_t, Unit>>("(i32.const 2048)", R"(\02)"))
          == TrapCode::InvalidDiscriminant);
    CHECK(trapCodeOf(crafted<JoinedNumbers>("(i32.const 2048)", R"(\07)")) == TrapCode::InvalidDiscriminant);
    CHECK(trapCodeOf(crafted<std::vector<Severity>>("(i32.const 2048)", R"(\08\08\00\00\01\00\00\00\09)"))
          == TrapCode::InvalidDiscriminant);
    CHECK(trapCodeOf(
              crafted<std::vector<char32_t>>("(i32.const 2048)", R"(\08\08\00\00\01\00\00\00\00\d8\00\00)"))
          == TrapCode::InvalidChar);
    CHECK(trapCodeOf(
              crafted<std::vector<char32_t>>("(i32.const 2048)", R"(\08\08\00\00\01\00\00\00\00\00\11\00)"))
          == TrapCode::InvalidChar);
    // A string in UTF-16 lifts as UTF-8.
    CHECK(valueOf(crafted<std::string>(
              "(i32.const 2048)", R"(\08\08\00\00\02\00\00\00h\00\e9\00)", {}, CanonOptionKind::Utf16))
          == "hé");
}

TEST_CASE("Typed.fixedListElementsTrap")
{
    // An element of a fixed-length list that does not cross ends the list: lifted from memory, lowered flat
    // into the core function's parameters, and stored within a list.
    using Pair = std::array<std::string, 2>;
    auto const config = ComponentConfig { .features = isoline::component::ComponentFeatureSet::wasi03().with(
                                              isoline::component::ComponentFeature::FixedLengthLists) };
    auto harness = ApiHarness {};
    auto linker = Linker { config };

    // Its second string lies past the memory.
    auto const getter = harness.load(
        craftedGetter<Pair>(
            linker,
            getterModule("(i32.const 2048)", R"(\10\08\00\00\02\00\00\00\00\00\ff\ff\04\00\00\00hi)")),
        config);
    auto gotten = harness.store();
    auto getting = instanceOf(gotten.instantiate(getter, linker));
    CHECK(trapCodeOf(bound<Pair()>(getting, "get")()) == TrapCode::OutOfBounds);

    // A realloc past the memory fails each string it is asked for.
    constexpr auto Faulty = std::string_view { R"((module
      (memory (export "mem") 1)
      (func (export "realloc") (param i32 i32 i32 i32) (result i32)
        (if (result i32) (i32.eq (local.get 3) (i32.const 16)) (then (i32.const 1024)) (else (i32.const 65536))))
      (func (export "take") (param i32 i32 i32 i32) (result i32) (i32.const 0))
      (func (export "list") (param i32 i32) (result i32) (i32.const 0))))" };
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const flat = guest.function(valueOf(functionType<uint32_t(Pair)>(linker)));
    auto const listed = guest.function(valueOf(functionType<uint32_t(std::vector<Pair>)>(linker)));
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(Faulty)), {});
    auto const options = ownOptions(builder, core);
    std::ignore = builder.exportItem(
        "take",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "take", CoreSort::Func), options, flat));
    std::ignore = builder.exportItem(
        "list",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "list", CoreSort::Func), options, listed));
    auto const taker = harness.load(builder.build(), config);
    auto const pair = Pair { "ab", "cd" };
    auto flatStore = harness.store();
    auto flatly = instanceOf(flatStore.instantiate(taker, linker));
    CHECK(trapCodeOf(bound<uint32_t(Pair)>(flatly, "take")(pair)) == TrapCode::OutOfBounds);
    auto listStore = harness.store();
    auto listing = instanceOf(listStore.instantiate(taker, linker));
    CHECK(trapCodeOf(bound<uint32_t(std::vector<Pair>)>(listing, "list")(std::vector { pair }))
          == TrapCode::OutOfBounds);
}

TEST_CASE("Typed.directTranscodingHoldsTheStoresCap")
{
    // A string transcoded to UTF-8 is charged at the UTF-8 it takes, which may pass what the guest's
    // encoding took: a Latin-1 string of 1000 bytes past ASCII takes 2000 in UTF-8, so a store of 2000 live
    // bytes refuses it (LiveValueBytes), and one with room for its source and its UTF-8 while it is
    // transcoded lifts it.
    auto data = std::string { R"(\08\08\00\00\e8\03\00\00)" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1000))
        data += R"(\e9)";
    auto tight = ComponentLimits {};
    tight.maxLiveValueBytes = 2000;
    CHECK(trapCodeOf(crafted<std::string>("(i32.const 2048)", data, tight, CanonOptionKind::Latin1Utf16))
          == TrapCode::LiveValueBytes);
    auto roomy = ComponentLimits {};
    roomy.maxLiveValueBytes = 4000;
    auto const text =
        valueOf(crafted<std::string>("(i32.const 2048)", data, roomy, CanonOptionKind::Latin1Utf16));
    CHECK(text.size() == 2000);
    CHECK(text.starts_with("\xc3\xa9"));
}

TEST_CASE("Typed.directTranscodingChargesItsCapacity")
{
    // A transcoded string's UTF-8 is charged at the capacity its one reservation got, not at its size: the
    // least budget that lifts é in Latin-1 is the one that lifts it in UTF-8, less the UTF-8 source's two
    // bytes, plus the Latin-1 source's one and the capacity of a string reserved for two.
    auto const leastBudget = [](std::string_view data, CanonOptionKind encoding) {
        for (auto const budget: std::views::iota(uint64_t { 1 }, uint64_t { 4096 }))
        {
            auto limits = ComponentLimits {};
            limits.maxLiveValueBytes = budget;
            if (crafted<std::string>("(i32.const 2048)", data, limits, encoding).has_value())
                return budget;
        }
        FAIL("no budget up to 4 KiB lifts the string");
        return uint64_t { 0 };
    };
    auto const utf8 = leastBudget(R"(\08\08\00\00\02\00\00\00\c3\a9)", CanonOptionKind::Utf8);
    auto const latin1 = leastBudget(R"(\08\08\00\00\01\00\00\00\e9)", CanonOptionKind::Latin1Utf16);
    auto reserved = std::string {};
    reserved.reserve(2);
    CHECK(latin1 == utf8 - 2 + 1 + reserved.capacity());
}

TEST_CASE("Typed.directResultHoldsTheStoresCap")
{
    // A result is charged as a Values holding it would be, even with no bytes besides its node and root: a
    // number lifts within a store of 28 live bytes and not one of 27 (LiveValueBytes).
    constexpr auto Fixed =
        isoline::component::api::typed::detail::NodeBytes + isoline::component::api::typed::detail::RootBytes;
    auto tight = ComponentLimits {};
    tight.maxLiveValueBytes = Fixed - 1;
    CHECK(trapCodeOf(crafted<uint32_t>("(i32.const 7)", "", tight)) == TrapCode::LiveValueBytes);
    auto exact = ComponentLimits {};
    exact.maxLiveValueBytes = Fixed;
    CHECK(valueOf(crafted<uint32_t>("(i32.const 7)", "", exact)) == 7);
}

TEST_CASE("Typed.directPostReturnTraps")
{
    // The post-return of a direct call runs after the lift, and its trap ends the call.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const component = harness.load(
        craftedGetter<std::vector<uint8_t>>(linker,
                                            getterModule("(i32.const 2048)",
                                                         R"(\08\08\00\00\01\00\00\00\2a)",
                                                         R"((func (export "post") (param i32) unreachable))"),
                                            PostReturnExport::Post));
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    CHECK(trapCodeOf(bound<std::vector<uint8_t>()>(instance, "get")()) == TrapCode::Core);
    CHECK(store.isLockedDown());
}

namespace
{

/// A component whose `realloc` fails once armed (`arm(n)` lets n more allocations through, then each returns
/// a block past the memory): `relay: func(e: event) -> event` through the host's echo,
/// `count: func(b: list<u8>) -> u32` through the host's len, `measure: func(s: option<string>) -> u32`
/// through the host's size, and `arm: func(n: u32)`.
[[nodiscard]] std::vector<std::byte> faultyRelayComponent(Linker& linker,
                                                          FunctionTypeSpec const& echo,
                                                          FunctionTypeSpec const& len,
                                                          FunctionTypeSpec const& size)
{
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const echoType = guest.function(echo);
    auto const lenType = guest.function(len);
    auto const armType = guest.function(valueOf(functionType<void(uint32_t)>(linker)));
    auto const echoImport = builder.import("echo", ExternDesc { .sort = Sort::Func, .index = echoType });
    auto const lenImport = builder.import("len", ExternDesc { .sort = Sort::Func, .index = lenType });
    auto const sizeType = guest.function(size);
    auto const sizeImport = builder.import("size", ExternDesc { .sort = Sort::Func, .index = sizeType });
    // The memory and its realloc are an instance of their own, which the lowered imports and the lifts share.
    auto const memory = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (memory (export "mem") 4)
      (global $next (mut i32) (i32.const 8192))
      (global $left (mut i32) (i32.const -1))
      (func (export "arm") (param i32) (global.set $left (local.get 0)))
      (func (export "realloc") (param i32 i32 i32 i32) (result i32)
        (local $at i32)
        (if (i32.eqz (global.get $left)) (then (return (i32.const 262144))))
        (global.set $left (i32.sub (global.get $left) (i32.const 1)))
        (local.set $at (i32.and (i32.add (global.get $next) (i32.const 7)) (i32.const -8)))
        (global.set $next (i32.add (local.get $at) (local.get 3)))
        (local.get $at))))")),
                                                {});
    auto const options = ownOptions(builder, memory);
    auto const lowered = builder.coreInlineExports({
        CoreInlineExport {
            .name = "echo", .sort = CoreSort::Func, .index = builder.canonLower(echoImport, options) },
        CoreInlineExport {
            .name = "len", .sort = CoreSort::Func, .index = builder.canonLower(lenImport, options) },
        CoreInlineExport {
            .name = "size", .sort = CoreSort::Func, .index = builder.canonLower(sizeImport, options) },
    });
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (import "h" "echo" (func $echo (param i32 i32)))
      (import "h" "len" (func $len (param i32 i32) (result i32)))
      (import "h" "size" (func $size (param i32 i32 i32) (result i32)))
      (func (export "relay") (param i32) (result i32)
        (call $echo (local.get 0) (i32.const 4096))
        (i32.const 4096))
      (func (export "count") (param i32 i32) (result i32) (call $len (local.get 0) (local.get 1)))
      (func (export "measure") (param i32 i32 i32) (result i32)
        (call $size (local.get 0) (local.get 1) (local.get 2)))))")),
                                              { { "h", lowered } });
    std::ignore = builder.exportItem(
        "relay",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "relay", CoreSort::Func), options, echoType));
    std::ignore = builder.exportItem(
        "count",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "count", CoreSort::Func), options, lenType));
    std::ignore = builder.exportItem(
        "measure",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(core, "measure", CoreSort::Func), options, sizeType));
    std::ignore = builder.exportItem(
        "arm",
        Sort::Func,
        builder.canonLift(builder.aliasCoreExport(memory, "arm", CoreSort::Func), {}, armType));
    return builder.build();
}

} // namespace

TEST_CASE("Typed.directLowerFailsAtEveryRealloc")
{
    // A realloc that returns a block past the memory fails the lowering at whatever point it comes: each
    // of an export's arguments (a spilled tuple, its lists and strings, a list of integers) and each of a
    // host function's results, all of them on the direct route. The call traps OutOfBounds and the store
    // locks down; with enough allocations let through, it succeeds.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const echo = defineTyped<Event(Event)>(linker, "echo", [](Event event) noexcept { return event; });
    auto const size = defineTyped<uint32_t(std::optional<std::string>)>(
        linker, "size", [](std::optional<std::string> const& text) noexcept {
            return static_cast<uint32_t>(text ? text->size() : 0);
        });
    auto const len = defineTyped<uint32_t(std::vector<uint8_t>)>(
        linker, "len", [](std::vector<uint8_t> const& bytes) noexcept {
            return static_cast<uint32_t>(bytes.size());
        });
    auto const component = harness.load(faultyRelayComponent(linker, echo.second, len.second, size.second));
    auto const event = sampleEvents().front();
    auto failures = 0;
    for (auto const allowed: std::views::iota(uint32_t { 0 }, uint32_t { 64 }))
    {
        INFO(allowed);
        auto store = harness.store();
        auto instance = instanceOf(store.instantiate(component, linker));
        REQUIRE(bound<void(uint32_t)>(instance, "arm")(allowed).has_value());
        auto const relayed = bound<Event(Event)>(instance, "relay")(event);
        if (relayed)
        {
            CHECK(*relayed == event);
            break;
        }
        CHECK(trapCodeOf(relayed) == TrapCode::OutOfBounds);
        CHECK(store.isLockedDown());
        ++failures;
    }
    CHECK(failures > 10);
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    REQUIRE(bound<void(uint32_t)>(instance, "arm")(0U).has_value());
    CHECK(trapCodeOf(bound<uint32_t(std::vector<uint8_t>)>(instance, "count")(std::vector<uint8_t>(8, 1)))
          == TrapCode::OutOfBounds);
    // A variant's payload passed flat: its string's realloc fails as well.
    auto measured = harness.store();
    auto measuring = instanceOf(measured.instantiate(component, linker));
    REQUIRE(bound<void(uint32_t)>(measuring, "arm")(0U).has_value());
    CHECK(trapCodeOf(bound<uint32_t(std::optional<std::string>)>(measuring, "measure")(
              std::optional<std::string> { "abc" }))
          == TrapCode::OutOfBounds);
}

namespace
{

/// A component importing each of @p imports from the host and exporting each name of @p exports as a
/// function of @p exportType (`func()` when none) lifted from the core function of that name in @p text,
/// which imports them from "h" by name and has its own memory and realloc.
[[nodiscard]] std::vector<std::byte> craftedCaller(
    Linker& linker,
    std::vector<std::pair<std::string, FunctionTypeSpec>> const& imports,
    std::vector<std::string_view> const& exports,
    std::string_view text,
    std::optional<FunctionTypeSpec> const& exportType = std::nullopt)
{
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const memory = builder.coreInstantiate(builder.coreModule(coreModule(R"((module
      (memory (export "mem") 1)
      (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 32768))))")),
                                                {});
    auto const options = ownOptions(builder, memory);
    auto lowered = std::vector<CoreInlineExport> {};
    for (auto const& [name, spec]: imports)
    {
        auto const imported =
            builder.import(name, ExternDesc { .sort = Sort::Func, .index = guest.function(spec) });
        lowered.push_back(CoreInlineExport {
            .name = name, .sort = CoreSort::Func, .index = builder.canonLower(imported, options) });
    }
    lowered.push_back(CoreInlineExport { .name = "mem",
                                         .sort = CoreSort::Memory,
                                         .index = builder.aliasCoreExport(memory, "mem", CoreSort::Memory) });
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(text)),
                                              { { "h", builder.coreInlineExports(lowered) } });
    auto const run = guest.function(exportType ? *exportType : valueOf(functionType<void()>(linker)));
    for (auto const name: exports)
        std::ignore = builder.exportItem(
            std::string { name },
            Sort::Func,
            builder.canonLift(builder.aliasCoreExport(core, std::string { name }, CoreSort::Func), {}, run));
    return builder.build();
}

} // namespace

namespace
{

/// Interrupts its store at the first poll of the host's bulk work: a component call's copy.
class InterruptOnBulk final: public isoline::api::IPollObserver
{
  public:
    void onPoll(isoline::runtime::PollSite site) noexcept override
    {
        if (site == isoline::runtime::PollSite::HostBulk && interrupter != nullptr)
            interrupter->interrupt();
    }

    std::shared_ptr<isoline::api::Interrupter> interrupter {}; ///< The store's, set once it exists.
};

} // namespace

TEST_CASE("Typed.directBulkCopiesPoll")
{
    // The direct route's copies poll for every api::BulkPollBytes they move, as the canonical ones do, so an
    // interrupt ends them: a long string and a long list of integers lowered, and a long list lifted.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto const echo = defineTyped<Event(Event)>(linker, "echo", [](Event event) noexcept { return event; });
    auto const size = defineTyped<uint32_t(std::optional<std::string>)>(
        linker, "size", [](std::optional<std::string> const& text) noexcept {
            return static_cast<uint32_t>(text ? text->size() : 0);
        });
    auto const len = defineTyped<uint32_t(std::vector<uint8_t>)>(
        linker, "len", [](std::vector<uint8_t> const& bytes) noexcept {
            return static_cast<uint32_t>(bytes.size());
        });
    auto const faulty = harness.load(faultyRelayComponent(linker, echo.second, len.second, size.second));
    auto const getter = harness.load(craftedGetter<std::vector<uint8_t>>(
        linker, getterModule("(i32.const 2048)", R"(\00\00\00\00\70\11\01\00)")));
    auto const interrupted = [&](auto const& component, auto const& call) {
        auto observer = InterruptOnBulk {};
        auto store = ComponentStore { harness.engine, harness.allocator, ComponentConfig {}, &observer };
        observer.interrupter = store.interrupter();
        auto instance = instanceOf(store.instantiate(component, linker));
        return failureOf(call(instance)) == ComponentCallFailure::Interrupted;
    };
    auto event = std::get<0>(sampleEvents().front());
    event.value.text = std::string(100 << 10, 'a');
    CHECK(interrupted(
        faulty, [&](auto& instance) { return bound<Event(Event)>(instance, "relay")(Event { event }); }));
    CHECK(interrupted(faulty, [](auto& instance) {
        return bound<uint32_t(std::vector<uint8_t>)>(instance, "count")(std::vector<uint8_t>(128 << 10, 1));
    }));
    CHECK(
        interrupted(getter, [](auto& instance) { return bound<std::vector<uint8_t>()>(instance, "get")(); }));

    // A list of tuples copies element by element through a scratch buffer, polled per buffer: lowered into
    // a guest that only counts them, and lifted from a getter's 34816 pairs (68 KiB).
    using Pairs = std::vector<std::tuple<uint8_t, uint8_t>>;
    auto const taker = harness.load(craftedTaker<Pairs>(linker));
    auto const pairGetter = harness.load(
        craftedGetter<Pairs>(linker, getterModule("(i32.const 2048)", R"(\00\00\00\00\00\88\00\00)")));
    auto const many = Pairs(64 << 10, std::tuple<uint8_t, uint8_t> { 1, 2 });
    CHECK(interrupted(taker, [&](auto& instance) { return bound<uint32_t(Pairs)>(instance, "take")(many); }));
    CHECK(interrupted(pairGetter, [](auto& instance) { return bound<Pairs()>(instance, "get")(); }));
    // Uninterrupted, both move every pair.
    auto store = harness.store();
    auto took = instanceOf(store.instantiate(taker, linker));
    CHECK(valueOf(bound<uint32_t(Pairs)>(took, "take")(many)) == many.size());
    auto got = instanceOf(store.instantiate(pairGetter, linker));
    CHECK(valueOf(bound<Pairs()>(got, "get")()).size() == 0x8800);
}

TEST_CASE("Typed.directTranscodingPolls")
{
    // A string lifted in UTF-16 is copied, polling every api::BulkPollBytes, then converted to UTF-8, which
    // polls as often: a long string's lift ends within a granule of an interrupt (spec §7), counted here by
    // its polls, which no timing changes. 2 MiB of U+6161 take 32 granules to copy and as many to convert.
    constexpr auto CodeUnits = uint32_t { 1 } << 20;
    constexpr auto Granules = (uint64_t { CodeUnits } * 2) / isoline::api::BulkPollBytes;
    struct CountingBulkPolls final: isoline::api::IPollObserver
    {
        void onPoll(isoline::runtime::PollSite site) noexcept override
        {
            if (site == isoline::runtime::PollSite::HostBulk)
                ++polls;
        }

        uint64_t polls = 0; ///< The host's bulk polls.
    };
    auto harness = ApiHarness {};
    auto const component = harness.load(isoline::component::runtime::testing::longUtf16Getter(CodeUnits));
    auto observer = CountingBulkPolls {};
    auto limits = ComponentLimits {};
    limits.maxLiveValueBytes = uint64_t { 64 } << 20;
    auto store =
        ComponentStore { harness.engine, harness.allocator, ComponentConfig { .limits = limits }, &observer };
    auto instance = instanceOf(store.instantiate(component, Linker { ComponentConfig {} }));
    auto const text = valueOf(bound<std::string()>(instance, "get")());
    CHECK(text.size() == std::size_t { CodeUnits } * 3);
    CHECK(text.starts_with("\xe6\x85\xa1"));
    CHECK(observer.polls >= (2 * Granules) - 1);
    // Interrupted at the first poll past the copy's, the conversion ends the call.
    struct InterruptAfter final: isoline::api::IPollObserver
    {
        void onPoll(isoline::runtime::PollSite site) noexcept override
        {
            if (site == isoline::runtime::PollSite::HostBulk && ++polls == after && interrupter != nullptr)
                interrupter->interrupt();
        }

        uint64_t after = 0;                                        ///< The poll that interrupts.
        uint64_t polls = 0;                                        ///< The host's bulk polls so far.
        std::shared_ptr<isoline::api::Interrupter> interrupter {}; ///< The store's.
    };
    auto interrupting = InterruptAfter {};
    interrupting.after = Granules + 1;
    auto interrupted = ComponentStore {
        harness.engine, harness.allocator, ComponentConfig { .limits = limits }, &interrupting
    };
    interrupting.interrupter = interrupted.interrupter();
    auto other = instanceOf(interrupted.instantiate(component, Linker { ComponentConfig {} }));
    CHECK(failureOf(bound<std::string()>(other, "get")()) == ComponentCallFailure::Interrupted);
}

TEST_CASE("Typed.stackPerDirectReentryHop", "[.][measure]")
{
    // Prints what one hop of P9's re-entry shape costs of the stack in this build, for docs/embedding.md's
    // table: a guest calling a typed host function that calls back into the guest on the direct route
    // (TypedFunction, ComponentInstance::callDirect()), between depth 10 and 40.
    constexpr auto Shallow = uint32_t { 10 };
    constexpr auto Deep = uint32_t { 40 };
    auto const engine = GENERATE(from_range(isoline::component::runtime::testing::enginesWithCompiled()));
    auto harness = ApiHarness { engine };
    auto linker = Linker { ComponentConfig {} };
    auto rec = std::optional<TypedFunction<uint32_t(uint32_t)>> {};
    auto probed = std::uintptr_t { 0 };
    auto const imports = std::vector {
        defineTyped<uint32_t(uint32_t)>(
            linker, "relay", [&](uint32_t depth) noexcept { return (*rec)(depth).value_or(0); }),
        defineTyped<void()>(
            linker,
            "probe",
            [&]() noexcept { probed = isoline::component::runtime::testing::stackAddress(); }),
    };
    auto const component = harness.load(craftedCaller(linker,
                                                      imports,
                                                      { "rec" },
                                                      R"((module
      (import "h" "relay" (func $relay (param i32) (result i32)))
      (import "h" "probe" (func $probe))
      (func (export "rec") (param i32) (result i32)
        (if (result i32) (i32.eqz (local.get 0))
          (then (call $probe) (i32.const 0))
          (else (call $relay (i32.sub (local.get 0) (i32.const 1))))))))",
                                                      valueOf(functionType<uint32_t(uint32_t)>(linker))));
    auto store = harness.store();
    auto instance = instanceOf(store.instantiate(component, linker));
    rec.emplace(bound<uint32_t(uint32_t)>(instance, "rec"));
    STATIC_REQUIRE(isoline::component::api::typed::detail::SignatureTraits<uint32_t(uint32_t)>::isDirect());
    auto top = std::uintptr_t { 0 };
    auto shallow = std::uintptr_t { 0 };
    auto deep = std::uintptr_t { 0 };
    auto atZero = std::uintptr_t { 0 };
    auto succeeded = true;
    isoline::component::runtime::testing::runOnStack(std::size_t { 64 } << 20, [&] {
        top = isoline::component::runtime::testing::stackAddress();
        succeeded = (*rec)(0).has_value();
        atZero = probed;
        succeeded = succeeded && (*rec)(Shallow).has_value();
        shallow = probed;
        succeeded = succeeded && (*rec)(Deep).has_value();
        deep = probed;
    });
    REQUIRE(succeeded);
    REQUIRE(shallow > deep);
    REQUIRE(top > atZero);
    std::cout << std::format("direct re-entry hop ({}): {} bytes per hop, {} bytes base\n",
                             static_cast<int>(engine),
                             (shallow - deep) / (Deep - Shallow),
                             top - atZero);
}

TEST_CASE("Typed.directHostLiftTraps")
{
    // What a guest passes a typed host function on the direct route is checked as the canonical lift checks
    // it: a case past an option's, a result's or a variant's passed flat; a parameter tuple past the memory
    // or misaligned; a result pointer past it or misaligned. A host that swallowed a trap of a call it made
    // fails its own call, and a body returning its result in an expected passes it on.
    auto harness = ApiHarness {};
    auto linker = Linker { ComponentConfig {} };
    auto boom = std::optional<TypedFunction<void()>> {};
    auto const imports = std::vector {
        defineTyped<void(std::optional<uint8_t>)>(linker, "opt", [](std::optional<uint8_t>) noexcept {}),
        defineTyped<void(std::expected<uint8_t, Unit>)>(
            linker, "res", [](std::expected<uint8_t, Unit>) noexcept {}),
        defineTyped<void(JoinedNumbers)>(linker, "var", [](JoinedNumbers) noexcept {}),
        defineTyped<Event(Event)>(linker, "echo", [](Event event) noexcept { return event; }),
        defineTyped<void()>(linker,
                            "swallow",
                            [&boom]() noexcept {
                                REQUIRE(boom.has_value());
                                std::ignore = (*boom)();
                            }),
        defineTyped<uint32_t()>(
            linker,
            "seven",
            []() noexcept -> std::expected<uint32_t, isoline::api::HostFailure> { return 7; }),
    };
    auto const exports = std::vector<std::string_view> { "opt",
                                                         "res",
                                                         "var",
                                                         "echo-args",
                                                         "echo-result",
                                                         "echo-args-misaligned",
                                                         "echo-result-misaligned",
                                                         "boom",
                                                         "swallow",
                                                         "seven" };
    auto const component = harness.load(craftedCaller(linker, imports, exports, R"((module
      (import "h" "opt" (func $opt (param i32 i32)))
      (import "h" "res" (func $res (param i32 i32)))
      (import "h" "var" (func $var (param i32 i64)))
      (import "h" "echo" (func $echo (param i32 i32)))
      (import "h" "swallow" (func $swallow))
      (import "h" "seven" (func $seven (result i32)))
      (import "h" "mem" (memory 1))
      (func (export "opt") (call $opt (i32.const 5) (i32.const 0)))
      (func (export "res") (call $res (i32.const 2) (i32.const 0)))
      (func (export "var") (call $var (i32.const 7) (i64.const 0)))
      (func (export "echo-args") (call $echo (i32.const 65520) (i32.const 4096)))
      (func (export "echo-result") (call $echo (i32.const 0) (i32.const 65528)))
      (func (export "echo-args-misaligned") (call $echo (i32.const 4097) (i32.const 8192)))
      (func (export "echo-result-misaligned") (call $echo (i32.const 0) (i32.const 8193)))
      (func (export "boom") unreachable)
      (func (export "swallow") (call $swallow))
      (func (export "seven") (if (i32.ne (call $seven) (i32.const 7)) (then unreachable)))))"));
    auto const expected = std::vector<std::pair<std::string_view, TrapCode>> {
        { "opt", TrapCode::InvalidDiscriminant },
        { "res", TrapCode::InvalidDiscriminant },
        { "var", TrapCode::InvalidDiscriminant },
        { "echo-args", TrapCode::OutOfBounds },
        { "echo-result", TrapCode::OutOfBounds },
        { "echo-args-misaligned", TrapCode::UnalignedPointer },
        { "echo-result-misaligned", TrapCode::UnalignedPointer },
    };
    for (auto const& [name, code]: expected)
    {
        INFO(name);
        auto store = harness.store();
        auto instance = instanceOf(store.instantiate(component, linker));
        CHECK(trapCodeOf(bound<void()>(instance, name)()) == code);
        CHECK(store.isLockedDown());
    }
    {
        auto store = harness.store();
        auto instance = instanceOf(store.instantiate(component, linker));
        CHECK(bound<void()>(instance, "seven")().has_value());
        boom.emplace(bound<void()>(instance, "boom"));
        CHECK(trapCodeOf(bound<void()>(instance, "swallow")()) == TrapCode::CannotEnter);
        boom.reset();
    }
}

namespace
{

/// A core module with a memory that grows and moves: `grow` adds a page, and `realloc` adds the pages each
/// block it returns needs, and one more, returning the first new page's start, so that every block a lowering
/// asks for moves the memory.
constexpr auto GrowingMemoryModule = R"((module
  (memory (export "mem") 1)
  (func (export "grow") (drop (memory.grow (i32.const 1))))
  (func (export "realloc") (param i32 i32 i32 i32) (result i32)
    (i32.mul (memory.grow (i32.add (i32.shr_u (local.get 3) (i32.const 16)) (i32.const 1))) (i32.const 65536))))
)";

/// Which canonical options a lift of grownCaller() takes.
enum class GrownOptions : uint8_t
{
    None,   ///< None: its values pass flat.
    Memory, ///< The growing memory and its `realloc`.
};

/// One export of grownCaller(): `name`, of `type`, lifted from the core function of that name of the
/// caller module.
struct GrownExport
{
    std::string_view name;
    FunctionTypeSpec type;
    GrownOptions options = GrownOptions::Memory;
};

/// A component whose core module @p text imports @p imports from "h", lowered with the growing memory's
/// options, and that memory as "h" "mem"; it exports `grow` (the memory's, func()) and each of @p exports.
[[nodiscard]] std::vector<std::byte> grownCaller(
    Linker& linker,
    std::vector<std::pair<std::string, FunctionTypeSpec>> const& imports,
    std::vector<GrownExport> const& exports,
    std::string_view text)
{
    auto builder = ComponentBuilder {};
    auto guest = GuestTypes { builder, linker.types() };
    auto const memory = builder.coreInstantiate(builder.coreModule(coreModule(GrowingMemoryModule)), {});
    auto const options = ownOptions(builder, memory);
    auto lowered = std::vector<CoreInlineExport> {};
    for (auto const& [name, spec]: imports)
    {
        auto const imported =
            builder.import(name, ExternDesc { .sort = Sort::Func, .index = guest.function(spec) });
        lowered.push_back(CoreInlineExport {
            .name = name, .sort = CoreSort::Func, .index = builder.canonLower(imported, options) });
    }
    lowered.push_back(CoreInlineExport { .name = "mem",
                                         .sort = CoreSort::Memory,
                                         .index = builder.aliasCoreExport(memory, "mem", CoreSort::Memory) });
    auto const core = builder.coreInstantiate(builder.coreModule(coreModule(text)),
                                              { { "h", builder.coreInlineExports(lowered) } });
    std::ignore =
        builder.exportItem("grow",
                           Sort::Func,
                           builder.canonLift(builder.aliasCoreExport(memory, "grow", CoreSort::Func),
                                             {},
                                             guest.function(valueOf(functionType<void()>(linker)))));
    for (auto const& row: exports)
        std::ignore = builder.exportItem(
            std::string { row.name },
            Sort::Func,
            builder.canonLift(builder.aliasCoreExport(core, std::string { row.name }, CoreSort::Func),
                              row.options == GrownOptions::Memory ? options : std::vector<CanonOption> {},
                              guest.function(row.type)));
    return builder.build();
}

/// The caller module of the grown-memory tests: `run` calls the host's `pair` for a spilled result at 512
/// and returns its first field plus 1000 times its second; `total` sums the bytes of a list of strings.
constexpr auto GrownCallerModule = R"((module
  (import "h" "pair" (func $pair (param i32)))
  (import "h" "mem" (memory 1))
  (func (export "run") (result i32)
    (call $pair (i32.const 512))
    (i32.add (i32.load (i32.const 512)) (i32.mul (i32.load (i32.const 516)) (i32.const 1000))))
  (func (export "total") (param $list i32) (param $count i32) (result i32)
    (local $sum i32) (local $index i32) (local $at i32) (local $length i32) (local $byte i32)
    (block $done (loop $strings
      (br_if $done (i32.ge_u (local.get $index) (local.get $count)))
      (local.set $at (i32.load (i32.add (local.get $list) (i32.mul (local.get $index) (i32.const 8)))))
      (local.set $length
        (i32.load offset=4 (i32.add (local.get $list) (i32.mul (local.get $index) (i32.const 8)))))
      (local.set $byte (i32.const 0))
      (block $read (loop $bytes
        (br_if $read (i32.ge_u (local.get $byte) (local.get $length)))
        (local.set $sum (i32.add (local.get $sum) (i32.load8_u (i32.add (local.get $at) (local.get $byte)))))
        (local.set $byte (i32.add (local.get $byte) (i32.const 1)))
        (br $bytes)))
      (local.set $index (i32.add (local.get $index) (i32.const 1)))
      (br $strings)))
    (local.get $sum)))
)";

/// The grown-memory world: a host `pair` whose body calls the guest's `grow` first, and the caller module's
/// exports.
struct GrownWorld
{
    GrownWorld()
    {
        auto const imports = std::vector {
            defineTyped<std::tuple<uint32_t, uint32_t>()>(linker,
                                                          "pair",
                                                          [this]() noexcept {
                                                              // Re-enters the store, which grows and moves
                                                              // the memory the result is lowered into.
                                                              REQUIRE(grow.has_value());
                                                              REQUIRE((*grow)().has_value());
                                                              return std::tuple { uint32_t { 7 },
                                                                                  uint32_t { 9 } };
                                                          }),
        };
        component.emplace(harness.load(grownCaller(
            linker,
            imports,
            { GrownExport { .name = "run",
                            .type = valueOf(functionType<uint32_t()>(linker)),
                            .options = GrownOptions::None },
              GrownExport { .name = "total",
                            .type = valueOf(functionType<uint32_t(std::vector<std::string>)>(linker)) } },
            GrownCallerModule)));
    }

    ApiHarness harness {};
    Linker linker { ComponentConfig {} };
    std::optional<TypedFunction<void()>> grow {}; ///< The guest's grow, bound once instantiated.
    std::optional<isoline::component::api::Component> component {};
};

} // namespace

TEST_CASE("Typed.directHostResultFollowsAGrownMemory")
{
    // A typed host function's body may re-enter the store, whose guest code may grow and move the caller's
    // memory: its spilled result, lowered where the caller pointed with no `realloc`, lands in the memory as
    // it is after the body, not as it was before.
    auto world = GrownWorld {};
    auto store = world.harness.store();
    auto instance = instanceOf(store.instantiate(*world.component, world.linker));
    world.grow.emplace(bound<void()>(instance, "grow"));
    auto run = bound<uint32_t()>(instance, "run");
    CHECK(valueOf(run()) == 9007);
    CHECK(valueOf(run()) == 9007);
    world.grow.reset();
}

TEST_CASE("Typed.directLoweringFollowsAGrowingRealloc")
{
    // Every `realloc` a lowering calls may grow and move the callee's memory: each string of a list, and
    // the list's own block, lands in the memory as it is after the `realloc` that made room for it; a string
    // longer than one poll granule is copied a granule at a time.
    auto world = GrownWorld {};
    auto store = world.harness.store();
    auto instance = instanceOf(store.instantiate(*world.component, world.linker));
    auto total = bound<uint32_t(std::vector<std::string>)>(instance, "total");
    auto const strings = std::vector<std::string> {
        "ab", "cde", std::string(300, 'z'), std::string(isoline::api::BulkPollBytes + 10, 'y')
    };
    auto expected = uint32_t { 0 };
    for (auto const& text: strings)
        for (auto const byte: text)
            expected += static_cast<uint8_t>(byte);
    CHECK(valueOf(total(strings)) == expected);
}

namespace
{

/// Calls GrownWorld's run on the direct route, with a lift that runs @p body(store, instance): the caller's
/// code, which may not reach the store.
template <typename Body>
void runDirectlyLiftingWith(GrownWorld& world, Body body)
{
    auto store = world.harness.store();
    auto instance = instanceOf(store.instantiate(*world.component, world.linker));
    auto const run = instance.function("run");
    REQUIRE((run.has_value() && run->has_value()));
    using Traits = isoline::component::api::typed::detail::SignatureTraits<uint32_t()>;
    auto const plan = instance.planDirect(**run, Traits::coreSignature(), Traits::scratchDepth());
    REQUIRE(plan.has_value());
    auto results = std::array<isoline::api::Value, 1> {};
    auto lower = [](isoline::component::canonical::LiftContext&)
        -> std::expected<void, isoline::component::runtime::CallError> {
        return {};
    };
    auto lift = [&](isoline::component::canonical::LiftContext&)
        -> std::expected<void, isoline::component::runtime::CallError> {
        body(store, instance);
        return {};
    };
    world.grow.emplace(bound<void()>(instance, "grow"));
    std::ignore =
        instance.callDirect(**run,
                            *plan,
                            isoline::component::runtime::DirectValues { .args = {}, .results = results },
                            lower,
                            lift);
}

} // namespace

TEST_CASE("Typed.directCallerCodeReenteringIsAContractViolation", "[.contract]")
{
    // A direct call's lowering and lifting are the caller's code, run on the call's behalf through a view of
    // the callee's memory: calling into the store from them, here an export that grows that memory, ends the
    // process (ComponentStore::enterCall()). Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_direct_caller_code_reenters).
    isoline::runtime::testing::ReportedContractChecks const checks;
    auto world = GrownWorld {};
    runDirectlyLiftingWith(world, [&](ComponentStore&, ComponentInstance& instance) {
        std::ignore = bound<void()>(instance, "grow")();
    });
    FAIL("a direct call's lift called into the store");
}

TEST_CASE("Typed.directCallerCodeDroppingIsAContractViolation", "[.contract]")
{
    // A drop from a direct call's lifting is a way into the store as a call is, held to the same contract
    // (runtime::ComponentStore::requireOutsideCallerCode()). Hidden: CTest runs it alone and expects the
    // report (isoline_component_contract_direct_caller_code_drops).
    isoline::runtime::testing::ReportedContractChecks const checks;
    auto world = GrownWorld {};
    runDirectlyLiftingWith(world, [](ComponentStore& store, ComponentInstance&) {
        std::ignore = store.drop(isoline::component::canonical::ResourceValue {});
    });
    FAIL("a direct call's lift dropped a resource");
}

TEST_CASE("Typed.directCallerCodeMakingAHostResourceIsAContractViolation", "[.contract]")
{
    // As a drop: making a host resource from a direct call's lifting. Hidden: CTest runs it alone and expects
    // the report (isoline_component_contract_direct_caller_code_makes_host_resource).
    isoline::runtime::testing::ReportedContractChecks const checks;
    auto world = GrownWorld {};
    runDirectlyLiftingWith(world, [](ComponentStore& store, ComponentInstance&) {
        std::ignore = store.hostResource(isoline::component::api::HostResourceType { "r", nullptr },
                                         1,
                                         isoline::component::canonical::Ownership::Own);
    });
    FAIL("a direct call's lift made a host resource");
}

TEST_CASE("Typed.nestedHandlesTakeTheValuesRoute")
{
    // A handle nested in a list or an option is a handle all the same: a signature holding one is no direct
    // one, and its function has no direct plan, so its calls push the Task the handle may observe.
    STATIC_REQUIRE_FALSE(isoline::component::api::typed::detail::SignatureTraits<uint32_t(
                             std::vector<Own<Pane>>)>::isDirect());
    STATIC_REQUIRE_FALSE(isoline::component::api::typed::detail::SignatureTraits<uint32_t(
                             std::optional<Borrow<Pane>>)>::isDirect());
    auto world = PaneWorld {};
    auto store = world.store();
    auto instance = instanceOf(store.instantiate(*world.component, world.linker));
    for (auto const name: { std::string_view { "count-relay" }, std::string_view { "maybe-relay" } })
    {
        INFO(name);
        auto const function = instance.function(name);
        REQUIRE((function.has_value() && function->has_value()));
        CHECK_FALSE(instance.planDirect(**function, {}, 0).has_value());
    }
    auto count = bound<uint32_t(std::vector<Own<Pane>>)>(instance, "count-relay");
    CHECK(valueOf(count(std::vector<Own<Pane>> {})) == 0);
    auto maybe = bound<uint32_t(std::optional<Borrow<Pane>>)>(instance, "maybe-relay");
    CHECK(valueOf(maybe(std::optional<Borrow<Pane>> {})) == 0);
    // No result, or a Unit one, comes back on that route too.
    CHECK(bound<void(std::optional<Borrow<Pane>>)>(instance, "skip-relay")(std::nullopt).has_value());
    CHECK(bound<Unit(std::optional<Borrow<Pane>>)>(instance, "nothing-relay")(std::nullopt).has_value());
}

TEST_CASE("Typed.labelsAreConstantText")
{
    // Labels and fields are made at compile time; made at run time, they are the same.
    auto const label = isoline::component::api::typed::FixedString { "clear" };
    CHECK(label.view() == "clear");
    auto const row = isoline::component::api::typed::field("exit-code", &CommandOutput::exitCode);
    CHECK(row.name == "exit-code");
    CHECK(row.member == &CommandOutput::exitCode);
}

TEST_CASE("Typed.asyncHostFunctionResolvesLater")
{
    // A typed asynchronous host function settles its TypedCompletion from a work deferred to the store's
    // next turn: the call runs until the loop drains it, and returns what it resolved with.
    isoline::fiber::testing::requireFiberBackends();
    constexpr auto Guest = std::string_view { R"((component
  (import "host" (func $host async (param "x" u32) (result u32)))
  (export "host" (func $host))))" };
    auto harness = ApiHarness {};
    auto const component =
        harness.load(isoline::component::runtime::testing::componentOfText(Guest),
                     ComponentConfig { .features = isoline::component::runtime::testing::asyncOptions(
                                                       isoline::api::ExecutionEngine::Reference)
                                                       .features });
    auto linker = Linker { ComponentConfig {} };
    constexpr auto Names = std::to_array<std::string_view>({ "x" });
    auto const spec = asyncFunctionType<uint32_t(uint32_t)>(linker, {}, Names);
    REQUIRE(spec.has_value());
    CHECK(spec->asyncness == Asyncness::Async);
    auto deferred = std::optional<std::expected<void, isoline::component::canonical::Trap>> {};
    require(linker.defineAsyncFunction("host",
                                       *spec,
                                       makeTypedAsyncHostFunction<uint32_t(uint32_t)>(
                                           [&deferred](HostComponentContext& context,
                                                       uint32_t x,
                                                       TypedCompletion<uint32_t> const& completion) noexcept
                                               -> std::expected<void, isoline::api::HostFailure> {
                                               // Neither the deferral nor the deferred work may throw out of
                                               // where it runs: each turns bad_alloc into a failure.
                                               try
                                               {
                                                   deferred = context.deferToNextTurn(
                                                       [x, completion](HostComponentContext&) noexcept
                                                           -> std::expected<void, isoline::api::HostFailure> {
                                                           try
                                                           {
                                                               completion.resolve(x + 2);
                                                               return {};
                                                           }
                                                           catch (std::bad_alloc const&)
                                                           {
                                                               return std::unexpected { embedderFailure() };
                                                           }
                                                       });
                                                   return {};
                                               }
                                               catch (std::bad_alloc const&)
                                               {
                                                   return std::unexpected { embedderFailure() };
                                               }
                                           })));
    auto store = harness.store();
    auto const instance = instanceOf(store.instantiate(component, linker));
    auto const host = isoline::component::api::testing::lookup(instance, "host");
    REQUIRE(host.has_value());
    auto args = instance.argumentsFor(*host);
    REQUIRE(args.has_value());
    args->scalar(uint32_t { 7 });
    auto const built = args->finish();
    REQUIRE(built.has_value());
    auto started = store.callAsync(*host, *built);
    REQUIRE(started.has_value());
    REQUIRE(deferred.has_value());
    CHECK(deferred->has_value());
    CHECK(started->state() == PendingState::Running);
    CHECK(store.runUntil(*started) == RunOutcome::Done);
    REQUIRE(started->state() == PendingState::Returned);
    CHECK(isoline::component::api::testing::u32Of(started->takeResults()) == 9);
}

TEST_CASE("Typed.asyncHostFunctionChecksItsArguments")
{
    // A typed asynchronous host function defined under a type that is not its own refuses the call's
    // arguments, their number or their types, as a synchronous one does.
    isoline::fiber::testing::requireFiberBackends();
    using Refused = std::expected<void, isoline::api::HostFailure>;
    auto const refusalUnder = [](std::string_view guest, auto const& specOf, auto const& build) {
        auto harness = ApiHarness {};
        auto const component =
            harness.load(isoline::component::runtime::testing::componentOfText(guest),
                         ComponentConfig { .features = isoline::component::runtime::testing::asyncOptions(
                                                           isoline::api::ExecutionEngine::Reference)
                                                           .features });
        auto linker = Linker { ComponentConfig {} };
        auto started = 0;
        require(linker.defineAsyncFunction(
            "host",
            valueOf(specOf(linker)),
            makeTypedAsyncHostFunction<uint32_t(uint32_t)>(
                [&started](uint32_t, TypedCompletion<uint32_t> const&) noexcept -> Refused {
                    ++started;
                    return {};
                })));
        auto store = harness.store();
        auto const instance = instanceOf(store.instantiate(component, linker));
        auto const host = isoline::component::api::testing::lookup(instance, "host");
        REQUIRE(host.has_value());
        auto args = instance.argumentsFor(*host);
        REQUIRE(args.has_value());
        build(*args);
        auto const built = args->finish();
        REQUIRE(built.has_value());
        auto const called = store.callAsync(*host, *built);
        if (called)
        {
            CHECK(started == 1);
            return std::optional<isoline::api::HostFailureKind> {};
        }
        CHECK(started == 0);
        auto const* const failure = std::get_if<isoline::api::HostFailure>(&called.error().detail);
        REQUIRE(failure != nullptr);
        return std::optional { failure->kind };
    };
    constexpr auto Names = std::to_array<std::string_view>({ "x", "y" });
    // Under its own type it starts.
    CHECK(refusalUnder(
              R"((component
  (import "host" (func $host async (param "x" u32) (result u32)))
  (export "host" (func $host))))",
              [&](Linker& linker) {
                  return asyncFunctionType<uint32_t(uint32_t)>(linker, {}, std::span { Names }.first<1>());
              },
              [](ValueBuilder& args) { args.scalar(uint32_t { 1 }); })
          == std::nullopt);
    CHECK(refusalUnder(
              R"((component
  (import "host" (func $host async (param "x" u32) (param "y" u32) (result u32)))
  (export "host" (func $host))))",
              [&](Linker& linker) {
                  return asyncFunctionType<uint32_t(uint32_t, uint32_t)>(linker, {}, Names);
              },
              [](ValueBuilder& args) { args.scalar(uint32_t { 1 }).scalar(uint32_t { 2 }); })
          == isoline::api::HostFailureKind::ArgumentMismatch);
    CHECK(refusalUnder(
              R"((component
  (import "host" (func $host async (param "x" string) (result u32)))
  (export "host" (func $host))))",
              [&](Linker& linker) {
                  return asyncFunctionType<uint32_t(std::string)>(linker, {}, std::span { Names }.first<1>());
              },
              [](ValueBuilder& args) { args.string("no number"); })
          == isoline::api::HostFailureKind::ArgumentMismatch);
}

TEST_CASE("Typed.asyncHostFunctionResolvesAnOwn")
{
    // An own is not copyable: TypedCompletion keeps it until its producer writes it, on the store's thread.
    // An empty one fails the call ResultMismatch, as a synchronous typed host function's does.
    isoline::fiber::testing::requireFiberBackends();
    constexpr auto Guest = std::string_view { R"((component
  (import "pane" (type $pane (sub resource)))
  (import "make" (func $make async (param "rep" u32) (result (own $pane))))
  (export "make" (func $make))))" };
    auto harness = ApiHarness {};
    auto const component =
        harness.load(isoline::component::runtime::testing::componentOfText(Guest),
                     ComponentConfig { .features = isoline::component::runtime::testing::asyncOptions(
                                                       isoline::api::ExecutionEngine::Reference)
                                                       .features });
    auto linker = Linker { ComponentConfig {} };
    auto const destructor = std::make_shared<CallbackDestructor>();
    auto const pane = HostResourceType { "pane", destructor };
    auto const resources = ResourceTypes<Pane> { pane };
    require(linker.defineResource("pane", pane));
    constexpr auto Names = std::to_array<std::string_view>({ "rep" });
    auto const spec = asyncFunctionType<Own<Pane>(uint32_t)>(linker, resources, Names);
    REQUIRE(spec.has_value());
    require(linker.defineAsyncFunction("make",
                                       *spec,
                                       makeTypedAsyncHostFunction<Own<Pane>(uint32_t)>(
                                           [&resources](HostComponentContext& context,
                                                        uint32_t rep,
                                                        TypedCompletion<Own<Pane>> const& completion) noexcept
                                               -> std::expected<void, isoline::api::HostFailure> {
                                               try
                                               {
                                                   if (rep == 0)
                                                   {
                                                       completion.resolve(Own<Pane> {});
                                                       return {};
                                                   }
                                                   auto made = hostOwn<Pane>(context.store(), resources, rep);
                                                   if (!made)
                                                       return std::unexpected { embedderFailure() };
                                                   completion.resolve(std::move(*made));
                                                   return {};
                                               }
                                               catch (std::bad_alloc const&)
                                               {
                                                   return std::unexpected { embedderFailure() };
                                               }
                                           })));
    auto store = harness.store();
    auto const instance = instanceOf(store.instantiate(component, linker));
    auto const make = isoline::component::api::testing::lookup(instance, "make");
    REQUIRE(make.has_value());
    auto const callWith = [&](uint32_t rep) {
        auto args = instance.argumentsFor(*make);
        REQUIRE(args.has_value());
        args->scalar(rep);
        auto const built = args->finish();
        REQUIRE(built.has_value());
        return store.callAsync(*make, *built);
    };

    auto made = callWith(7);
    REQUIRE(made.has_value());
    REQUIRE(made->state() == PendingState::Returned);
    auto const results = made->takeResults();
    REQUIRE(results.has_value());
    CHECK(results->rootCount() == 1);

    auto const emptied = callWith(0);
    REQUIRE_FALSE(emptied.has_value());
    REQUIRE(emptied.error().failure == ComponentCallFailure::HostFailure);
    CHECK(std::get<isoline::api::HostFailure>(emptied.error().detail).kind
          == isoline::api::HostFailureKind::ResultMismatch);
    CHECK(store.isLockedDown());
}
