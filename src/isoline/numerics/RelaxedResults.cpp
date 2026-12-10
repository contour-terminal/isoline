// SPDX-License-Identifier: Apache-2.0
#include <isoline/numerics/RelaxedResults.hpp>

#include <array>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::numerics
{

namespace
{
    using binary::Extension;
    using binary::Opcode;
    using detail::laneAt;
    using detail::lanewise;
    using runtime::F32;
    using runtime::F64;
    using runtime::I32;
    using runtime::V128;

    // --- Choice 0 where it is a plain operator ----------------------------------------------------

    /// Choice 0 of a relaxed operator whose result there is plain operator @p Twin's: @p Twin's kernel of
    /// SimdKernels.hpp. The twin is never relaxed, so a choice never depends on what SimdKernels.hpp gives a
    /// relaxed operator.
    template <Opcode Twin>
    [[nodiscard]] V128 twin(std::span<V128 const> operands) noexcept
    {
        static_assert(!isRelaxed(Twin), "a relaxed operator's twin is a plain operator");
        switch (operands.size())
        {
            case 1: return simdUnaryKernel(Twin)(operands[0]);
            case 2: return simdBinaryKernel(Twin)(operands[0], operands[1]);
            default: return simdTernaryKernel(Twin)(operands[0], operands[1], operands[2]);
        }
    }

    // --- Lane adapters --------------------------------------------------------------------------

    /// @p Operation on every lane of the one operand.
    template <SimdLane Lane, auto Operation>
    [[nodiscard]] V128 unaryLanes(std::span<V128 const> operands) noexcept
    {
        return mapLanes<Lane, Operation>(operands[0]);
    }

    /// @p Operation on every lane of the two operands.
    template <SimdLane Lane, auto Operation>
    [[nodiscard]] V128 binaryLanes(std::span<V128 const> operands) noexcept
    {
        return mapLanes<Lane, Operation>(operands[0], operands[1]);
    }

    /// @p Operation on every lane of the three operands.
    template <SimdLane Lane, auto Operation>
    [[nodiscard]] V128 ternaryLanes(std::span<V128 const> operands) noexcept
    {
        return mapLanes<Lane, Operation>(operands[0], operands[1], operands[2]);
    }

    // --- relaxed_swizzle ------------------------------------------------------------------------

    /// Choice 1: an index below 128 takes the byte its low four bits name, one of 128 or more gives 0.
    [[nodiscard]] V128 swizzleLowBits(std::span<V128 const> operands) noexcept
    {
        auto const bytes = operands[0];
        return lanewise<uint8_t>(
            [&bytes](uint8_t index) {
                constexpr auto TopBit = uint8_t { 0x80 };
                return (index & TopBit) == 0 ? laneAt<uint8_t>(bytes, index % LaneCount<uint8_t>)
                                             : uint8_t { 0 };
            },
            operands[1]);
    }

    // --- relaxed_trunc --------------------------------------------------------------------------

    /// Choice 1 of one lane: the truncation when @p Int holds it, else @p Indefinite, NaN included: what
    /// cvttps2dq and vcvttps2udq give.
    template <typename Int, uint32_t Indefinite, typename From>
    [[nodiscard]] I32 truncOrIndefinite(From value) noexcept
    {
        if (isNan(value))
            return I32 { Indefinite };
        auto const integral = std::trunc(detail::toDouble(value));
        if (integral < detail::IntRange<Int>::Min || integral >= detail::IntRange<Int>::MaxPlusOne)
            return I32 { Indefinite };
        return I32 { static_cast<uint32_t>(static_cast<Int>(integral)) };
    }

    /// The signed conversions' indefinite integer, INT32_MIN.
    constexpr auto SignedIndefinite = uint32_t { 0x8000'0000 };
    /// The unsigned conversions' indefinite integer, UINT32_MAX.
    constexpr auto UnsignedIndefinite = uint32_t { 0xFFFF'FFFF };

    /// Choice 1 of the f64x2 forms: lanes 0 and 1 from the two f64 lanes, lanes 2 and 3 zero.
    template <typename Int, uint32_t Indefinite>
    [[nodiscard]] V128 truncLowOrIndefinite(std::span<V128 const> operands) noexcept
    {
        auto const low = truncOrIndefinite<Int, Indefinite>(F64 { operands[0].lanes[0] }).bits;
        auto const high = truncOrIndefinite<Int, Indefinite>(F64 { operands[0].lanes[1] }).bits;
        return V128 { .lanes = { low | (uint64_t { high } << 32U), 0 } };
    }

    // --- relaxed_madd, relaxed_nmadd --------------------------------------------------------------

    /// Whether relaxed_madd or relaxed_nmadd adds the product or its negation.
    enum class ProductSign : uint8_t
    {
        Positive, ///< relaxed_madd: a * b + c.
        Negated,  ///< relaxed_nmadd: -a * b + c.
    };

    /// Choice 0 of one lane: the product and the sum rounded once, as std::fma rounds them exactly on every
    /// host (in the default floating-point environment, which every guest entry establishes, as for add and
    /// mul). A NaN result is the canonical NaN.
    template <typename Box, ProductSign Sign>
    [[nodiscard]] Box fusedMultiplyAdd(Box a, Box b, Box c) noexcept
    {
        auto const factor = Sign == ProductSign::Negated ? toHost(fneg(a)) : toHost(a);
        return arithmeticResult<Box>(std::fma(factor, toHost(b), toHost(c)));
    }

    /// Choice 1 of one lane: the product rounded, then the sum rounded.
    template <typename Box, ProductSign Sign>
    [[nodiscard]] Box unfusedMultiplyAdd(Box a, Box b, Box c) noexcept
    {
        auto const factor = Sign == ProductSign::Negated ? fneg(a) : a;
        return fadd(fmul(factor, b), c);
    }

    // --- relaxed_laneselect -----------------------------------------------------------------------

    /// Choice 1: each lane from the first operand where the mask lane's top bit is set, else the second's.
    template <std::unsigned_integral Lane>
    [[nodiscard]] V128 selectByTopBit(std::span<V128 const> operands) noexcept
    {
        return lanewise<Lane>(
            [](Lane first, Lane second, Lane mask) {
                constexpr auto TopBit = static_cast<Lane>(Lane { 1 } << (LaneBits<Lane> - 1));
                return (mask & TopBit) != 0 ? first : second;
            },
            operands[0],
            operands[1],
            operands[2]);
    }

    // --- relaxed_min, relaxed_max -----------------------------------------------------------------

    /// What a relaxed min or max gives in a case the text leaves open: an operand's bits, as the text's
    /// NAN(n), z1 and z2 are, and as minps returns its source operand, or an ordered zero.
    enum class Pick : uint8_t
    {
        First,   ///< The first operand, its bits: z1, or the NaN z1 is (NAN(n) where z1 is the NaN).
        Second,  ///< The second operand, its bits: z2, or the NaN z2 is (NAN(n) where z2 is the NaN).
        Ordered, ///< -0 for min, +0 for max: zeros ordered by sign.
    };

    /// One choice of relaxed min and max: what it gives where the text lets the choices differ.
    struct ExtremumRule
    {
        Pick firstNan;  ///< The first operand is a NaN.
        Pick secondNan; ///< The second operand is a NaN, the first not.
        Pick zeros;     ///< Zeros of opposite signs.
    };

    /// Choices 1 to 3, at index choice - 1: [N]'s relaxed(R_fmin) and relaxed(R_fmax), its second to fourth
    /// results, case by case (RelaxedResults.hpp): R = 1 NAN(n), z1, +-0; R = 2 z2, NAN(n), -+0; R = 3 z2,
    /// z1, the ordered zero.
    constexpr auto ExtremumRules = std::to_array<ExtremumRule>({
        { .firstNan = Pick::First, .secondNan = Pick::First, .zeros = Pick::First },
        { .firstNan = Pick::Second, .secondNan = Pick::Second, .zeros = Pick::Second },
        { .firstNan = Pick::Second, .secondNan = Pick::First, .zeros = Pick::Ordered },
    });

    /// Whether relaxed min or relaxed max.
    enum class Extremum : uint8_t
    {
        Min,
        Max,
    };

    /// What @p pick gives of @p first and @p second, for relaxed min or max: @p Which.
    template <typename Box, Extremum Which>
    [[nodiscard]] Box picked(Pick pick, Box first, Box second) noexcept
    {
        switch (pick)
        {
            case Pick::First: return first;
            case Pick::Second: return second;
            case Pick::Ordered: break;
        }
        return Box { Which == Extremum::Min ? SignMask<Box> : FloatBits<Box> { 0 } };
    }

    /// Choice @p Choice (1 to 3) of relaxed min or max of one lane: its row of ExtremumRules, an operand's
    /// bits unchanged where the row picks one, NaN or not.
    template <typename Box, Extremum Which, std::size_t Choice>
    [[nodiscard]] Box relaxedExtremum(Box first, Box second) noexcept
    {
        static_assert(Choice >= 1 && Choice <= ExtremumRules.size());
        auto const& rule = ExtremumRules[Choice - 1];
        if (isNan(first))
            return picked<Box, Which>(rule.firstNan, first, second);
        if (isNan(second))
            return picked<Box, Which>(rule.secondNan, first, second);
        if (magnitudeOf(first) == 0 && magnitudeOf(second) == 0 && first.bits != second.bits)
            return picked<Box, Which>(rule.zeros, first, second);
        return Which == Extremum::Min ? fmin(first, second) : fmax(first, second);
    }

    // --- relaxed_q15mulr_s --------------------------------------------------------------------------

    /// Choice 1 of one lane: 0x8000 * 0x8000 is 0x8000, the rest as q15mulr_sat_s.
    [[nodiscard]] constexpr uint16_t q15MulRoundWrapping(uint16_t lhs, uint16_t rhs) noexcept
    {
        constexpr auto Minimum = uint16_t { 0x8000 };
        return lhs == Minimum && rhs == Minimum ? Minimum : laneQ15MulRoundSaturate(lhs, rhs);
    }

    // --- relaxed_dot_i8x16_i7x16_s, relaxed_dot_i8x16_i7x16_add_s ------------------------------------

    /// How a choice of the dot products sums a pair of products.
    enum class PairSum : uint8_t
    {
        Exact,     ///< In the wider lane, no 16-bit intermediate; a 16-bit lane keeps its low bits (wraps).
        Saturated, ///< Saturated to i16, as [N]'s ivdotsat.
    };

    /// The sum of the products of bytes @p first and @p first + 1 of @p lhs, signed, by those of @p rhs, read
    /// per @p Second, summed per @p Sum.
    template <Extension Second, PairSum Sum, std::unsigned_integral Lane>
    [[nodiscard]] constexpr int64_t pairOf(Lane lhs, Lane rhs, unsigned first) noexcept
    {
        auto sum = int64_t { 0 };
        for (auto const part: { first, first + 1 })
        {
            auto const a = static_cast<uint8_t>(lhs >> (part * 8U));
            auto const b = static_cast<uint8_t>(rhs >> (part * 8U));
            sum += int64_t { interpreted<Extension::Sign>(a) } * int64_t { interpreted<Second>(b) };
        }
        if constexpr (Sum == PairSum::Saturated)
            return static_cast<int16_t>(saturated<uint16_t, Extension::Sign>(sum));
        else
            return sum;
    }

    /// relaxed_dot_i8x16_i7x16_s of one lane: its pair, read and summed per the choice, as 16 bits.
    template <Extension Second, PairSum Sum>
    [[nodiscard]] constexpr uint16_t dotLane(uint16_t lhs, uint16_t rhs) noexcept
    {
        return static_cast<uint16_t>(pairOf<Second, Sum>(lhs, rhs, 0));
    }

    /// relaxed_dot_i8x16_i7x16_add_s of one lane: its two pairs, read and summed per the choice, summed,
    /// plus @p addend, wrapping at 32 bits.
    template <Extension Second, PairSum Sum>
    [[nodiscard]] constexpr uint32_t dotAddLane(uint32_t lhs, uint32_t rhs, uint32_t addend) noexcept
    {
        auto const dot = pairOf<Second, Sum>(lhs, rhs, 0) + pairOf<Second, Sum>(lhs, rhs, 2);
        return laneAdd(static_cast<uint32_t>(dot), addend);
    }

    // --- The table ----------------------------------------------------------------------------------

    using enum Opcode;
    constexpr auto Signed = Extension::Sign;
    constexpr auto Unsigned = Extension::Zero;

    /// A choice's kernel: the row of RelaxedChoiceTable at the same index computes it.
    struct KernelRow
    {
        Opcode opcode;        ///< The relaxed operator, as its RelaxedChoiceTable row names it.
        uint8_t choice;       ///< Its choice, as its RelaxedChoiceTable row numbers it.
        RelaxedKernel kernel; ///< What the choice computes.
    };

    /// Every choice's kernel, row for row with RelaxedChoiceTable (RelaxedResults.hpp).
    constexpr auto RelaxedKernels = std::to_array<KernelRow>({
        { .opcode = I8x16RelaxedSwizzle, .choice = 0, .kernel = &twin<I8x16Swizzle> },
        { .opcode = I8x16RelaxedSwizzle, .choice = 1, .kernel = &swizzleLowBits },
        { .opcode = I32x4RelaxedTruncF32x4S, .choice = 0, .kernel = &twin<I32x4TruncSatF32x4S> },
        { .opcode = I32x4RelaxedTruncF32x4S,
          .choice = 1,
          .kernel = &unaryLanes<F32, &truncOrIndefinite<int32_t, SignedIndefinite, F32>> },
        { .opcode = I32x4RelaxedTruncF32x4U, .choice = 0, .kernel = &twin<I32x4TruncSatF32x4U> },
        { .opcode = I32x4RelaxedTruncF32x4U,
          .choice = 1,
          .kernel = &unaryLanes<F32, &truncOrIndefinite<uint32_t, UnsignedIndefinite, F32>> },
        { .opcode = I32x4RelaxedTruncF64x2SZero, .choice = 0, .kernel = &twin<I32x4TruncSatF64x2SZero> },
        { .opcode = I32x4RelaxedTruncF64x2SZero,
          .choice = 1,
          .kernel = &truncLowOrIndefinite<int32_t, SignedIndefinite> },
        { .opcode = I32x4RelaxedTruncF64x2UZero, .choice = 0, .kernel = &twin<I32x4TruncSatF64x2UZero> },
        { .opcode = I32x4RelaxedTruncF64x2UZero,
          .choice = 1,
          .kernel = &truncLowOrIndefinite<uint32_t, UnsignedIndefinite> },
        { .opcode = F32x4RelaxedMadd,
          .choice = 0,
          .kernel = &ternaryLanes<F32, &fusedMultiplyAdd<F32, ProductSign::Positive>> },
        { .opcode = F32x4RelaxedMadd,
          .choice = 1,
          .kernel = &ternaryLanes<F32, &unfusedMultiplyAdd<F32, ProductSign::Positive>> },
        { .opcode = F32x4RelaxedNmadd,
          .choice = 0,
          .kernel = &ternaryLanes<F32, &fusedMultiplyAdd<F32, ProductSign::Negated>> },
        { .opcode = F32x4RelaxedNmadd,
          .choice = 1,
          .kernel = &ternaryLanes<F32, &unfusedMultiplyAdd<F32, ProductSign::Negated>> },
        { .opcode = F64x2RelaxedMadd,
          .choice = 0,
          .kernel = &ternaryLanes<F64, &fusedMultiplyAdd<F64, ProductSign::Positive>> },
        { .opcode = F64x2RelaxedMadd,
          .choice = 1,
          .kernel = &ternaryLanes<F64, &unfusedMultiplyAdd<F64, ProductSign::Positive>> },
        { .opcode = F64x2RelaxedNmadd,
          .choice = 0,
          .kernel = &ternaryLanes<F64, &fusedMultiplyAdd<F64, ProductSign::Negated>> },
        { .opcode = F64x2RelaxedNmadd,
          .choice = 1,
          .kernel = &ternaryLanes<F64, &unfusedMultiplyAdd<F64, ProductSign::Negated>> },
        { .opcode = I8x16RelaxedLaneselect, .choice = 0, .kernel = &twin<V128Bitselect> },
        { .opcode = I8x16RelaxedLaneselect, .choice = 1, .kernel = &selectByTopBit<uint8_t> },
        { .opcode = I16x8RelaxedLaneselect, .choice = 0, .kernel = &twin<V128Bitselect> },
        { .opcode = I16x8RelaxedLaneselect, .choice = 1, .kernel = &selectByTopBit<uint16_t> },
        { .opcode = I32x4RelaxedLaneselect, .choice = 0, .kernel = &twin<V128Bitselect> },
        { .opcode = I32x4RelaxedLaneselect, .choice = 1, .kernel = &selectByTopBit<uint32_t> },
        { .opcode = I64x2RelaxedLaneselect, .choice = 0, .kernel = &twin<V128Bitselect> },
        { .opcode = I64x2RelaxedLaneselect, .choice = 1, .kernel = &selectByTopBit<uint64_t> },
        { .opcode = F32x4RelaxedMin, .choice = 0, .kernel = &twin<F32x4Min> },
        { .opcode = F32x4RelaxedMin,
          .choice = 1,
          .kernel = &binaryLanes<F32, &relaxedExtremum<F32, Extremum::Min, 1>> },
        { .opcode = F32x4RelaxedMin,
          .choice = 2,
          .kernel = &binaryLanes<F32, &relaxedExtremum<F32, Extremum::Min, 2>> },
        { .opcode = F32x4RelaxedMin,
          .choice = 3,
          .kernel = &binaryLanes<F32, &relaxedExtremum<F32, Extremum::Min, 3>> },
        { .opcode = F32x4RelaxedMax, .choice = 0, .kernel = &twin<F32x4Max> },
        { .opcode = F32x4RelaxedMax,
          .choice = 1,
          .kernel = &binaryLanes<F32, &relaxedExtremum<F32, Extremum::Max, 1>> },
        { .opcode = F32x4RelaxedMax,
          .choice = 2,
          .kernel = &binaryLanes<F32, &relaxedExtremum<F32, Extremum::Max, 2>> },
        { .opcode = F32x4RelaxedMax,
          .choice = 3,
          .kernel = &binaryLanes<F32, &relaxedExtremum<F32, Extremum::Max, 3>> },
        { .opcode = F64x2RelaxedMin, .choice = 0, .kernel = &twin<F64x2Min> },
        { .opcode = F64x2RelaxedMin,
          .choice = 1,
          .kernel = &binaryLanes<F64, &relaxedExtremum<F64, Extremum::Min, 1>> },
        { .opcode = F64x2RelaxedMin,
          .choice = 2,
          .kernel = &binaryLanes<F64, &relaxedExtremum<F64, Extremum::Min, 2>> },
        { .opcode = F64x2RelaxedMin,
          .choice = 3,
          .kernel = &binaryLanes<F64, &relaxedExtremum<F64, Extremum::Min, 3>> },
        { .opcode = F64x2RelaxedMax, .choice = 0, .kernel = &twin<F64x2Max> },
        { .opcode = F64x2RelaxedMax,
          .choice = 1,
          .kernel = &binaryLanes<F64, &relaxedExtremum<F64, Extremum::Max, 1>> },
        { .opcode = F64x2RelaxedMax,
          .choice = 2,
          .kernel = &binaryLanes<F64, &relaxedExtremum<F64, Extremum::Max, 2>> },
        { .opcode = F64x2RelaxedMax,
          .choice = 3,
          .kernel = &binaryLanes<F64, &relaxedExtremum<F64, Extremum::Max, 3>> },
        { .opcode = I16x8RelaxedQ15mulrS, .choice = 0, .kernel = &twin<I16x8Q15mulrSatS> },
        { .opcode = I16x8RelaxedQ15mulrS,
          .choice = 1,
          .kernel = &binaryLanes<uint16_t, &q15MulRoundWrapping> },
        { .opcode = I16x8RelaxedDotI8x16I7x16S,
          .choice = 0,
          .kernel = &binaryLanes<uint16_t, &dotLane<Signed, PairSum::Exact>> },
        { .opcode = I16x8RelaxedDotI8x16I7x16S,
          .choice = 1,
          .kernel = &binaryLanes<uint16_t, &dotLane<Unsigned, PairSum::Saturated>> },
        { .opcode = I16x8RelaxedDotI8x16I7x16S,
          .choice = 2,
          .kernel = &binaryLanes<uint16_t, &dotLane<Signed, PairSum::Saturated>> },
        { .opcode = I32x4RelaxedDotI8x16I7x16AddS,
          .choice = 0,
          .kernel = &ternaryLanes<uint32_t, &dotAddLane<Signed, PairSum::Exact>> },
        { .opcode = I32x4RelaxedDotI8x16I7x16AddS,
          .choice = 1,
          .kernel = &ternaryLanes<uint32_t, &dotAddLane<Unsigned, PairSum::Saturated>> },
        { .opcode = I32x4RelaxedDotI8x16I7x16AddS,
          .choice = 2,
          .kernel = &ternaryLanes<uint32_t, &dotAddLane<Signed, PairSum::Saturated>> },
        { .opcode = I32x4RelaxedDotI8x16I7x16AddS,
          .choice = 3,
          .kernel = &ternaryLanes<uint32_t, &dotAddLane<Unsigned, PairSum::Exact>> },
    });

    static_assert(
        [] {
            if (RelaxedKernels.size() != RelaxedChoiceTable.size())
                return false;
            for (auto const index: std::views::iota(std::size_t { 0 }, RelaxedKernels.size()))
            {
                auto const& kernel = RelaxedKernels.at(index);
                auto const& text = RelaxedChoiceTable.at(index);
                if (kernel.opcode != text.opcode || kernel.choice != text.choice || kernel.kernel == nullptr)
                    return false;
            }
            return true;
        }(),
        "RelaxedKernels: one kernel per RelaxedChoiceTable row, at its index");
} // namespace

runtime::V128 evaluateRelaxed(binary::Opcode opcode,
                              uint8_t choice,
                              std::span<runtime::V128 const> operands) noexcept
{
    ISOLINE_PRECONDITION(isRelaxed(opcode));
    ISOLINE_PRECONDITION(choice < relaxedChoiceCount(opcode));
    ISOLINE_PRECONDITION(operands.size()
                         == binary::signatureInfo(binary::opcodeInfo(opcode).signature).paramCount);
    auto const index = detail::RelaxedChoiceSpans.at(relaxedIndexOf(opcode)).first + choice;
    return RelaxedKernels.at(index).kernel(operands);
}

} // namespace isoline::numerics
