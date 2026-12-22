// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <meta>
#include <string_view>
#include <variant>

#include <isoline/component/api/Typed.hpp>
#include <isoline/meta/reflection/BindingsReflection.hpp>

// Every case is a STATIC_REQUIRE: what it checks is what meta/reflection/WitBindingsCheck.cpp asserts, at
// compile time, of the generated WASI bindings. The fixtures are this file's, shaped as the generator writes
// them: a type, then its descriptor.

namespace bindingsFixture
{

/// A record.
struct Point
{
    uint32_t x {}; ///< `x`
    uint32_t y {}; ///< `y`
};

/// Point's members, in WIT order.
inline constexpr auto PointFields = std::array<std::string_view, 2> { "x", "y" };

/// A record whose members were reordered by hand.
struct Reordered
{
    uint32_t y {}; ///< `y`
    uint32_t x {}; ///< `x`
};

/// Reordered's members, in WIT order.
inline constexpr auto ReorderedFields = std::array<std::string_view, 2> { "x", "y" };

/// An enum.
enum class Color : uint8_t
{
    Red,   ///< `red`
    Green, ///< `green`
};

/// Color's enumerators, in WIT order.
inline constexpr auto ColorFields = std::array<std::string_view, 2> { "Red", "Green" };

/// Flags.
struct Access
{
    static constexpr uint32_t Read = 1U << 0U;  ///< `read`
    static constexpr uint32_t Write = 1U << 1U; ///< `write`
    uint32_t bits = 0;                          ///< The flags set, bit i for flag i.
};

/// Access's flags, in WIT order.
inline constexpr auto AccessFields = std::array<std::string_view, 2> { "Read", "Write" };

/// A variant.
using Shape =
    std::variant<isoline::component::api::typed::Case<"circle", uint32_t>,
                 isoline::component::api::typed::Case<"square", isoline::component::api::typed::Unit>>;

/// Shape's cases, in WIT order.
inline constexpr auto ShapeFields = std::array<std::string_view, 2> { "circle", "square" };

} // namespace bindingsFixture

namespace bindingsFixtureUndescribed
{

/// A record without its descriptor.
struct Lonely
{
    uint32_t value {}; ///< `value`
};

} // namespace bindingsFixtureUndescribed

namespace isoline::component::api::typed
{

/// The fixtures' records and flags, as the generator specializes them; the checks ask only that they are.
template <>
struct Record<bindingsFixture::Point>
{
};
template <>
struct Record<bindingsFixture::Reordered>
{
};
template <>
struct Record<bindingsFixtureUndescribed::Lonely>
{
};
template <>
struct Flags<bindingsFixture::Access>
{
};

} // namespace isoline::component::api::typed

namespace
{

using isoline::meta::reflection::bindingProblem;
using isoline::meta::reflection::bindingsProblem;

} // namespace

TEST_CASE("BindingsReflection.describedTypesPass")
{
    STATIC_REQUIRE(bindingProblem(^^bindingsFixture::Point, bindingsFixture::PointFields).empty());
    STATIC_REQUIRE(bindingProblem(^^bindingsFixture::Color, bindingsFixture::ColorFields).empty());
    STATIC_REQUIRE(bindingProblem(^^bindingsFixture::Access, bindingsFixture::AccessFields).empty());
    STATIC_REQUIRE(bindingProblem(^^bindingsFixture::Shape, bindingsFixture::ShapeFields).empty());
}

TEST_CASE("BindingsReflection.reorderedMemberIsNamed")
{
    STATIC_REQUIRE(bindingProblem(^^bindingsFixture::Reordered, bindingsFixture::ReorderedFields)
                   == "bindingsFixture::Reordered's member 0 is y, where its descriptor names x");
}

TEST_CASE("BindingsReflection.missingEnumeratorIsNamed")
{
    constexpr auto fields = std::array<std::string_view, 3> { "Red", "Green", "Blue" };
    STATIC_REQUIRE(bindingProblem(^^bindingsFixture::Color, fields)
                   == "bindingsFixture::Color has 2 enumerators, its descriptor 3");
}

TEST_CASE("BindingsReflection.flagAndCaseAreNamed")
{
    constexpr auto flags = std::array<std::string_view, 2> { "Write", "Read" };
    STATIC_REQUIRE(bindingProblem(^^bindingsFixture::Access, flags)
                   == "bindingsFixture::Access's flag 0 is Read, where its descriptor names Write");
    constexpr auto cases = std::array<std::string_view, 2> { "circle", "triangle" };
    STATIC_REQUIRE(bindingProblem(^^bindingsFixture::Shape, cases)
                   == "bindingsFixture::Shape's case 1 is square, where its descriptor names triangle");
}

TEST_CASE("BindingsReflection.namespaceIsWalked")
{
    STATIC_REQUIRE(bindingsProblem<^^bindingsFixture>()
                   == "bindingsFixture::Reordered's member 0 is y, where its descriptor names x");
    STATIC_REQUIRE(bindingsProblem<^^bindingsFixtureUndescribed>()
                   == "bindingsFixtureUndescribed::Lonely has no descriptor LonelyFields");
}
