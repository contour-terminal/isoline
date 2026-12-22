// SPDX-License-Identifier: Apache-2.0
//
// Component values through the C API (plan P17b, Task 2), over a type arena and values built directly: every
// kind round-trips through the builder and the reader, a count that lies is refused before anything grows, a
// wrong step is refused at the step with its path, and a UTF-16 string reads as UTF-8. The calls that make
// them for a function come with Task 3.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace canonical = isoline::component::canonical;
namespace detail = isoline::c::detail;
namespace types = isoline::component::types;
using types::DefinedType;
using types::TypeId;
using types::ValueKind;

namespace
{

/// Builds types in one arena.
class Types
{
  public:
    [[nodiscard]] auto primitive(ValueKind kind) const -> TypeId { return _arena.primitive(kind); }

    [[nodiscard]] auto intern(DefinedType type) -> TypeId
    {
        auto const id = _arena.intern(std::move(type));
        REQUIRE(id.has_value());
        return *id;
    }

    [[nodiscard]] auto wrap(ValueKind kind, std::vector<std::optional<TypeId>> children, uint32_t length = 0)
        -> TypeId
    {
        return intern(DefinedType { .kind = kind, .children = std::move(children), .length = length });
    }

    [[nodiscard]] auto labelled(ValueKind kind,
                                std::vector<std::optional<TypeId>> children,
                                std::initializer_list<char const*> names) -> TypeId
    {
        auto labels = std::vector<types::SharedName> {};
        for (auto const* name: names)
            labels.emplace_back(name);
        return intern(
            DefinedType { .kind = kind, .children = std::move(children), .labels = std::move(labels) });
    }

    [[nodiscard]] auto handle(ValueKind kind) -> TypeId
    {
        if (!_resource)
        {
            auto const resource = _arena.newResource(types::ResourceTypeInfo {});
            REQUIRE(resource.has_value());
            _resource = *resource;
        }
        return intern(DefinedType { .kind = kind, .resource = _resource });
    }

    [[nodiscard]] auto arena() const noexcept -> types::TypeArena const& { return _arena; }

  private:
    types::TypeArena _arena { isoline::component::ComponentLimits {} };
    std::optional<types::ResourceTypeId> _resource {};
};

/// Owns a C builder or values.
struct BuilderDeleter
{
    void operator()(isoline_component_value_builder_t* builder) const noexcept
    {
        isoline_component_value_builder_delete(builder);
    }
};
struct ValuesDeleter
{
    void operator()(isoline_component_values_t* values) const noexcept
    {
        isoline_component_values_delete(values);
    }
};
using Builder = std::unique_ptr<isoline_component_value_builder_t, BuilderDeleter>;
using OwnedValues = std::unique_ptr<isoline_component_values_t, ValuesDeleter>;

/// A C builder of @p roots in @p types, charged to @p budget.
auto builderOf(Types const& types,
               std::vector<TypeId> const& roots,
               std::shared_ptr<canonical::LiveBytesBudget> budget =
                   std::make_shared<canonical::LiveBytesBudget>(uint64_t { 1 } << 30U)) -> Builder
{
    return Builder { detail::newValueBuilder(
                         nullptr, types.arena(), roots, std::move(budget), detail::NoValuesOwner)
                         .release() };
}

/// The code of @p error, which it deletes; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// The values @p builder finishes with; they must finish.
auto finished(Builder const& builder) -> OwnedValues
{
    auto* values = static_cast<isoline_component_values_t*>(nullptr);
    REQUIRE(codeOf(isoline_component_value_builder_finish(builder.get(), &values)) == 0);
    return OwnedValues { values };
}

/// Root 0 of @p values.
auto rootOf(OwnedValues const& values) -> isoline_component_value_t
{
    auto root = isoline_component_value_t {};
    REQUIRE(codeOf(isoline_component_values_root(values.get(), 0, &root)) == 0);
    return root;
}

/// The children of @p parent, walked by position.
auto childrenOf(OwnedValues const& values, isoline_component_value_t parent)
    -> std::vector<isoline_component_value_t>
{
    auto children = std::vector<isoline_component_value_t> {};
    auto child = isoline_component_value_t {};
    for (auto has = isoline_component_value_first_child(values.get(), parent, &child); has;
         has = isoline_component_value_next_sibling(values.get(), parent, child, &child))
        children.push_back(child);
    return children;
}

/// The UTF-8 of the string @p value.
auto textOf(OwnedValues const& values, isoline_component_value_t value) -> std::string
{
    auto bytes = wasm_byte_vec_t {};
    REQUIRE(codeOf(isoline_component_value_string_utf8(values.get(), value, &bytes)) == 0);
    auto text = std::string { bytes.data, bytes.size };
    wasm_byte_vec_delete(&bytes);
    return text;
}

/// One round trip: a type of a kind, the steps that build a value of it, and what reading it back must show.
struct KindCase
{
    ValueKind kind;
    TypeId type;
    void (*build)(isoline_component_value_builder_t* builder);
    void (*check)(OwnedValues const& values, isoline_component_value_t root);
};

/// Every scalar kind built as its bits and read back as the same.
template <uint64_t Bits>
void buildScalar(isoline_component_value_builder_t* builder)
{
    CHECK(codeOf(isoline_component_value_builder_scalar(builder, Bits)) == 0);
}

template <uint64_t Bits>
void checkScalar(OwnedValues const& values, isoline_component_value_t root)
{
    CHECK(isoline_component_value_scalar_bits(values.get(), root) == Bits);
}

} // namespace

TEST_CASE("ValueBuilder.everyKindRoundTrips", "[c-api][component-values]")
{
    auto types = Types {};
    auto const u8 = types.primitive(ValueKind::U8);
    auto const u32 = types.primitive(ValueKind::U32);
    auto const text = types.primitive(ValueKind::String);
    // One case per kind the builder makes; the kinds it does not (an error context, a stream's or a future's
    // end, which streams make, Task 9) are refused at the step.
    auto cases = std::vector<KindCase> {
        { ValueKind::Bool, types.primitive(ValueKind::Bool), buildScalar<1>, checkScalar<1> },
        { ValueKind::S8, types.primitive(ValueKind::S8), buildScalar<0xFF>, checkScalar<0xFF> },
        { ValueKind::U8, u8, buildScalar<200>, checkScalar<200> },
        { ValueKind::S16, types.primitive(ValueKind::S16), buildScalar<0x8000>, checkScalar<0x8000> },
        { ValueKind::U16, types.primitive(ValueKind::U16), buildScalar<65535>, checkScalar<65535> },
        { ValueKind::S32, types.primitive(ValueKind::S32), buildScalar<0xFFFFFFFE>, checkScalar<0xFFFFFFFE> },
        { ValueKind::U32, u32, buildScalar<4'000'000'000>, checkScalar<4'000'000'000> },
        { ValueKind::S64,
          types.primitive(ValueKind::S64),
          buildScalar<0x8000000000000000>,
          checkScalar<0x8000000000000000> },
        { ValueKind::U64, types.primitive(ValueKind::U64), buildScalar<UINT64_MAX>, checkScalar<UINT64_MAX> },
        { ValueKind::F32, types.primitive(ValueKind::F32), buildScalar<0x3F800000>, checkScalar<0x3F800000> },
        { ValueKind::F64,
          types.primitive(ValueKind::F64),
          buildScalar<0x3FF0000000000000>,
          checkScalar<0x3FF0000000000000> },
        { ValueKind::Char, types.primitive(ValueKind::Char), buildScalar<0x1F600>, checkScalar<0x1F600> },
        { ValueKind::String,
          text,
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_string(builder, "héllo", 6)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              CHECK(textOf(values, root) == "héllo");
          } },
        { ValueKind::List,
          types.wrap(ValueKind::List, { u8 }),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_begin(builder, 3)) == 0);
              for (auto const bits: { 1U, 2U, 3U })
                  CHECK(codeOf(isoline_component_value_builder_scalar(builder, bits)) == 0);
              CHECK(codeOf(isoline_component_value_builder_end(builder)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              auto const children = childrenOf(values, root);
              REQUIRE(children.size() == 3);
              CHECK(isoline_component_value_child_count(values.get(), root) == 3);
              CHECK(isoline_component_value_kind(values.get(), children[2]) == ISOLINE_COMPONENT_KIND_U8);
              CHECK(isoline_component_value_scalar_bits(values.get(), children[2]) == 3);
          } },
        { ValueKind::FixedList,
          types.wrap(ValueKind::FixedList, { text }, 2),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_begin(builder, 2)) == 0);
              CHECK(codeOf(isoline_component_value_builder_string(builder, "a", 1)) == 0);
              CHECK(codeOf(isoline_component_value_builder_string(builder, "b", 1)) == 0);
              CHECK(codeOf(isoline_component_value_builder_end(builder)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              auto const children = childrenOf(values, root);
              REQUIRE(children.size() == 2);
              CHECK(textOf(values, children[1]) == "b");
          } },
        { ValueKind::Record,
          types.labelled(ValueKind::Record, { u32, text }, { "a", "b" }),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_begin(builder, 2)) == 0);
              CHECK(codeOf(isoline_component_value_builder_scalar(builder, 7)) == 0);
              CHECK(codeOf(isoline_component_value_builder_string(builder, "x", 1)) == 0);
              CHECK(codeOf(isoline_component_value_builder_end(builder)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              auto const children = childrenOf(values, root);
              REQUIRE(children.size() == 2);
              CHECK(isoline_component_value_scalar_bits(values.get(), children[0]) == 7);
              CHECK(textOf(values, children[1]) == "x");
          } },
        { ValueKind::Tuple,
          types.wrap(ValueKind::Tuple, { u8, u8 }),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_begin(builder, 2)) == 0);
              CHECK(codeOf(isoline_component_value_builder_scalar(builder, 1)) == 0);
              CHECK(codeOf(isoline_component_value_builder_scalar(builder, 2)) == 0);
              CHECK(codeOf(isoline_component_value_builder_end(builder)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              CHECK(childrenOf(values, root).size() == 2);
          } },
        { ValueKind::Variant,
          types.labelled(ValueKind::Variant, { std::nullopt, u32 }, { "none", "some" }),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_begin(builder, 1)) == 0);
              CHECK(codeOf(isoline_component_value_builder_scalar(builder, 9)) == 0);
              CHECK(codeOf(isoline_component_value_builder_end(builder)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              CHECK(isoline_component_value_case_index(values.get(), root) == 1);
              auto const children = childrenOf(values, root);
              REQUIRE(children.size() == 1);
              CHECK(isoline_component_value_scalar_bits(values.get(), children[0]) == 9);
          } },
        { ValueKind::Enum,
          types.labelled(ValueKind::Enum, {}, { "red", "green", "blue" }),
          buildScalar<2>,
          [](OwnedValues const& values, isoline_component_value_t root) {
              CHECK(isoline_component_value_case_index(values.get(), root) == 2);
          } },
        { ValueKind::Option,
          types.wrap(ValueKind::Option, { text }),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_begin(builder, 0)) == 0);
              CHECK(codeOf(isoline_component_value_builder_end(builder)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              CHECK(isoline_component_value_case_index(values.get(), root) == 0);
              CHECK(childrenOf(values, root).empty());
          } },
        { ValueKind::Result,
          types.wrap(ValueKind::Result, { u32, text }),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_begin(builder, 1)) == 0);
              CHECK(codeOf(isoline_component_value_builder_string(builder, "bad", 3)) == 0);
              CHECK(codeOf(isoline_component_value_builder_end(builder)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              CHECK(isoline_component_value_case_index(values.get(), root) == 1);
              auto const children = childrenOf(values, root);
              REQUIRE(children.size() == 1);
              CHECK(textOf(values, children[0]) == "bad");
          } },
        { ValueKind::Flags,
          types.labelled(ValueKind::Flags, {}, { "r", "w", "x" }),
          buildScalar<0b101>,
          [](OwnedValues const& values, isoline_component_value_t root) {
              CHECK(isoline_component_value_flag_bits(values.get(), root) == 0b101);
          } },
        { ValueKind::Map,
          types.wrap(ValueKind::Map, { text, u32 }),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_begin(builder, 2)) == 0);
              CHECK(codeOf(isoline_component_value_builder_string(builder, "one", 3)) == 0);
              CHECK(codeOf(isoline_component_value_builder_scalar(builder, 1)) == 0);
              CHECK(codeOf(isoline_component_value_builder_string(builder, "two", 3)) == 0);
              CHECK(codeOf(isoline_component_value_builder_scalar(builder, 2)) == 0);
              CHECK(codeOf(isoline_component_value_builder_end(builder)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              auto const children = childrenOf(values, root);
              REQUIRE(children.size() == 4);
              CHECK(textOf(values, children[2]) == "two");
              CHECK(isoline_component_value_scalar_bits(values.get(), children[3]) == 2);
          } },
        { ValueKind::Own,
          types.handle(ValueKind::Own),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_resource(builder, 3, 0x1234)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              auto type = uint32_t { 0 };
              auto representation = uint64_t { 0 };
              CHECK(codeOf(isoline_component_value_resource(values.get(), root, &type, &representation))
                    == 0);
              CHECK(type == 3);
              CHECK(representation == 0x1234);
          } },
        { ValueKind::Borrow,
          types.handle(ValueKind::Borrow),
          [](isoline_component_value_builder_t* builder) {
              CHECK(codeOf(isoline_component_value_builder_resource(builder, 4, 5)) == 0);
          },
          [](OwnedValues const& values, isoline_component_value_t root) {
              auto type = uint32_t { 0 };
              auto representation = uint64_t { 0 };
              CHECK(codeOf(isoline_component_value_resource(values.get(), root, &type, &representation))
                    == 0);
              CHECK(representation == 5);
          } },
    };
    for (auto const& each: cases)
    {
        CAPTURE(static_cast<int>(each.kind));
        auto const builder = builderOf(types, { each.type });
        each.build(builder.get());
        auto const values = finished(builder);
        auto const root = rootOf(values);
        CHECK(isoline_component_value_kind(values.get(), root) == detail::cKindOf(each.kind));
        each.check(values, root);
    }
    // Every kind has a constant, and the kinds the builder makes no value of are refused at the step.
    for (auto const kind: { ValueKind::ErrorContext, ValueKind::Stream, ValueKind::Future })
    {
        CAPTURE(static_cast<int>(kind));
        auto const type = kind == ValueKind::ErrorContext ? types.primitive(kind) : types.wrap(kind, {});
        auto const builder = builderOf(types, { type });
        CHECK(codeOf(isoline_component_value_builder_scalar(builder.get(), 0))
              == ISOLINE_ERROR_VALUE_TYPE_MISMATCH);
    }
    CHECK(cases.size() + 3 == detail::ComponentValueKindRows.size());
}

TEST_CASE("ValueBuilder.lyingCountRefused", "[c-api][component-values]")
{
    // A list of 2^32 - 1 u64s is 32 GiB: refused by the budget before anything grows, nothing left charged.
    auto types = Types {};
    auto const budget = std::make_shared<canonical::LiveBytesBudget>(uint64_t { 64 } << 20U);
    auto const builder =
        builderOf(types, { types.wrap(ValueKind::List, { types.primitive(ValueKind::U64) }) }, budget);
    auto* const error = isoline_component_value_builder_begin(builder.get(), UINT32_MAX);
    REQUIRE(error != nullptr);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_VALUE_BUDGET_EXCEEDED);
    isoline_error_delete(error);
    CHECK(budget->live() < (uint64_t { 1 } << 20U));
}

TEST_CASE("ValueBuilder.wrongKindNamesPath", "[c-api][component-values]")
{
    // record { a: u32, b: list<string> }: a u32 where the list's first string goes.
    auto types = Types {};
    auto const text = types.primitive(ValueKind::String);
    auto const record =
        types.labelled(ValueKind::Record,
                       { types.primitive(ValueKind::U32), types.wrap(ValueKind::List, { text }) },
                       { "a", "b" });
    auto const builder = builderOf(types, { record });
    CHECK(codeOf(isoline_component_value_builder_begin(builder.get(), 2)) == 0);
    CHECK(codeOf(isoline_component_value_builder_scalar(builder.get(), 1)) == 0);
    CHECK(codeOf(isoline_component_value_builder_begin(builder.get(), 1)) == 0);
    auto* const error = isoline_component_value_builder_scalar(builder.get(), 5);
    REQUIRE(error != nullptr);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_VALUE_TYPE_MISMATCH);
    CHECK(std::string_view { isoline_error_message(error) }.find("[0][1][0]") != std::string_view::npos);
    isoline_error_delete(error);
}

TEST_CASE("ValueBuilder.mismatchReportedAtTheStep", "[c-api][component-values]")
{
    // The refusal is the step's, not finish()'s, and every later step is refused with its code.
    auto types = Types {};
    auto const builder =
        builderOf(types, { types.primitive(ValueKind::Bool), types.primitive(ValueKind::U8) });
    CHECK(codeOf(isoline_component_value_builder_scalar(builder.get(), 2))
          == ISOLINE_ERROR_VALUE_TYPE_MISMATCH);
    CHECK(codeOf(isoline_component_value_builder_scalar(builder.get(), 1))
          == ISOLINE_ERROR_VALUE_TYPE_MISMATCH);
    auto* values = static_cast<isoline_component_values_t*>(nullptr);
    CHECK(codeOf(isoline_component_value_builder_finish(builder.get(), &values))
          == ISOLINE_ERROR_VALUE_TYPE_MISMATCH);
    CHECK(values == nullptr);
    // Spent: neither a step nor another finish.
    CHECK(codeOf(isoline_component_value_builder_finish(builder.get(), &values))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_component_value_builder_scalar(builder.get(), 1)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    // A missing root is refused at finish.
    auto const missingRoot =
        builderOf(types, { types.primitive(ValueKind::Bool), types.primitive(ValueKind::U8) });
    CHECK(codeOf(isoline_component_value_builder_scalar(missingRoot.get(), 1)) == 0);
    CHECK(codeOf(isoline_component_value_builder_finish(missingRoot.get(), &values))
          == ISOLINE_ERROR_VALUE_TYPE_MISMATCH);
}

TEST_CASE("ValueReader.utf16StringTranscoded", "[c-api][component-values]")
{
    // "hé😀" in UTF-16LE, written in place as a lift writes it.
    auto types = Types {};
    auto const budget = std::make_shared<canonical::LiveBytesBudget>(uint64_t { 1 } << 20U);
    auto const roots = std::array { types.primitive(ValueKind::String) };
    auto builder = canonical::ValueBuilder { types.arena(), roots, budget };
    constexpr auto Units = std::to_array<uint16_t>({ 0x0068, 0x00E9, 0xD83D, 0xDE00 });
    auto const bytes =
        builder.encodedString(canonical::StringEncoding::Utf16, static_cast<uint32_t>(Units.size()));
    REQUIRE(bytes.size() == Units.size() * 2);
    for (auto const index: std::views::iota(std::size_t { 0 }, Units.size()))
    {
        bytes[2 * index] = static_cast<std::byte>(Units[index] & 0xFFU);
        bytes[(2 * index) + 1] = static_cast<std::byte>(Units[index] >> 8U);
    }
    auto built = builder.finish();
    REQUIRE(built.has_value());
    auto const values = OwnedValues { detail::newValues(*std::move(built), detail::NoValuesOwner).release() };
    CHECK(textOf(values, rootOf(values)) == "h\xC3\xA9\xF0\x9F\x98\x80");
    // A position past the values is refused by every reader, never read.
    auto const past = isoline_component_value_t { .node = 99, .element = 0 };
    auto bytesOut = wasm_byte_vec_t {};
    CHECK(codeOf(isoline_component_value_string_utf8(values.get(), past, &bytesOut))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_component_value_kind(values.get(), past) == 0);
    CHECK(isoline_component_value_child_count(values.get(), past) == 0);
    auto child = isoline_component_value_t {};
    CHECK_FALSE(isoline_component_value_first_child(values.get(), past, &child));
}
