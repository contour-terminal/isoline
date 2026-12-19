// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ValueText.hpp>

#include <core/Overloaded.hpp>

#include <array>
#include <bit>
#include <charconv>
#include <concepts>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>

#include <isoline/api/Types.hpp>
#include <isoline/text/FloatLiteral.hpp>
#include <isoline/text/IntegerLiteral.hpp>
#include <isoline/text/LiteralError.hpp>
#include <isoline/text/TextLimits.hpp>

namespace isoline::cli
{

namespace
{
    /// Why an argument is no value of its type, in words.
    /// @param text The argument.
    /// @param type The type's name.
    /// @param error What the text format's literal reader answered.
    /// @return The sentence.
    std::string literalRefusal(std::string_view text, std::string_view type, text::LiteralError error)
    {
        switch (error)
        {
            case text::LiteralError::NotANumber: return std::format("'{}' is not an {}", text, type);
            case text::LiteralError::OutOfRange:
                return std::format("'{}' is out of the range of {}", text, type);
            case text::LiteralError::TooLong: return std::format("'{}' is too long for a number", text);
        }
        return std::format("'{}' is not an {}", text, type); // uncovered(exhaustive-switch)
    }

    /// The layout of a float's bits.
    template <std::unsigned_integral Bits>
    struct FloatLayout
    {
        static constexpr auto Width = std::numeric_limits<Bits>::digits;          ///< Its bits.
        static constexpr auto Significand = Width == 32 ? 23 : 52;                ///< Its fraction's.
        static constexpr auto SignBit = Bits { 1 } << (Width - 1);                ///< The sign.
        static constexpr auto SignificandMask = (Bits { 1 } << Significand) - 1;  ///< The fraction.
        static constexpr auto ExponentMask = ~(SignBit | SignificandMask);        ///< The exponent.
        static constexpr auto CanonicalPayload = Bits { 1 } << (Significand - 1); ///< A canonical NaN's.
    };

    /// The text of a float, by its bits.
    /// @param bits Its IEEE 754 bits.
    /// @return `inf`, `nan`, `nan:0x…` or the shortest decimal that reads back as it, signed by a `-`.
    template <std::floating_point Float, std::unsigned_integral Bits>
    std::string floatText(Bits bits)
    {
        using Layout = FloatLayout<Bits>;
        auto const sign = (bits & Layout::SignBit) != 0 ? std::string_view { "-" } : std::string_view {};
        auto const payload = bits & Layout::SignificandMask;
        if ((bits & Layout::ExponentMask) == Layout::ExponentMask)
        {
            if (payload == 0)
                return std::format("{}inf", sign);
            if (payload == Layout::CanonicalPayload)
                return std::format("{}nan", sign);
            return std::format("{}nan:{:#x}", sign, payload);
        }
        // Long enough for the shortest round trip of any double: sign, 17 digits, point, exponent.
        auto digits = std::array<char, 32> {};
        auto const written =
            std::to_chars(digits.data(), digits.data() + digits.size(), std::bit_cast<Float>(bits));
        return std::string { digits.data(), written.ptr };
    }

    /// The text of a reference, by what it refers to.
    /// @param kind Its kind.
    /// @return `ref.null`, `ref.func`, `ref.extern`, `ref.exn`, `ref.struct`, `ref.array` or `ref.i31`.
    std::string_view referenceText(api::RefKind kind) noexcept
    {
        switch (kind)
        {
            case api::RefKind::Null: return "ref.null";
            case api::RefKind::Func: return "ref.func";
            case api::RefKind::Extern: return "ref.extern";
            case api::RefKind::Exn: return "ref.exn";
            case api::RefKind::Struct: return "ref.struct";
            case api::RefKind::Array: return "ref.array";
            case api::RefKind::I31: return "ref.i31";
        }
        return "ref"; // uncovered(exhaustive-switch)
    }
} // namespace

std::expected<api::Value, std::string> parseArgument(std::string_view text,
                                                     api::ValueType type,
                                                     text::TextLimits const& limits)
{
    auto const integer = [&](text::IntegerWidth width, std::string_view name) {
        return text::parseInteger(text, width, text::IntegerSyntax::Either, limits)
            .transform_error([&](text::LiteralError error) { return literalRefusal(text, name, error); });
    };
    auto const refused = [](std::string_view name) {
        return std::unexpected { std::format("a parameter of type {} cannot be given as an argument", name) };
    };
    switch (type.kind)
    {
        case api::ValueKind::I32:
            return integer(text::IntegerWidth::I32, "i32").transform([](uint64_t bits) {
                return api::Value { api::I32 { static_cast<uint32_t>(bits) } };
            });
        case api::ValueKind::I64:
            return integer(text::IntegerWidth::I64, "i64").transform([](uint64_t bits) {
                return api::Value { api::I64 { bits } };
            });
        case api::ValueKind::F32:
            return text::parseF32(text, limits)
                .transform([](uint32_t bits) { return api::Value { api::F32 { bits } }; })
                .transform_error(
                    [&](text::LiteralError error) { return literalRefusal(text, "f32", error); });
        case api::ValueKind::F64:
            return text::parseF64(text, limits)
                .transform([](uint64_t bits) { return api::Value { api::F64 { bits } }; })
                .transform_error(
                    [&](text::LiteralError error) { return literalRefusal(text, "f64", error); });
        case api::ValueKind::V128: return refused("v128");
        case api::ValueKind::Ref: return refused("reference");
    }
    return refused("unknown"); // uncovered(exhaustive-switch)
}

std::string formatResult(api::Value const& value)
{
    return std::visit(
        core::Overloaded {
            [](api::I32 const& number) { return std::format("{}", std::bit_cast<int32_t>(number.bits)); },
            [](api::I64 const& number) { return std::format("{}", std::bit_cast<int64_t>(number.bits)); },
            [](api::F32 const& number) { return floatText<float>(number.bits); },
            [](api::F64 const& number) { return floatText<double>(number.bits); },
            [](api::V128 const& vector) {
                auto const lane = [&](std::size_t index) {
                    return static_cast<int32_t>(
                        static_cast<uint32_t>(vector.lanes[index / 2] >> ((index % 2) * 32)));
                };
                return std::format("i32x4 {} {} {} {}", lane(0), lane(1), lane(2), lane(3));
            },
            [](api::Ref const& reference) { return std::string { referenceText(reference.kind) }; },
        },
        value);
}

} // namespace isoline::cli
