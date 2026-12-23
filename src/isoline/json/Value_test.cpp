// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>

using isoline::json::Array;
using isoline::json::Kind;
using isoline::json::Object;
using isoline::json::Value;
using isoline::json::write;

namespace
{

/// Far deeper than any stack holds a frame each.
constexpr auto Deep = std::size_t { 100'000 };

/// @p innermost within @p depth arrays and objects by turns, each with a value before and one after it.
Value nested(std::size_t depth, Value innermost)
{
    auto value = std::move(innermost);
    for (auto const level: std::views::iota(std::size_t { 0 }, depth))
    {
        if (level % 2 == 0)
        {
            auto array = Array {};
            array.reserve(3);
            array.emplace_back(1);
            array.push_back(std::move(value));
            array.emplace_back(Array { 2 });
            value = std::move(array);
        }
        else
        {
            auto object = Object {};
            object.set("a", std::move(value));
            object.set("b", 3);
            value = std::move(object);
        }
    }
    return value;
}

} // namespace

// A pointer or a character is no boolean or number by accident.
static_assert(!std::is_constructible_v<Value, void const*>);
static_assert(!std::is_constructible_v<Value, char>);
static_assert(std::is_nothrow_move_constructible_v<Value> && std::is_nothrow_move_assignable_v<Value>);

TEST_CASE("Value.isMadeFromWhatItHolds")
{
    CHECK(Value {}.kind() == Kind::Null);
    CHECK(Value(nullptr).kind() == Kind::Null);
    CHECK(Value(true).kind() == Kind::Boolean);
    CHECK(Value(0).kind() == Kind::Integer);
    CHECK(Value(uint8_t { 7 }) == Value(7));
    CHECK(Value(std::size_t { 7 }) == Value(7));
    CHECK(Value(1.5).kind() == Kind::Real);
    CHECK(Value(1.5F) == Value(1.5));
    CHECK(Value("text").kind() == Kind::String);
    CHECK(Value(std::string { "text" }) == Value("text"));
    CHECK(Value(std::string_view { "text" }) == Value("text"));
    CHECK(Value(Array {}).kind() == Kind::Array);
    CHECK(Value(Object {}).kind() == Kind::Object);
}

TEST_CASE("Value.integersOfEitherSign")
{
    constexpr auto MaxInteger = std::numeric_limits<int64_t>::max();
    constexpr auto MaxUnsigned = std::numeric_limits<uint64_t>::max();
    CHECK(Value(static_cast<uint64_t>(MaxInteger)) == Value(MaxInteger));
    CHECK(Value(MaxUnsigned).kind() == Kind::UnsignedInteger);
    CHECK(Value(MaxUnsigned).asUnsigned() == std::optional { MaxUnsigned });
    CHECK(Value(MaxUnsigned).asInteger() == std::nullopt);
    CHECK(Value(MaxUnsigned).asReal() == std::optional { 0x1p64 });
    CHECK(Value(7).asUnsigned() == std::optional<uint64_t> { 7 });
    CHECK(Value(-7).asUnsigned() == std::nullopt);
    CHECK(Value("7").asUnsigned() == std::nullopt);
}

TEST_CASE("Value.accessorsGiveTheirKindAlone")
{
    auto const boolean = Value(true);
    auto const integer = Value(3);
    auto const text = Value("text");
    auto const array = Value(Array { 1, 2 });
    auto const object = Value(Object { { "a", 1 } });

    CHECK(boolean.asBoolean() == std::optional { true });
    CHECK(integer.asBoolean() == std::nullopt);
    CHECK(integer.asInteger() == std::optional<int64_t> { 3 });
    CHECK(integer.asReal() == std::optional { 3.0 });
    CHECK(boolean.asInteger() == std::nullopt);
    CHECK(text.asReal() == std::nullopt);
    CHECK(text.asString() == std::optional<std::string_view> { "text" });
    CHECK(integer.asString() == std::nullopt);
    REQUIRE(array.asArray() != nullptr);
    CHECK(array.asArray()->size() == 2);
    CHECK(array.asObject() == nullptr);
    REQUIRE(object.asObject() != nullptr);
    CHECK(object.asObject()->size() == 1);
    CHECK(object.asArray() == nullptr);
    CHECK(Value {}.isNull());
    CHECK_FALSE(boolean.isNull());
}

TEST_CASE("Value.aRealNumberIsAnIntegerWhereItIsOne")
{
    CHECK(Value(3.0).asInteger() == std::optional<int64_t> { 3 });
    CHECK(Value(3.5).asInteger() == std::nullopt);
    CHECK(Value(-0x1p63).asInteger() == std::optional { std::numeric_limits<int64_t>::min() });
    CHECK(Value(0x1p63).asInteger() == std::nullopt);
    CHECK(Value(-0x1.0000000000001p63).asInteger() == std::nullopt);
    CHECK(Value(0x1.fffffffffffffp63).asUnsigned() == std::optional { ~uint64_t { 0x7FF } });
    CHECK(Value(0x1p64).asUnsigned() == std::nullopt);
    CHECK(Value(-1.0).asUnsigned() == std::nullopt);
    CHECK(Value(std::numeric_limits<double>::infinity()).asInteger() == std::nullopt);
    CHECK(Value(std::numeric_limits<double>::quiet_NaN()).asInteger() == std::nullopt);
}

TEST_CASE("Value.aPathOfNamesReadsNullWhereItEnds")
{
    auto const message =
        Value(Object { { "arguments", Object { { "line", 12 } } }, { "seq", 1 }, { "none", nullptr } });
    CHECK(message["arguments"]["line"].asInteger() == std::optional<int64_t> { 12 });
    CHECK(message["arguments"]["column"].isNull());
    CHECK(message["absent"]["line"]["deeper"].isNull());
    CHECK(message["seq"]["line"].isNull());
    // Object::find() tells null from absent.
    CHECK(message.asObject()->find("none") != nullptr);
    CHECK(message.asObject()->find("absent") == nullptr);
}

TEST_CASE("Value.objectsAreBuiltAndChanged")
{
    auto object = Object {};
    CHECK(object.empty());
    object.set("b", 1);
    object.set("a", Array {}).asArray()->emplace_back(true);
    CHECK(write(object) == R"({"b":1,"a":[true]})");
    // A member set again keeps its place.
    object.set("b", "x");
    CHECK(write(object) == R"({"b":"x","a":[true]})");
    *object.find("a") = nullptr;
    CHECK(write(object) == R"({"b":"x","a":null})");
    CHECK(object.size() == 2);

    auto other = Object { { "gone", 0 } };
    other = object;
    CHECK(other == object);

    // The last of one name counts.
    CHECK(write(Object { { "a", 1 }, { "b", 2 }, { "a", 3 } }) == R"({"a":3,"b":2})");

    auto value = Value(object);
    value.asObject()->set("c", 4);
    CHECK(write(value) == R"({"b":"x","a":null,"c":4})");
    CHECK(object.size() == 2);
}

TEST_CASE("Value.equality")
{
    CHECK(Value(1) != Value(1.0));
    CHECK(Value(1) != Value("1"));
    CHECK(Value(0) != Value(false));
    CHECK(Value(0) != Value {});
    CHECK(Value(Array {}) != Value(Object {}));
    CHECK(Value(Array { 1 }) != Value(Array {}));
    CHECK(Value(Array { 1 }) != Value(Object { { "a", 1 } }));
    CHECK(Value(Array { 1, 2 }) != Value(Array { 1, 3 }));
    CHECK(Value(Array { Array { 1 } }) != Value(Array { Array { 2 } }));
    CHECK(Value(Array { Array { 1 } }) != Value(Array { Object { { "a", 1 } } }));
    CHECK(Value(Object { { "a", 1 }, { "b", 2 } }) == Value(Object { { "a", 1 }, { "b", 2 } }));
    CHECK(Value(Object { { "a", 1 }, { "b", 2 } }) != Value(Object { { "b", 2 }, { "a", 1 } }));
    CHECK(Value(Object { { "a", 1 } }) != Value(Object { { "b", 1 } }));
    CHECK(Value(Object { { "a", 1 } }) != Value(Object { { "a", 2 } }));
    CHECK(Object { { "a", Array { 1 } } } == Object { { "a", Array { 1 } } });
    CHECK(Object { { "a", 1 } } != Object { { "a", 1 }, { "b", 1 } });
    CHECK(Value(std::numeric_limits<double>::quiet_NaN()) != Value(std::numeric_limits<double>::quiet_NaN()));
}

TEST_CASE("Value.copiesAreIndependent")
{
    auto const original = nested(5, "innermost");
    auto copy = original;
    CHECK(copy == original);
    copy.asArray()->emplace_back(1);
    CHECK(copy != original);
    CHECK(original == nested(5, "innermost"));

    copy = original;
    CHECK(copy == original);
    auto const& self = copy;
    copy = self;
    CHECK(copy == original);
}

TEST_CASE("Value.takesAValueFromWithinItself")
{
    auto value = Value(Array { Array { Array { 7 }, "x" }, 1 });
    value = value.asArray()->front();
    CHECK(value == Value(Array { Array { 7 }, "x" }));
    value = std::move(value.asArray()->front());
    CHECK(value == Value(Array { 7 }));
}

TEST_CASE("Value.noOperationRecurses")
{
    auto value = nested(Deep, 0);
    auto copy = value;
    CHECK(copy == value);
    CHECK(write(copy) == write(value));

    // They differ in the innermost value alone.
    CHECK(value != nested(Deep, 1));

    // Assignment destroys what was held; the rest is destroyed at the end.
    copy = nullptr;
    CHECK(copy.isNull());
    auto const moved = std::move(value);
    CHECK(moved.kind() == Kind::Object);

    // An array and an object destroy theirs by themselves, too.
    CHECK(Array { nested(Deep, 0) }.size() == 1);
    CHECK(Object { { "a", nested(Deep, 0) } }.size() == 1);
}

TEST_CASE("Value.wideAndDeepIsDestroyed")
{
    // Nested values in every place: first, middle and last, of arrays and objects.
    auto value = Value("leaf");
    for (auto const level: std::views::iota(0, 12))
    {
        if (level % 2 == 0)
            value = Array { value, "between", value, Array {}, value };
        else
            value = Object { { "a", value }, { "b", Object {} } };
    }
    auto const copy = value;
    CHECK(copy == value);
}
