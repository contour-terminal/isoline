// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/intermediate/KnownBits.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include <isoline/compiler/intermediate/Operation.hpp>

namespace isoline::compiler::intermediate
{

namespace
{
    /// The width in bits of an integer of @p type.
    [[nodiscard]] constexpr uint32_t bitsOf(Type type) noexcept
    {
        return type == Type::I32 ? 32U : 64U;
    }

    /// Every bit of a @p bits-wide integer set.
    [[nodiscard]] constexpr uint64_t onesOf(uint32_t bits) noexcept
    {
        return bits >= 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << bits) - 1;
    }

    /// Nothing known of a @p bits-wide integer.
    [[nodiscard]] constexpr KnownBits unknownOf(uint32_t bits) noexcept
    {
        return KnownBits { .trailingZeros = 0, .maximum = onesOf(bits) };
    }

    /// Every bit up to @p value's highest set: the bound of an or or a xor of values at most @p value.
    [[nodiscard]] constexpr uint64_t spanOf(uint64_t value) noexcept
    {
        return value == 0 ? 0 : ~uint64_t { 0 } >> std::countl_zero(value);
    }

    /// @p known made consistent for a @p bits-wide integer: zeros at most its width, all of them where the
    /// bound is 0 and a bound of 0 where all of them are, the bound at most its width's ones.
    [[nodiscard]] constexpr KnownBits normalized(KnownBits known, uint32_t bits) noexcept
    {
        if (known.maximum == 0 || known.trailingZeros >= bits)
            return KnownBits { .trailingZeros = static_cast<uint8_t>(bits), .maximum = 0 };
        return KnownBits { .trailingZeros =
                               static_cast<uint8_t>(std::min<uint32_t>(known.trailingZeros, bits)),
                           .maximum = std::min(known.maximum, onesOf(bits)) };
    }

    /// What a rule reads: its operands' known bits, its second operand's constant if it is one, and the
    /// result's width.
    struct RuleInputs
    {
        KnownBits left;                        ///< The first operand's.
        KnownBits right;                       ///< The second operand's; unknown for a unary operation.
        std::optional<uint64_t> rightConstant; ///< The second operand, if a constant defines it.
        uint32_t bits = 64;                    ///< The result's width.
    };

    /// The fewer known zeros of the two operands: what a sum, a difference, an or and a xor keep.
    [[nodiscard]] constexpr uint8_t fewerZeros(RuleInputs const& in) noexcept
    {
        return std::min(in.left.trailingZeros, in.right.trailingZeros);
    }

    /// a << b: b's zeros added below a's where b is a constant (Wasm takes it modulo the width), a's bound
    /// shifted unless it overflows; a's zeros alone otherwise.
    [[nodiscard]] constexpr KnownBits shiftLeft(RuleInputs const& in) noexcept
    {
        auto const ones = onesOf(in.bits);
        if (!in.rightConstant)
            return KnownBits { .trailingZeros = in.left.trailingZeros, .maximum = ones };
        auto const shift = static_cast<uint32_t>(*in.rightConstant % in.bits);
        return KnownBits { .trailingZeros = static_cast<uint8_t>(in.left.trailingZeros + shift),
                           .maximum = in.left.maximum <= (ones >> shift) ? in.left.maximum << shift : ones };
    }

    /// a >> b, unsigned: a's zeros and bound shifted down where b is a constant; a's bound alone otherwise.
    [[nodiscard]] constexpr KnownBits shiftRightUnsigned(RuleInputs const& in) noexcept
    {
        if (!in.rightConstant)
            return KnownBits { .trailingZeros = 0, .maximum = in.left.maximum };
        auto const shift = static_cast<uint32_t>(*in.rightConstant % in.bits);
        return KnownBits {
            .trailingZeros =
                static_cast<uint8_t>(in.left.trailingZeros > shift ? in.left.trailingZeros - shift : 0),
            .maximum = in.left.maximum >> shift,
        };
    }

    /// a rem_u b: below b where b is a nonzero constant, at most a; no zeros known.
    [[nodiscard]] constexpr KnownBits remainderUnsigned(RuleInputs const& in) noexcept
    {
        if (!in.rightConstant || *in.rightConstant == 0)
            return KnownBits { .trailingZeros = 0, .maximum = in.left.maximum };
        return KnownBits { .trailingZeros = 0, .maximum = std::min(in.left.maximum, *in.rightConstant - 1) };
    }

    /// a & b: the more zeros, the lower bound.
    [[nodiscard]] constexpr KnownBits bitwiseAnd(RuleInputs const& in) noexcept
    {
        return KnownBits { .trailingZeros = std::max(in.left.trailingZeros, in.right.trailingZeros),
                           .maximum = std::min(in.left.maximum, in.right.maximum) };
    }

    /// a | b, a ^ b: the fewer zeros, every bit up to the higher bound's top.
    [[nodiscard]] constexpr KnownBits bitwiseOr(RuleInputs const& in) noexcept
    {
        return KnownBits { .trailingZeros = fewerZeros(in),
                           .maximum = spanOf(std::max(in.left.maximum, in.right.maximum)) };
    }

    /// a + b: the fewer zeros, the bounds' sum unless it may wrap.
    [[nodiscard]] constexpr KnownBits add(RuleInputs const& in) noexcept
    {
        auto const ones = onesOf(in.bits);
        return KnownBits { .trailingZeros = fewerZeros(in),
                           .maximum = in.left.maximum <= ones - in.right.maximum
                                          ? in.left.maximum + in.right.maximum
                                          : ones };
    }

    /// a - b: the fewer zeros, any value.
    [[nodiscard]] constexpr KnownBits subtract(RuleInputs const& in) noexcept
    {
        return KnownBits { .trailingZeros = fewerZeros(in), .maximum = onesOf(in.bits) };
    }

    /// a * b: the zeros' sum, the bounds' product unless it may wrap.
    [[nodiscard]] constexpr KnownBits multiply(RuleInputs const& in) noexcept
    {
        auto const ones = onesOf(in.bits);
        auto const fits = in.right.maximum == 0 || in.left.maximum <= ones / in.right.maximum;
        return KnownBits { .trailingZeros = static_cast<uint8_t>(std::min<uint32_t>(
                               uint32_t { in.left.trailingZeros } + in.right.trailingZeros, in.bits)),
                           .maximum = fits ? in.left.maximum * in.right.maximum : ones };
    }

    /// An I32 zero-extended, or an I64's low 32 bits: the operand's, which normalized() fits to the width.
    [[nodiscard]] constexpr KnownBits operand(RuleInputs const& in) noexcept
    {
        return in.left;
    }

    /// One operation whose known bits follow from its operands'.
    struct KnownBitsRow
    {
        Operation operation;                           ///< The operation.
        KnownBits (*rule)(RuleInputs const&) noexcept; ///< Its result's known bits from its operands'.
    };

    /// The operations knownBitsOf() follows, in Operations.def's order; the integer constants besides.
    constexpr auto KnownBitsTable = std::to_array<KnownBitsRow>({
        { .operation = Operation::I32Add, .rule = add },
        { .operation = Operation::I32Sub, .rule = subtract },
        { .operation = Operation::I32Mul, .rule = multiply },
        { .operation = Operation::I32RemU, .rule = remainderUnsigned },
        { .operation = Operation::I32And, .rule = bitwiseAnd },
        { .operation = Operation::I32Or, .rule = bitwiseOr },
        { .operation = Operation::I32Xor, .rule = bitwiseOr },
        { .operation = Operation::I32Shl, .rule = shiftLeft },
        { .operation = Operation::I32ShrU, .rule = shiftRightUnsigned },
        { .operation = Operation::I64Add, .rule = add },
        { .operation = Operation::I64Sub, .rule = subtract },
        { .operation = Operation::I64Mul, .rule = multiply },
        { .operation = Operation::I64RemU, .rule = remainderUnsigned },
        { .operation = Operation::I64And, .rule = bitwiseAnd },
        { .operation = Operation::I64Or, .rule = bitwiseOr },
        { .operation = Operation::I64Xor, .rule = bitwiseOr },
        { .operation = Operation::I64Shl, .rule = shiftLeft },
        { .operation = Operation::I64ShrU, .rule = shiftRightUnsigned },
        { .operation = Operation::I32WrapI64, .rule = operand },
        { .operation = Operation::I64ExtendI32U, .rule = operand },
    });

    static_assert(isInOperationOrder(KnownBitsTable, &KnownBitsRow::operation),
                  "KnownBitsTable must follow Operations.def's order");

    /// The walk of one question, bounded by KnownBitsDepth.
    class KnownBitsWalk
    {
      public:
        KnownBitsWalk(Function const& function, std::span<uint32_t const> definitions) noexcept:
            _function { &function }, _definitions { definitions }
        {
        }

        /// The known bits of @p value, @p depth definitions below the question's.
        [[nodiscard]] KnownBits of(ValueId value, uint32_t depth) const noexcept
        {
            auto const bits = bitsOf(_function->typeOf(value));
            auto const definition = _definitions[std::to_underlying(value)];
            if (definition == Unnumbered || depth >= KnownBitsDepth)
                return unknownOf(bits);
            auto const& instruction = _function->instruction(definition);
            if (auto const constant = constantOf(value, bits))
                return normalized(
                    KnownBits { .trailingZeros = static_cast<uint8_t>(std::countr_zero(*constant)),
                                .maximum = *constant },
                    bits);
            auto const row =
                std::ranges::find(KnownBitsTable, instruction.operation, &KnownBitsRow::operation);
            if (row == KnownBitsTable.end())
                return unknownOf(bits);
            auto const operands = _function->operands(instruction.operands);
            auto const binary = operands.size() > 1;
            auto const inputs = RuleInputs {
                .left = of(operands[0], depth + 1),
                .right = binary ? of(operands[1], depth + 1) : unknownOf(bits),
                .rightConstant = binary ? constantOf(operands[1], bits) : std::nullopt,
                .bits = bits,
            };
            return normalized(row->rule(inputs), bits);
        }

      private:
        /// The constant @p value is, if an integer constant defines it: its bits, within @p bits.
        [[nodiscard]] std::optional<uint64_t> constantOf(ValueId value, uint32_t bits) const noexcept
        {
            auto const definition = _definitions[std::to_underlying(value)];
            if (definition == Unnumbered)
                return std::nullopt;
            auto const& instruction = _function->instruction(definition);
            if (instruction.operation != Operation::I32Const && instruction.operation != Operation::I64Const)
                return std::nullopt;
            return _function->immediates(instruction.immediates)[0] & onesOf(bits);
        }

        Function const* _function;
        std::span<uint32_t const> _definitions;
    };
} // namespace

KnownBits knownBitsOf(Function const& function, std::span<uint32_t const> definitions, ValueId value) noexcept
{
    return KnownBitsWalk { function, definitions }.of(value, 0);
}

} // namespace isoline::compiler::intermediate
