// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>
#include <isoline/compiler/machine/testing/SmtLib.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/NumericKernels.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::machine::applyEffects;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::builtEffectsOf;
using isoline::compiler::machine::EffectTerms;
using isoline::compiler::machine::evaluate;
using isoline::compiler::machine::Meaning;
using isoline::compiler::machine::MeaningBuilder;
using isoline::compiler::machine::MeaningOp;
using isoline::compiler::machine::testing::evaluateWithKernels;
using isoline::compiler::machine::testing::smtLibDeclarationsOf;
using isoline::compiler::machine::testing::smtLibMemoryOf;
using isoline::compiler::machine::testing::smtLibOf;
using isoline::numerics::NumericKernel;
namespace meaning = isoline::compiler::machine::meaning;

namespace
{

/// A value of @p width bits.
constexpr BitVector bits(uint64_t low, uint8_t width, uint64_t high = 0)
{
    return BitVector { .low = low, .high = high, .width = width };
}

/// What @p built computes on @p variables.
template <std::size_t N>
constexpr BitVector valueOf(Meaning<N> const& built, std::span<BitVector const> variables)
{
    return evaluate(built.nodes, built.root, variables);
}

/// v0 + v1, both of @p Width bits.
template <uint8_t Width>
constexpr auto Sum = [] {
    auto builder = MeaningBuilder<3> {};
    auto const sum = meaning::add(builder.variable(0, Width), builder.variable(1, Width));
    return builder.finish(sum);
}();

/// v0 OP v1 at 32 bits, for a binary operation OP of namespace meaning.
template <auto Operation>
constexpr auto binaryOf32(uint64_t lhs, uint64_t rhs)
{
    auto builder = MeaningBuilder<3> {};
    auto const result = Operation(builder.variable(0, 32), builder.variable(1, 32));
    auto const built = builder.finish(result);
    auto const variables = std::array { bits(lhs, 32), bits(rhs, 32) };
    return valueOf(built, variables);
}

/// ite(v0 == 0, v1, v2) at 32 bits.
constexpr auto Choice = [] {
    auto builder = MeaningBuilder<6> {};
    auto const zero = builder.constant(0, 32);
    auto const isZero = meaning::equal(builder.variable(0, 32), zero);
    auto const chosen = meaning::ifThenElse(isZero, builder.variable(1, 32), builder.variable(2, 32));
    return builder.finish(chosen);
}();

/// Whether calling @p Build is a constant expression.
template <auto Build>
concept IsConstantExpression = requires { typename std::bool_constant<(static_cast<void>(Build()), true)>; };

constexpr auto WellTypedAdd = [] {
    auto builder = MeaningBuilder<3> {};
    return builder.finish(meaning::add(builder.variable(0, 32), builder.variable(1, 32))).root;
};

constexpr auto MismatchedAdd = [] {
    auto builder = MeaningBuilder<3> {};
    return builder.finish(meaning::add(builder.variable(0, 32), builder.variable(1, 64))).root;
};

constexpr auto ExtractPastTheWidth = [] {
    auto builder = MeaningBuilder<2> {};
    return builder.finish(meaning::extract(builder.variable(0, 32), 32, 0)).root;
};

constexpr auto OverfullBuilder = [] {
    auto builder = MeaningBuilder<2> {};
    return builder.finish(meaning::add(builder.variable(0, 32), builder.variable(1, 32))).root;
};

/// apply(kernel, v0, v1) of two operands of @p Width bits.
template <NumericKernel Kernel, uint8_t Width>
constexpr auto BinaryApplication = [] {
    auto builder = MeaningBuilder<3> {};
    auto const applied = meaning::apply(Kernel, builder.variable(0, Width), builder.variable(1, Width));
    return builder.finish(applied);
}();

/// apply(kernel, v0) of one operand of @p Width bits.
template <NumericKernel Kernel, uint8_t Width>
constexpr auto UnaryApplication = [] {
    auto builder = MeaningBuilder<2> {};
    auto const applied = meaning::apply(Kernel, builder.variable(0, Width));
    return builder.finish(applied);
}();

/// What @p built computes, its kernels applied, on @p variables.
template <std::size_t N>
BitVector appliedOf(Meaning<N> const& built, std::initializer_list<BitVector> variables)
{
    return evaluateWithKernels(
        built.nodes, built.root, std::span<BitVector const>(variables.begin(), variables.size()));
}

/// The bits of the f32 @p value, 32 bits wide.
BitVector f32(float value)
{
    return bits(std::bit_cast<uint32_t>(value), 32);
}

/// The bits of the f64 @p value, 64 bits wide.
BitVector f64(double value)
{
    return bits(std::bit_cast<uint64_t>(value), 64);
}

/// An apply of a kernel to an operand of the wrong width.
constexpr auto MisappliedKernel = [] {
    auto builder = MeaningBuilder<2> {};
    return builder
        .finish(meaning::apply(NumericKernel::F32Add, builder.variable(0, 32), builder.variable(1, 64)))
        .root;
};

/// evaluate() of an Apply, which it refuses.
constexpr auto EvaluatedApplication = [] {
    auto const variables = std::array { bits(0, 32), bits(0, 32) };
    return evaluate(BinaryApplication<NumericKernel::F32Add, 32>.nodes,
                    BinaryApplication<NumericKernel::F32Add, 32>.root,
                    variables)
        .low;
};

/// call(7, v0, v1) of a 64- and a 32-bit operand, 64 bits wide (#541's E19).
constexpr auto Called = [] {
    auto builder = MeaningBuilder<3> {};
    return builder.finish(meaning::call(7, 64, builder.variable(0, 64), builder.variable(1, 32)));
}();

/// call(9, v0 … v6) of seven operands of widths 8 to 14, 32 bits wide: every operand a call may read.
constexpr auto CalledWithSeven = [] {
    auto builder = MeaningBuilder<8> {};
    return builder.finish(meaning::call(9,
                                        32,
                                        builder.variable(0, 8),
                                        builder.variable(1, 9),
                                        builder.variable(2, 10),
                                        builder.variable(3, 11),
                                        builder.variable(4, 12),
                                        builder.variable(5, 13),
                                        builder.variable(6, 14)));
}();

/// evaluate() of a Call, which it refuses.
constexpr auto EvaluatedCall = [] {
    auto const variables = std::array { bits(0, 64), bits(0, 32) };
    return evaluate(Called.nodes, Called.root, variables).low;
};

/// evaluate() of an add, which it interprets.
constexpr auto EvaluatedSum = [] {
    auto const variables = std::array { bits(1, 32), bits(2, 32) };
    return evaluate(Sum<32>.nodes, Sum<32>.root, variables).low;
};

} // namespace

TEST_CASE("Meaning.addWrapsAt32Bits")
{
    auto const variables = std::array { bits(0xFFFF'FFFF, 32), bits(1, 32) };
    CHECK(valueOf(Sum<32>, variables) == bits(0, 32));
    auto const wide = std::array { bits(0xFFFF'FFFF, 64), bits(1, 64) };
    CHECK(valueOf(Sum<64>, wide) == bits(0x1'0000'0000, 64));
}

TEST_CASE("Meaning.arithmeticCarriesAcross64BitsAt128")
{
    auto const sum = std::array { bits(~uint64_t { 0 }, 128, 1), bits(1, 128) };
    CHECK(valueOf(Sum<128>, sum) == bits(0, 128, 2));
    auto const wraps = std::array { bits(~uint64_t { 0 }, 128, ~uint64_t { 0 }), bits(1, 128) };
    CHECK(valueOf(Sum<128>, wraps) == bits(0, 128, 0));

    auto builder = MeaningBuilder<4> {};
    auto const lhs = builder.variable(0, 128);
    auto const rhs = builder.variable(1, 128);
    auto const product = builder.finish(meaning::mul(lhs, rhs));
    auto const difference = builder.finish(meaning::sub(lhs, rhs));
    // (2^64 - 1)^2 = 2^128 - 2^65 + 1.
    auto const squares = std::array { bits(~uint64_t { 0 }, 128), bits(~uint64_t { 0 }, 128) };
    CHECK(valueOf(product, squares) == bits(1, 128, ~uint64_t { 0 } - 1));
    auto const borrows = std::array { bits(0, 128, 1), bits(1, 128) };
    CHECK(valueOf(difference, borrows) == bits(~uint64_t { 0 }, 128, 0));
}

TEST_CASE("Meaning.shiftsDoNotMaskTheirCount")
{
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::shl(a, b);
          }>(1, 33)
          == bits(0, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::shl(a, b);
          }>(1, 31)
          == bits(0x8000'0000, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::lshr(a, b);
          }>(0x8000'0000, 32)
          == bits(0, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::lshr(a, b);
          }>(0x8000'0000, 31)
          == bits(1, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::ashr(a, b);
          }>(0x8000'0000, 40)
          == bits(0xFFFF'FFFF, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::ashr(a, b);
          }>(0x8000'0000, 4)
          == bits(0xF800'0000, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::ashr(a, b);
          }>(0x4000'0000, 4)
          == bits(0x0400'0000, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::ashr(a, b);
          }>(0x4000'0000, 32)
          == bits(0, 32));
}

TEST_CASE("Meaning.rotatesTakeTheirCountModuloTheWidth")
{
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::rotl(a, b);
          }>(0x8000'0001, 1)
          == bits(3, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::rotl(a, b);
          }>(0x8000'0001, 33)
          == bits(3, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::rotl(a, b);
          }>(0x1234'5678, 32)
          == bits(0x1234'5678, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::rotr(a, b);
          }>(3, 1)
          == bits(0x8000'0001, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::rotr(a, b);
          }>(3, 0)
          == bits(3, 32));

    // A count of 2^64 + 1 at width 96: 2^64 mod 96 is 64, so the rotate is by 65.
    auto builder = MeaningBuilder<3> {};
    auto const rotated = builder.finish(meaning::rotl(builder.variable(0, 96), builder.variable(1, 96)));
    auto const variables = std::array { bits(1, 96), bits(1, 96, 1) };
    CHECK(valueOf(rotated, variables) == bits(0, 96, 2));
}

TEST_CASE("Meaning.bitwiseOperations")
{
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::bitAnd(a, b);
          }>(0xFF00'FF00, 0x0FF0'0FF0)
          == bits(0x0F00'0F00, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::bitOr(a, b);
          }>(0xFF00'0000, 0x0000'00FF)
          == bits(0xFF00'00FF, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::bitXor(a, b);
          }>(0xFFFF'0000, 0xFF00'FF00)
          == bits(0x00FF'FF00, 32));
    CHECK(binaryOf32<[](auto a, auto) {
              return meaning::bitNot(a);
          }>(0xFFFF'0000, 0)
          == bits(0x0000'FFFF, 32));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::unsignedLess(a, b);
          }>(1, 0xFFFF'FFFF)
          == bits(1, 1));
    CHECK(binaryOf32<[](auto a, auto b) {
              return meaning::unsignedLess(a, b);
          }>(0xFFFF'FFFF, 1)
          == bits(0, 1));
}

TEST_CASE("Meaning.extractAndConcatRoundTrip")
{
    auto builder = MeaningBuilder<8> {};
    auto const value = builder.variable(0, 64);
    auto const topHalf = meaning::extract(value, 63, 32);
    auto const bottomHalf = meaning::extract(value, 31, 0);
    auto const joined = builder.finish(meaning::concat(topHalf, bottomHalf));
    auto const swapped = builder.finish(meaning::concat(bottomHalf, topHalf));
    auto const extended = builder.finish(meaning::zeroExtend(bottomHalf, 128));
    auto const signExtended = builder.finish(meaning::signExtend(topHalf, 128));
    auto const variables = std::array { bits(0x8765'4321'1234'5678, 64) };
    CHECK(valueOf(joined, variables) == variables[0]);
    CHECK(valueOf(swapped, variables) == bits(0x1234'5678'8765'4321, 64));
    CHECK(valueOf(extended, variables) == bits(0x1234'5678, 128));
    CHECK(valueOf(signExtended, variables) == bits(0xFFFF'FFFF'8765'4321, 128, ~uint64_t { 0 }));
}

TEST_CASE("Meaning.fullWidthExtensionsAndShiftsAt128")
{
    auto builder = MeaningBuilder<6> {};
    auto const value = builder.variable(0, 128);
    auto const count = builder.variable(1, 128);
    auto const same = builder.finish(meaning::signExtend(value, 128));
    auto const sameZero = builder.finish(meaning::zeroExtend(value, 128));
    auto const shifted = builder.finish(meaning::ashr(value, count));
    auto const negative = bits(0, 128, 0x8000'0000'0000'0000);
    auto const byNothing = std::array { negative, bits(0, 128) };
    CHECK(valueOf(same, byNothing) == negative);
    CHECK(valueOf(sameZero, byNothing) == negative);
    CHECK(valueOf(shifted, byNothing) == negative);
    auto const byOne = std::array { negative, bits(1, 128) };
    CHECK(valueOf(shifted, byOne) == bits(0, 128, 0xC000'0000'0000'0000));
    auto const byHundred = std::array { negative, bits(100, 128) };
    CHECK(valueOf(shifted, byHundred) == bits(~uint64_t { 0 } << 27U, 128, ~uint64_t { 0 }));
}

TEST_CASE("Meaning.signedLessIsTwosComplement")
{
    auto const less = [](uint64_t lhs, uint64_t rhs) {
        return binaryOf32<[](auto a, auto b) {
            return meaning::signedLess(a, b);
        }>(lhs, rhs);
    };
    CHECK(less(0x8000'0000, 0) == bits(1, 1));
    CHECK(less(0, 0x8000'0000) == bits(0, 1));
    CHECK(less(0xFFFF'FFFF, 0) == bits(1, 1));
    CHECK(less(0xFFFF'FFFE, 0xFFFF'FFFF) == bits(1, 1));
    CHECK(less(1, 2) == bits(1, 1));
    CHECK(less(2, 2) == bits(0, 1));

    auto builder = MeaningBuilder<3> {};
    auto const wide = builder.finish(meaning::signedLess(builder.variable(0, 128), builder.variable(1, 128)));
    auto const variables = std::array { bits(0, 128, 0x8000'0000'0000'0000), bits(0, 128) };
    CHECK(valueOf(wide, variables) == bits(1, 1));
}

TEST_CASE("Meaning.ifThenElseSelects")
{
    auto const zero = std::array { bits(0, 32), bits(11, 32), bits(22, 32) };
    auto const other = std::array { bits(5, 32), bits(11, 32), bits(22, 32) };
    CHECK(valueOf(Choice, zero) == bits(11, 32));
    CHECK(valueOf(Choice, other) == bits(22, 32));
}

TEST_CASE("Meaning.loadReadsLittleEndian")
{
    auto builder = MeaningBuilder<3> {};
    auto const address = builder.variable(0, 64);
    auto const word = builder.finish(meaning::load(address, 4));
    auto const byte = builder.finish(meaning::load(address, 1));
    auto const memory = std::array<uint8_t, 6> { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
    auto const at1 = std::array { bits(1, 64) };
    CHECK(evaluate(word.nodes, word.root, at1, memory) == bits(0x4433'2211, 32));
    CHECK(evaluate(byte.nodes, byte.root, at1, memory) == bits(0x11, 8));
    CHECK(smtLibOf(byte.nodes, byte.root) == "(select mem v0)");
    CHECK(smtLibOf(word.nodes, word.root)
          == "(concat (select mem (bvadd v0 #x0000000000000003)) (select mem (bvadd v0 #x0000000000000002)) "
             "(select mem (bvadd v0 #x0000000000000001)) (select mem v0))");
}

TEST_CASE("Meaning.evaluatesAtBuildTime")
{
    static constexpr auto Variables = std::array { bits(0xFFFF'FFFF, 32), bits(2, 32) };
    static_assert(valueOf(Sum<32>, Variables) == bits(1, 32));
    static constexpr auto Chosen = std::array { bits(0, 32), bits(7, 32), bits(9, 32) };
    static_assert(valueOf(Choice, Chosen) == bits(7, 32));
    static_assert(binaryOf32<[](auto a, auto b) {
                      return meaning::signedLess(a, b);
                  }>(0x8000'0000, 0)
                  == bits(1, 1));
    CHECK(valueOf(Sum<32>, Variables) == bits(1, 32));
}

TEST_CASE("Meaning.printsSmtLib")
{
    CHECK(smtLibOf(Sum<32>.nodes, Sum<32>.root) == "(bvadd v0 v1)");
    CHECK(smtLibOf(Choice.nodes, Choice.root) == "(ite (= v0 #x00000000) v1 v2)");

    auto builder = MeaningBuilder<16> {};
    auto const value = builder.variable(0, 32);
    auto const count = builder.variable(1, 32);
    auto const bit = meaning::extract(value, 0, 0);
    auto const printed = [](auto const& built) {
        return smtLibOf(built.nodes, built.root);
    };
    CHECK(printed(builder.finish(meaning::equal(value, count))) == "(ite (= v0 v1) #b1 #b0)");
    CHECK(printed(builder.finish(meaning::ifThenElse(bit, value, count)))
          == "(ite (= ((_ extract 0 0) v0) #b1) v0 v1)");
    CHECK(printed(builder.finish(meaning::ifThenElse(meaning::unsignedLess(value, count), value, count)))
          == "(ite (bvult v0 v1) v0 v1)");
    CHECK(printed(builder.finish(meaning::signedLess(value, count))) == "(ite (bvslt v0 v1) #b1 #b0)");
    CHECK(printed(builder.finish(meaning::zeroExtend(value, 64))) == "((_ zero_extend 32) v0)");
    CHECK(printed(builder.finish(meaning::signExtend(value, 64))) == "((_ sign_extend 32) v0)");
    CHECK(
        printed(builder.finish(meaning::rotl(value, count)))
        == "(bvor (bvshl v0 (bvurem v1 #x00000020)) (bvlshr v0 (bvsub #x00000020 (bvurem v1 #x00000020))))");
    CHECK(printed(builder.finish(builder.constant(5, 3))) == "#b101");
}

TEST_CASE("Meaning.widthMismatchIsRefusedAtBuildTime")
{
    STATIC_CHECK(IsConstantExpression<WellTypedAdd>);
    STATIC_CHECK_FALSE(IsConstantExpression<MismatchedAdd>);
    STATIC_CHECK_FALSE(IsConstantExpression<ExtractPastTheWidth>);
    STATIC_CHECK_FALSE(IsConstantExpression<OverfullBuilder>);
}

TEST_CASE("Meaning.divisionIsSmtLibs")
{
    constexpr auto Udiv = [](auto lhs, auto rhs) {
        return meaning::unsignedDiv(lhs, rhs);
    };
    constexpr auto Urem = [](auto lhs, auto rhs) {
        return meaning::unsignedRem(lhs, rhs);
    };
    constexpr auto Sdiv = [](auto lhs, auto rhs) {
        return meaning::signedDiv(lhs, rhs);
    };
    constexpr auto Srem = [](auto lhs, auto rhs) {
        return meaning::signedRem(lhs, rhs);
    };
    static_assert(binaryOf32<Udiv>(7, 2) == bits(3, 32));
    CHECK(binaryOf32<Udiv>(0xFFFF'FFFE, 3) == bits(0x5555'5554, 32));
    CHECK(binaryOf32<Urem>(0xFFFF'FFFE, 3) == bits(2, 32));
    // A zero divisor: bvudiv's all ones, bvurem's dividend, and the signed ones defined through them.
    CHECK(binaryOf32<Udiv>(9, 0) == bits(0xFFFF'FFFF, 32));
    CHECK(binaryOf32<Urem>(9, 0) == bits(9, 32));
    CHECK(binaryOf32<Sdiv>(9, 0) == bits(0xFFFF'FFFF, 32));
    CHECK(binaryOf32<Sdiv>(0xFFFF'FFF7, 0) == bits(1, 32));
    CHECK(binaryOf32<Srem>(0xFFFF'FFF7, 0) == bits(0xFFFF'FFF7, 32));
    // Toward zero, the remainder signed as the dividend; INT_MIN / -1 wraps.
    CHECK(binaryOf32<Sdiv>(0xFFFF'FFF9, 2) == bits(0xFFFF'FFFD, 32));
    CHECK(binaryOf32<Srem>(0xFFFF'FFF9, 2) == bits(0xFFFF'FFFF, 32));
    CHECK(binaryOf32<Srem>(7, 0xFFFF'FFFE) == bits(1, 32));
    CHECK(binaryOf32<Sdiv>(0x8000'0000, 0xFFFF'FFFF) == bits(0x8000'0000, 32));
    CHECK(binaryOf32<Srem>(0x8000'0000, 0xFFFF'FFFF) == bits(0, 32));

    // At 128 bits, by long division: (2^127 + 5) / 3 and its remainder, and a divisor above 2^64.
    auto builder = MeaningBuilder<4> {};
    auto const lhs = builder.variable(0, 128);
    auto const rhs = builder.variable(1, 128);
    auto const quotient = builder.finish(meaning::unsignedDiv(lhs, rhs));
    auto const remainder = builder.finish(meaning::unsignedRem(lhs, rhs));
    auto const byThree = std::array { bits(5, 128, 0x8000'0000'0000'0000), bits(3, 128) };
    CHECK(valueOf(quotient, byThree) == bits(0xAAAA'AAAA'AAAA'AAAC, 128, 0x2AAA'AAAA'AAAA'AAAA));
    CHECK(valueOf(remainder, byThree) == bits(1, 128));
    auto const wide = std::array { bits(7, 128, 0xFFFF'FFFF'FFFF'FFFF), bits(0, 128, 0x8000'0000'0000'0000) };
    CHECK(valueOf(quotient, wide) == bits(1, 128));
    CHECK(valueOf(remainder, wide) == bits(7, 128, 0x7FFF'FFFF'FFFF'FFFF));

    CHECK(smtLibOf(quotient.nodes, quotient.root) == "(bvudiv v0 v1)");
    CHECK(smtLibOf(remainder.nodes, remainder.root) == "(bvurem v0 v1)");
}

TEST_CASE("Meaning.sharedNodesAreEvaluatedOnce")
{
    // x(k+1) = x(k) + x(k), 64 deep: a DAG of 65 nodes that is 2^64 nodes as a tree. Each node is evaluated
    // once, so it is quick; v0 = 1 doubles 64 times, which wraps to 0 at 64 bits.
    auto builder = MeaningBuilder<66> {};
    auto term = builder.variable(0, 64);
    for ([[maybe_unused]] auto const level: std::views::iota(0, 64))
        term = meaning::add(term, term);
    auto const built = builder.finish(term);
    auto const one = std::array { bits(1, 64) };
    CHECK(valueOf(built, one) == bits(0, 64));
    auto const three = std::array { bits(3, 64) };
    CHECK(valueOf(built, three) == bits(0, 64));
}

TEST_CASE("Meaning.sharedApplicationsAreEvaluatedOnce")
{
    // The same DAG of kernel applications: x(k+1) = x(k) + x(k) in f64, 64 deep. evaluateWithKernels()
    // reaches each node once too, so that 1.0 doubles 64 times, to 2^64, quickly.
    auto builder = MeaningBuilder<66> {};
    auto term = builder.variable(0, 64);
    for ([[maybe_unused]] auto const level: std::views::iota(0, 64))
        term = meaning::apply(NumericKernel::F64Add, term, term);
    auto const built = builder.finish(term);
    CHECK(appliedOf(built, { f64(1.0) }) == f64(0x1p64));
}

TEST_CASE("Meaning.applyIsUninterpretedInSmtLib")
{
    // An Apply prints as an application of the uninterpreted function its kernel names, declared over bit
    // vectors of its widths; each kernel once, in NumericKernel order.
    auto builder = MeaningBuilder<6> {};
    auto const sum = meaning::apply(NumericKernel::F32Add, builder.variable(0, 32), builder.variable(1, 32));
    auto const root = meaning::apply(NumericKernel::F32Sqrt, meaning::apply(NumericKernel::F32Add, sum, sum));
    auto const built = builder.finish(root);
    CHECK(smtLibOf(built.nodes, built.root)
          == "(isoline.f32.sqrt (isoline.f32.add (isoline.f32.add v0 v1) (isoline.f32.add v0 v1)))");
    CHECK(smtLibDeclarationsOf(built.nodes, built.root)
          == "(declare-fun isoline.f32.add ((_ BitVec 32) (_ BitVec 32)) (_ BitVec 32))\n"
             "(declare-fun isoline.f32.sqrt ((_ BitVec 32)) (_ BitVec 32))\n");
    // A comparison's result is 1 bit; a conversion's widths are its source's and its result's.
    auto const& less = BinaryApplication<NumericKernel::F64Lt, 64>;
    CHECK(smtLibDeclarationsOf(less.nodes, less.root)
          == "(declare-fun isoline.f64.lt ((_ BitVec 64) (_ BitVec 64)) (_ BitVec 1))\n");
    auto const& converted = UnaryApplication<NumericKernel::F32ConvertI64U, 64>;
    CHECK(smtLibOf(converted.nodes, converted.root) == "(isoline.f32.convert_i64_u v0)");
    CHECK(smtLibDeclarationsOf(converted.nodes, converted.root)
          == "(declare-fun isoline.f32.convert_i64_u ((_ BitVec 64)) (_ BitVec 32))\n");
    CHECK(smtLibDeclarationsOf(Sum<32>.nodes, Sum<32>.root).empty());
}

TEST_CASE("Meaning.applyIsRefusedByConstexprEvaluate")
{
    // evaluate() interprets every operation but Apply: a meaning applying a kernel is no constant expression,
    // and a kernel applied to an operand of another width does not build.
    using isoline::compiler::machine::evaluateInterprets;
    STATIC_CHECK_FALSE(evaluateInterprets(MeaningOp::Apply));
    STATIC_CHECK(evaluateInterprets(MeaningOp::Add));
    STATIC_CHECK(IsConstantExpression<EvaluatedSum>);
    STATIC_CHECK_FALSE(IsConstantExpression<EvaluatedApplication>);
    STATIC_CHECK_FALSE(IsConstantExpression<MisappliedKernel>);
    constexpr auto const& Node = BinaryApplication<NumericKernel::F32Add, 32>.nodes[2];
    STATIC_CHECK(Node.op == MeaningOp::Apply);
    STATIC_CHECK(Node.literal == std::to_underlying(NumericKernel::F32Add));
    STATIC_CHECK(Node.width == 32);
}

TEST_CASE("Meaning.evaluateWithKernelsAppliesFloatArithmetic")
{
    namespace numerics = isoline::numerics;
    using isoline::runtime::F32;
    using isoline::runtime::F64;
    CHECK(appliedOf(BinaryApplication<NumericKernel::F32Add, 32>, { f32(1.5F), f32(2.25F) }) == f32(3.75F));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F64Sub, 64>, { f64(1.0), f64(0.25) }) == f64(0.75));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F64Mul, 64>, { f64(3.0), f64(-0.5) }) == f64(-1.5));
    // A NaN result is numerics' canonical NaN: 0 / 0.
    CHECK(appliedOf(BinaryApplication<NumericKernel::F32Div, 32>, { f32(0.0F), f32(0.0F) })
          == bits(numerics::fdiv(F32 {}, F32 {}).bits, 32));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F64Sqrt, 64>, { f64(2.0) })
          == bits(numerics::sqrt(F64 { std::bit_cast<uint64_t>(2.0) }).bits, 64));
}

TEST_CASE("Meaning.evaluateWithKernelsAppliesMinMaxAndRounding")
{
    // min and max order -0 below +0; nearest rounds ties to even.
    CHECK(appliedOf(BinaryApplication<NumericKernel::F32Min, 32>, { f32(0.0F), f32(-0.0F) }) == f32(-0.0F));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F64Max, 64>, { f64(-0.0), f64(0.0) }) == f64(0.0));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F32Nearest, 32>, { f32(2.5F) }) == f32(2.0F));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F64Ceil, 64>, { f64(-1.5) }) == f64(-1.0));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F64Floor, 64>, { f64(-1.5) }) == f64(-2.0));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F32Trunc, 32>, { f32(-1.75F) }) == f32(-1.0F));
}

TEST_CASE("Meaning.evaluateWithKernelsAppliesComparisons")
{
    // A comparison is 1 bit; a NaN compares unordered: not equal, and neither less nor greater.
    auto const nan = f32(std::bit_cast<float>(uint32_t { 0x7FC0'0000 }));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F32Lt, 32>, { f32(1.0F), f32(2.0F) }) == bits(1, 1));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F32Lt, 32>, { nan, f32(2.0F) }) == bits(0, 1));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F32Ne, 32>, { nan, nan }) == bits(1, 1));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F64Eq, 64>, { f64(0.0), f64(-0.0) }) == bits(1, 1));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F64Ge, 64>, { f64(1.0), f64(2.0) }) == bits(0, 1));
}

TEST_CASE("Meaning.evaluateWithKernelsAppliesConversions")
{
    // From integers, rounded to nearest; demote and promote; the saturating truncations, NaN to 0.
    CHECK(appliedOf(UnaryApplication<NumericKernel::F32ConvertI32S, 32>, { bits(0xFFFF'FFFF, 32) })
          == f32(-1.0F));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F64ConvertI64U, 64>, { bits(~uint64_t { 0 }, 64) })
          == f64(18446744073709551616.0));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F32DemoteF64, 64>, { f64(0.5) }) == f32(0.5F));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F64PromoteF32, 32>, { f32(0.25F) }) == f64(0.25));
    CHECK(appliedOf(UnaryApplication<NumericKernel::I32TruncSatF32S, 32>, { f32(-1e10F) })
          == bits(0x8000'0000, 32));
    CHECK(appliedOf(UnaryApplication<NumericKernel::I64TruncSatF64U, 64>, { f64(-3.0) }) == bits(0, 64));
    CHECK(appliedOf(UnaryApplication<NumericKernel::I32TruncSatF64U, 64>,
                    { f64(std::bit_cast<double>(uint64_t { 0x7FF8'0000'0000'0000 })) })
          == bits(0, 32));
}

TEST_CASE("Meaning.evaluateWithKernelsAppliesSimdFloat")
{
    // A SIMD kernel by its opcode's numerics kernel, lane for lane.
    using isoline::binary::Opcode;
    using isoline::runtime::V128;
    auto const vectorOf = [](V128 vector) {
        return bits(vector.lanes[0], 128, vector.lanes[1]);
    };
    auto const lhs = V128 { .lanes = { 0x4000'0000'3F80'0000, 0xBF80'0000'4040'0000 } }; // 1, 2, 3, -1
    auto const rhs = V128 { .lanes = { 0x3F80'0000'3F80'0000, 0x3F80'0000'3F80'0000 } }; // 1, 1, 1, 1
    CHECK(appliedOf(BinaryApplication<NumericKernel::F32x4Add, 128>, { vectorOf(lhs), vectorOf(rhs) })
          == vectorOf(isoline::numerics::simdBinaryKernel(Opcode::F32x4Add)(lhs, rhs)));
    CHECK(appliedOf(BinaryApplication<NumericKernel::F32x4Lt, 128>, { vectorOf(lhs), vectorOf(rhs) })
          == vectorOf(isoline::numerics::simdBinaryKernel(Opcode::F32x4Lt)(lhs, rhs)));
    CHECK(appliedOf(UnaryApplication<NumericKernel::F64x2PromoteLowF32x4, 128>, { vectorOf(lhs) })
          == vectorOf(isoline::numerics::simdUnaryKernel(Opcode::F64x2PromoteLowF32x4)(lhs)));
    CHECK(appliedOf(UnaryApplication<NumericKernel::I32x4TruncSatF32x4S, 128>, { vectorOf(lhs) })
          == bits(0x0000'0002'0000'0001, 128, 0xFFFF'FFFF'0000'0003));
}

TEST_CASE("Meaning.perLaneOfI16x8Add")
{
    // perLane() and lane() build i16x8.add: each 16-bit lane the sum of the operands' lanes, wrapping, the
    // same as numerics' kernel on 32 vector pairs.
    using isoline::binary::Opcode;
    using isoline::runtime::V128;
    constexpr auto Add = [] {
        auto builder = MeaningBuilder<40> {};
        auto const lhs = builder.variable(0, 128);
        auto const rhs = builder.variable(1, 128);
        auto const sum = meaning::perLane(128, 16, [&](unsigned index) {
            return meaning::add(meaning::lane(lhs, index, 16), meaning::lane(rhs, index, 16));
        });
        return builder.finish(sum);
    }();
    STATIC_CHECK(Add.nodes[Add.root].width == 128);
    auto state = uint64_t { 0x9E37'79B9'7F4A'7C15 };
    auto const next = [&state] {
        state = (state * 6364136223846793005U) + 1442695040888963407U;
        return state;
    };
    for ([[maybe_unused]] auto const sample: std::views::iota(0, 32))
    {
        auto const lhs = V128 { .lanes = { next(), next() } };
        auto const rhs = V128 { .lanes = { next(), next() } };
        auto const expected = isoline::numerics::simdBinaryKernel(Opcode::I16x8Add)(lhs, rhs);
        auto const variables =
            std::array { bits(lhs.lanes[0], 128, lhs.lanes[1]), bits(rhs.lanes[0], 128, rhs.lanes[1]) };
        CHECK(evaluate(Add.nodes, Add.root, variables) == bits(expected.lanes[0], 128, expected.lanes[1]));
    }
}

namespace
{

/// A read-modify-write at build time (#528's E7): the 32 bits at v0 replaced by their sum with v1, and a byte
/// 0xAB written at v0 + 4 where v2's low bit is set; its result the old bits.
struct AddInMemory
{
    Meaning<16> meaning;
    isoline::compiler::machine::BuiltEffects effects;
};

constexpr auto addInMemory()
{
    auto builder = MeaningBuilder<16> {};
    auto const address = builder.variable(0, 64);
    auto const old = meaning::load(address, 4);
    auto effects = EffectTerms<16> {};
    effects.add(meaning::store(address, meaning::add(old, builder.variable(1, 32))));
    effects.add(meaning::storeWhen(meaning::extract(builder.variable(2, 8), 0, 0),
                                   meaning::add(address, builder.constant(4, 64)),
                                   builder.constant(0xAB, 8)));
    return AddInMemory { .meaning = builder.finish(old), .effects = builtEffectsOf(effects) };
}

constexpr auto AddInMemoryMeaning = addInMemory();

/// The memory after AddInMemoryMeaning's writes, on @p memory, at build time too.
constexpr std::array<uint8_t, 8> afterAddInMemory(std::array<uint8_t, 8> memory,
                                                  uint64_t addend,
                                                  uint64_t flag)
{
    auto const variables = std::array { bits(0, 64), bits(addend, 32), bits(flag, 8) };
    applyEffects(AddInMemoryMeaning.meaning.nodes, AddInMemoryMeaning.effects.view(), variables, memory);
    return memory;
}

} // namespace

TEST_CASE("Meaning.effectsWriteLittleEndianInOrder")
{
    constexpr auto Before = std::array<uint8_t, 8> { 0xFF, 0xFF, 0xFF, 0xFF, 0x11, 0x22, 0x33, 0x44 };
    static_assert(afterAddInMemory(Before, 2, 0)
                  == std::array<uint8_t, 8> { 1, 0, 0, 0, 0x11, 0x22, 0x33, 0x44 });
    CHECK(afterAddInMemory(Before, 2, 1) == std::array<uint8_t, 8> { 1, 0, 0, 0, 0xAB, 0x22, 0x33, 0x44 });
    // The result reads the memory before the writes.
    auto const variables = std::array { bits(0, 64), bits(2, 32), bits(1, 8) };
    CHECK(evaluate(AddInMemoryMeaning.meaning.nodes, AddInMemoryMeaning.meaning.root, variables, Before)
          == bits(0xFFFF'FFFF, 32));
}

TEST_CASE("Meaning.effectsReadTheMemoryBeforeTheFirstWrite")
{
    // Two writes to one byte: the second's value reads the byte as it was, and its bytes win.
    auto builder = MeaningBuilder<8> {};
    auto const address = builder.variable(0, 64);
    auto const old = meaning::load(address, 1);
    auto effects = EffectTerms<8> {};
    effects.add(meaning::store(address, builder.constant(0x55, 8)));
    effects.add(meaning::store(address, meaning::add(old, builder.constant(1, 8))));
    auto const built = builder.finish(old);
    auto memory = std::array<uint8_t, 2> { 0x10, 0x20 };
    auto const variables = std::array { bits(1, 64) };
    applyEffects(built.nodes, builtEffectsOf(effects).view(), variables, memory);
    CHECK(memory == std::array<uint8_t, 2> { 0x10, 0x21 });
}

TEST_CASE("Meaning.effectsPrintAsStoreChains")
{
    auto const& built = AddInMemoryMeaning;
    CHECK(smtLibMemoryOf(built.meaning.nodes, {}) == "mem");
    CHECK(
        smtLibMemoryOf(built.meaning.nodes, built.effects.view().first(1))
        == "(store (store (store (store mem v0 ((_ extract 7 0) (bvadd (concat (select mem (bvadd v0 "
           "#x0000000000000003)) (select mem (bvadd v0 #x0000000000000002)) (select mem (bvadd v0 "
           "#x0000000000000001)) (select mem v0)) v1))) (bvadd v0 #x0000000000000001) ((_ extract 15 8) "
           "(bvadd "
           "(concat (select mem (bvadd v0 #x0000000000000003)) (select mem (bvadd v0 #x0000000000000002)) "
           "(select mem (bvadd v0 #x0000000000000001)) (select mem v0)) v1))) (bvadd v0 #x0000000000000002) "
           "((_ extract 23 16) (bvadd (concat (select mem (bvadd v0 #x0000000000000003)) (select mem (bvadd "
           "v0 "
           "#x0000000000000002)) (select mem (bvadd v0 #x0000000000000001)) (select mem v0)) v1))) (bvadd v0 "
           "#x0000000000000003) ((_ extract 31 24) (bvadd (concat (select mem (bvadd v0 #x0000000000000003)) "
           "(select mem (bvadd v0 #x0000000000000002)) (select mem (bvadd v0 #x0000000000000001)) (select "
           "mem "
           "v0)) v1)))");
    auto builder = MeaningBuilder<6> {};
    auto effects = EffectTerms<6> {};
    effects.add(meaning::storeWhen(
        meaning::extract(builder.variable(1, 8), 0, 0), builder.variable(0, 64), builder.constant(0xAB, 8)));
    auto const conditional = builder.finish(builder.variable(0, 64));
    CHECK(smtLibMemoryOf(conditional.nodes, builtEffectsOf(effects).view())
          == "(ite (= ((_ extract 0 0) v1) #b1) (store mem v0 ((_ extract 7 0) #xab)) mem)");
}

TEST_CASE("Meaning.memoryOrdersAreOrderedByStrength")
{
    using isoline::compiler::machine::MemoryOrder;
    static_assert(std::to_underlying(MemoryOrder::Plain) == 0,
                  "a zero-initialized order is a plain access's");
    STATIC_CHECK(std::to_underlying(MemoryOrder::SequentiallyConsistent) == 4);
}

TEST_CASE("Meaning.callIsUninterpreted")
{
    // A call (#541's E19) names its callee and how many operands it reads; neither evaluator interprets it,
    // and the SMT-LIB printer states it as an uninterpreted function of its callee and widths, declared once.
    using isoline::compiler::machine::evaluateInterprets;
    STATIC_CHECK_FALSE(evaluateInterprets(MeaningOp::Call));
    STATIC_CHECK_FALSE(IsConstantExpression<EvaluatedCall>);
    constexpr auto const& Node = Called.nodes[Called.root];
    STATIC_CHECK(Node.op == MeaningOp::Call);
    STATIC_CHECK(isoline::compiler::machine::calleeOf(Node.literal) == 7);
    STATIC_CHECK(isoline::compiler::machine::callOperandCountOf(Node.literal) == 2);
    STATIC_CHECK(Node.width == 64);
    CHECK(smtLibOf(Called.nodes, Called.root) == "(isoline.call7.64.32.64 v0 v1)");
    CHECK(smtLibDeclarationsOf(Called.nodes, Called.root)
          == "(declare-fun isoline.call7.64.32.64 ((_ BitVec 64) (_ BitVec 32)) (_ BitVec 64))\n");
}

TEST_CASE("Meaning.callReadsUpToSevenOperands")
{
    // A stub call's meaning names every operand that decides it (copy_array_inline's six and its type index):
    // past its third, its literal holds them, and the printer states each.
    using isoline::compiler::machine::callOperandCountOf;
    using isoline::compiler::machine::callOperandsOf;
    using isoline::compiler::machine::MaxCallOperands;
    STATIC_CHECK(MaxCallOperands == 7);
    constexpr auto const& Node = CalledWithSeven.nodes[CalledWithSeven.root];
    STATIC_CHECK(isoline::compiler::machine::calleeOf(Node.literal) == 9);
    STATIC_CHECK(callOperandCountOf(Node.literal) == 7);
    STATIC_CHECK(callOperandsOf(Node) == std::array<uint16_t, 7> { 0, 1, 2, 3, 4, 5, 6 });
    CHECK(smtLibOf(CalledWithSeven.nodes, CalledWithSeven.root)
          == "(isoline.call9.8.9.10.11.12.13.14.32 v0 v1 v2 v3 v4 v5 v6)");
    CHECK(smtLibDeclarationsOf(CalledWithSeven.nodes, CalledWithSeven.root)
          == "(declare-fun isoline.call9.8.9.10.11.12.13.14.32 ((_ BitVec 8) (_ BitVec 9) (_ BitVec 10) "
             "(_ BitVec 11) (_ BitVec 12) (_ BitVec 13) (_ BitVec 14)) (_ BitVec 32))\n");
}

TEST_CASE("Meaning.zeroCountsAreTheirBitLadders")
{
    // clz and ctz of a byte are the ladders over its bits, its width of a zero.
    auto leading = MeaningBuilder<64> {};
    auto trailing = MeaningBuilder<64> {};
    auto const clz = leading.finish(meaning::leadingZeros(leading.variable(0, 8)));
    auto const ctz = trailing.finish(meaning::trailingZeros(trailing.variable(0, 8)));
    for (auto const value: std::views::iota(0U, 256U))
    {
        INFO(value);
        auto const variables = std::array { bits(value, 8) };
        auto const byte = static_cast<uint8_t>(value);
        CHECK(valueOf(clz, variables) == bits(static_cast<uint64_t>(std::countl_zero(byte)), 8));
        CHECK(valueOf(ctz, variables) == bits(static_cast<uint64_t>(std::countr_zero(byte)), 8));
    }
}

TEST_CASE("Meaning.callsHoldEveryOperand")
{
    // A call's node keeps its callee, its width and each operand's node, whatever their number.
    auto builder = MeaningBuilder<8> {};
    auto const called = builder.finish(meaning::call(9,
                                                     32,
                                                     builder.variable(0, 8),
                                                     builder.variable(1, 9),
                                                     builder.variable(2, 10),
                                                     builder.variable(3, 11),
                                                     builder.variable(4, 12)));
    auto const& node = called.nodes[called.root];
    CHECK(node.op == MeaningOp::Call);
    CHECK(node.width == 32);
    CHECK((node.literal & 0xFF) == 9);
    REQUIRE(isoline::compiler::machine::operandCountOf(node) == 5);
    auto const operands = isoline::compiler::machine::operandsOf(node);
    for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { 5 }))
    {
        INFO(position);
        CHECK(called.nodes[operands[position]].op == MeaningOp::Variable);
        CHECK(called.nodes[operands[position]].literal == position);
    }
}

TEST_CASE("Meaning.operandsAreCountedByTheOperation")
{
    using isoline::compiler::machine::MeaningNode;
    using isoline::compiler::machine::operandCountOf;
    for (auto const op: { MeaningOp::Variable, MeaningOp::Constant })
        CHECK(operandCountOf(MeaningNode { .op = op, .width = 32 }) == 0);
    for (auto const op: { MeaningOp::Not,
                          MeaningOp::Extract,
                          MeaningOp::ZeroExtend,
                          MeaningOp::SignExtend,
                          MeaningOp::Load })
        CHECK(operandCountOf(MeaningNode { .op = op, .width = 32 }) == 1);
    CHECK(operandCountOf(MeaningNode { .op = MeaningOp::Add, .width = 32 }) == 2);
    CHECK(operandCountOf(MeaningNode { .op = MeaningOp::IfThenElse, .width = 32 }) == 3);
}

TEST_CASE("Meaning.fusedMultiplyAddsTakeThreeOperands")
{
    auto builder = MeaningBuilder<4> {};
    auto const built = builder.finish(meaning::apply(NumericKernel::F32x4FusedMultiplyAdd,
                                                     builder.variable(0, 128),
                                                     builder.variable(1, 128),
                                                     builder.variable(2, 128)));
    auto const splat = [](float value) {
        auto const lane = uint64_t { std::bit_cast<uint32_t>(value) };
        return bits(lane | (lane << 32U), 128, lane | (lane << 32U));
    };
    auto const variables = std::array { splat(2.0F), splat(3.0F), splat(4.0F) };
    CHECK(evaluateWithKernels(built.nodes, built.root, variables) == splat(10.0F));
}

TEST_CASE("Meaning.shiftsPastTheWidestValueAreZero")
{
    auto left = MeaningBuilder<3> {};
    auto right = MeaningBuilder<3> {};
    auto const shl = left.finish(meaning::shl(left.variable(0, 128), left.variable(1, 128)));
    auto const lshr = right.finish(meaning::lshr(right.variable(0, 128), right.variable(1, 128)));
    auto const all = bits(~uint64_t { 0 }, 128, ~uint64_t { 0 });
    CHECK(valueOf(shl, std::array { all, bits(127, 128) }) == bits(0, 128, uint64_t { 1 } << 63U));
    CHECK(valueOf(lshr, std::array { all, bits(127, 128) }) == bits(1, 128));
    for (auto const count: { uint64_t { 128 }, uint64_t { 200 } })
    {
        CHECK(valueOf(shl, std::array { all, bits(count, 128) }) == bits(0, 128));
        CHECK(valueOf(lshr, std::array { all, bits(count, 128) }) == bits(0, 128));
    }
    // An arithmetic shift by 0 fills no bit: its fill is all ones shifted by the whole width.
    auto signedRight = MeaningBuilder<3> {};
    auto const ashr =
        signedRight.finish(meaning::ashr(signedRight.variable(0, 128), signedRight.variable(1, 128)));
    auto const negative = bits(5, 128, uint64_t { 1 } << 63U);
    CHECK(valueOf(ashr, std::array { negative, bits(0, 128) }) == negative);
}
