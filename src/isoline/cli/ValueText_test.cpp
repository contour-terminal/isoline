// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstdint>
#include <string>
#include <string_view>

#include <isoline/api/Types.hpp>
#include <isoline/cli/ValueText.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::cli::formatResult;
using isoline::cli::parseArgument;
using isoline::text::TextLimits;

namespace api = isoline::api;

namespace
{

/// A value type of @p kind.
api::ValueType typeOf(api::ValueKind kind)
{
    return api::ValueType { .kind = kind };
}

/// What @p text reads as, as an argument of @p kind, which it must be.
api::Value parsed(std::string_view text, api::ValueKind kind, TextLimits const& limits = {})
{
    auto value = parseArgument(text, typeOf(kind), limits);
    INFO(text);
    REQUIRE(value.has_value());
    return *value;
}

/// Why @p text is no argument of @p kind, which it must not be.
std::string refusal(std::string_view text, api::ValueKind kind, TextLimits const& limits = {})
{
    auto value = parseArgument(text, typeOf(kind), limits);
    INFO(text);
    REQUIRE_FALSE(value.has_value());
    return value.error();
}

} // namespace

TEST_CASE("ValueText.parsesEachType")
{
    SECTION("integers, signed or unsigned within their range, decimal or hexadecimal")
    {
        CHECK(parsed("-1", api::ValueKind::I32) == api::Value { api::I32 { 0xFFFF'FFFFU } });
        CHECK(parsed("4294967295", api::ValueKind::I32) == api::Value { api::I32 { 0xFFFF'FFFFU } });
        CHECK(parsed("-2147483648", api::ValueKind::I32) == api::Value { api::I32 { 0x8000'0000U } });
        CHECK(parsed("0x10", api::ValueKind::I64) == api::Value { api::I64 { 16 } });
        CHECK(parsed("1_000", api::ValueKind::I64) == api::Value { api::I64 { 1000 } });
        CHECK(parsed("-1", api::ValueKind::I64) == api::Value { api::I64 { 0xFFFF'FFFF'FFFF'FFFFULL } });
        CHECK(refusal("4294967296", api::ValueKind::I32) == "'4294967296' is out of the range of i32");
        CHECK(refusal("-2147483649", api::ValueKind::I32) == "'-2147483649' is out of the range of i32");
        CHECK(refusal("ten", api::ValueKind::I64) == "'ten' is not an i64");
        CHECK(refusal("1.5", api::ValueKind::I32) == "'1.5' is not an i32");
    }
    SECTION("floats, NaNs and infinities")
    {
        CHECK(parsed("1.5", api::ValueKind::F32)
              == api::Value { api::F32 { std::bit_cast<uint32_t>(1.5F) } });
        CHECK(parsed("-0.1", api::ValueKind::F64)
              == api::Value { api::F64 { std::bit_cast<uint64_t>(-0.1) } });
        CHECK(parsed("0x1p3", api::ValueKind::F64)
              == api::Value { api::F64 { std::bit_cast<uint64_t>(8.0) } });
        CHECK(parsed("nan:0x200000", api::ValueKind::F32) == api::Value { api::F32 { 0x7FA0'0000U } });
        CHECK(parsed("nan", api::ValueKind::F32) == api::Value { api::F32 { 0x7FC0'0000U } });
        CHECK(parsed("-inf", api::ValueKind::F32) == api::Value { api::F32 { 0xFF80'0000U } });
        CHECK(parsed("inf", api::ValueKind::F64) == api::Value { api::F64 { 0x7FF0'0000'0000'0000ULL } });
        CHECK(refusal("1e39", api::ValueKind::F32) == "'1e39' is out of the range of f32");
        CHECK(refusal("nan:0x0", api::ValueKind::F32) == "'nan:0x0' is out of the range of f32");
        CHECK(refusal("one", api::ValueKind::F64) == "'one' is not an f64");
    }
    SECTION("a number past the length of text's numbers")
    {
        auto const limits = TextLimits { .maxNumberLength = 4 };
        CHECK(refusal("12345", api::ValueKind::I32, limits) == "'12345' is too long for a number");
    }
    SECTION("no argument gives a vector or a reference")
    {
        CHECK(refusal("0", api::ValueKind::V128)
              == "a parameter of type v128 cannot be given as an argument");
        CHECK(refusal("0", api::ValueKind::Ref)
              == "a parameter of type reference cannot be given as an argument");
    }
}

TEST_CASE("ValueText.formatsEachType")
{
    SECTION("integers in signed decimal")
    {
        CHECK(formatResult(api::I32 { 0xFFFF'FFFFU }) == "-1");
        CHECK(formatResult(api::I32 { 42 }) == "42");
        CHECK(formatResult(api::I64 { 0x8000'0000'0000'0000ULL }) == "-9223372036854775808");
    }
    SECTION("floats in the shortest decimal that reads back")
    {
        CHECK(formatResult(api::F64 { std::bit_cast<uint64_t>(0.1) }) == "0.1");
        CHECK(formatResult(api::F32 { std::bit_cast<uint32_t>(0.1F) }) == "0.1");
        CHECK(formatResult(api::F64 { std::bit_cast<uint64_t>(-0.0) }) == "-0");
        CHECK(formatResult(api::F64 { std::bit_cast<uint64_t>(1e300) }) == "1e+300");
        CHECK(formatResult(api::F32 { 0x7F80'0000U }) == "inf");
        CHECK(formatResult(api::F64 { 0xFFF0'0000'0000'0000ULL }) == "-inf");
    }
    SECTION("NaNs: canonical, or by payload")
    {
        CHECK(formatResult(api::F32 { 0x7FC0'0000U }) == "nan");
        CHECK(formatResult(api::F64 { 0xFFF8'0000'0000'0000ULL }) == "-nan");
        CHECK(formatResult(api::F32 { 0x7FA0'0000U }) == "nan:0x200000");
        CHECK(formatResult(api::F64 { 0x7FF0'0000'0000'0001ULL }) == "nan:0x1");
    }
    SECTION("a vector as its i32 lanes")
    {
        auto const vector = api::V128 { .lanes = { 0x0000'0002'0000'0001ULL, 0xFFFF'FFFF'0000'0003ULL } };
        CHECK(formatResult(vector) == "i32x4 1 2 3 -1");
    }
    SECTION("a reference as what it refers to")
    {
        CHECK(formatResult(api::Ref { .kind = api::RefKind::Null, .heap = {}, .address = 0 }) == "ref.null");
        CHECK(formatResult(api::Ref { .kind = api::RefKind::Func, .heap = {}, .address = 3 }) == "ref.func");
        CHECK(formatResult(api::Ref { .kind = api::RefKind::Extern, .heap = {}, .address = 1 })
              == "ref.extern");
        CHECK(formatResult(api::Ref { .kind = api::RefKind::Exn, .heap = {}, .address = 2 }) == "ref.exn");
        CHECK(formatResult(api::Ref { .kind = api::RefKind::Struct, .heap = {}, .address = 4 })
              == "ref.struct");
        CHECK(formatResult(api::Ref { .kind = api::RefKind::Array, .heap = {}, .address = 5 })
              == "ref.array");
        CHECK(formatResult(api::Ref { .kind = api::RefKind::I31, .heap = {}, .address = 6 }) == "ref.i31");
    }
    SECTION("every finite value reads back as itself")
    {
        for (auto const value: { 0.1, 1.0 / 3.0, 5e-324, 1.7976931348623157e308, 123456789.0 })
        {
            auto const text = formatResult(api::F64 { std::bit_cast<uint64_t>(value) });
            CHECK(parsed(text, api::ValueKind::F64)
                  == api::Value { api::F64 { std::bit_cast<uint64_t>(value) } });
        }
    }
}
