/* SPDX-License-Identifier: Apache-2.0
 *
 * A debug guest (guests.txt) of optimised code: variables that no Wasm local holds. The program does not need
 * them, so clang keeps an expression that computes each from the argument. Such an expression says less than
 * the program knew: DWARF 4 has no types on its stack, and its operators do not tell signed numbers from
 * unsigned ones. A reader that cannot tell has to say so, and not to guess. The comments are read by tests:
 * guests.txt says what they mean.
 *
 * Each function writes its argument to a volatile sink, and computes the value again from there: so its
 * result is the true value, and its variable stays unused. The sink is as wide as the argument: a widened
 * argument would lie on the operand stack and spare the expression its cast. No function is static, or clang
 * would put the constant argument into it. Unsigned divisions are not here, as clang keeps no expression for
 * them.
 */
#include <stdbool.h>
#include <stdint.h>

/* Leaves the function with the line of the first value that is not what its comment says. */
#define EXPECT(condition)     \
    do                        \
    {                         \
        if (!(condition))     \
            return -__LINE__; \
    } while (0)

uint32_t volatile sink = 0;
uint64_t volatile wideSink = 0;

/* A number of 32 bits scaled into a range. */
#define SCALED(x) ((uint32_t) ((uint64_t) (x) * 100U >> 32))
__attribute__((noinline)) uint32_t scaled(uint32_t argument)
{
    // shows: argument = 2147483648
    // may show: value = 50
    uint32_t const value = SCALED(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: scaled
    return SCALED((uint32_t) sink);
}

/* The same, by a factor of two bytes. */
#define SCALED_MORE(x) ((uint32_t) ((uint64_t) (x) * 1000U >> 32))
__attribute__((noinline)) uint32_t scaledMore(uint32_t argument)
{
    // shows: argument = 268435456
    // may show: value = 62
    uint32_t const value = SCALED_MORE(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: scaled-more
    return SCALED_MORE((uint32_t) sink);
}

/* A shift that brings a carry back. */
#define WIDENED_HALF(x) ((uint32_t) ((uint64_t) (x) * 3U >> 1))
__attribute__((noinline)) uint32_t widenedHalf(uint32_t argument)
{
    // shows: argument = 2147483648
    // may show: value = 3221225472
    uint32_t const value = WIDENED_HALF(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: widened-half
    return WIDENED_HALF((uint32_t) sink);
}

/* A shift that brings bits of the sign down. */
#define SHIFTED_SIGN(x) ((uint32_t) ((uint64_t) (int64_t) (x) >> 3))
__attribute__((noinline)) uint32_t shiftedSign(int32_t argument)
{
    // shows: argument = -8
    // may show: value = 4294967295
    uint32_t const value = SHIFTED_SIGN(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: shifted-sign
    return SHIFTED_SIGN((int32_t) sink);
}

/* Two shifts that lose nothing in 64 bits. */
#define SHIFTED_TWICE(x) ((uint64_t) (x) << 4 >> 2)
__attribute__((noinline)) uint64_t shiftedTwice(uint32_t argument)
{
    // shows: argument = 268435456
    // may show: value = 1073741824
    uint64_t const value = SHIFTED_TWICE(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: shifted-twice
    return SHIFTED_TWICE((uint32_t) sink);
}

/* A division whose dividend looks negative in 32 bits. */
#define LARGE_QUOTIENT(x) ((int64_t) (x) / -3)
__attribute__((noinline)) int64_t largeQuotient(uint32_t argument)
{
    // shows: argument = 2147483648
    // may show: value = -715827882
    int64_t const value = LARGE_QUOTIENT(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: large-quotient
    return LARGE_QUOTIENT((uint32_t) sink);
}

/* The same division of a small number. */
#define SMALL_QUOTIENT(x) ((int64_t) (x) / -3)
__attribute__((noinline)) int64_t smallQuotient(uint32_t argument)
{
    // shows: argument = 6
    // may show: value = -2
    int64_t const value = SMALL_QUOTIENT(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: small-quotient
    return SMALL_QUOTIENT((uint32_t) sink);
}

/* A remainder by a negative number. */
#define ODD_REMAINDER(x) ((int64_t) (x) % -3)
__attribute__((noinline)) int64_t oddRemainder(uint32_t argument)
{
    // shows: argument = 7
    // may show: value = 1
    int64_t const value = ODD_REMAINDER(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: odd-remainder
    return ODD_REMAINDER((uint32_t) sink);
}

/* A bounds check after a cast. */
#define IN_BOUNDS(x) ((uint64_t) (int64_t) (x) < 100U)
__attribute__((noinline)) bool inBounds(int32_t argument)
{
    // shows: argument = -1
    // may show: value = false
    bool const value = IN_BOUNDS(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: in-bounds
    return IN_BOUNDS((int32_t) sink);
}

/* The check the other way round. */
#define BEYOND(x) ((uint64_t) (int64_t) (x) > 5U)
__attribute__((noinline)) bool beyond(int32_t argument)
{
    // shows: argument = -1
    // may show: value = true
    bool const value = BEYOND(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: beyond
    return BEYOND((int32_t) sink);
}

#define SIGNED_QUOTIENT(x) ((x) / -7)
__attribute__((noinline)) int32_t signedQuotient(int32_t argument)
{
    // shows: argument = 100
    // may show: value = -14
    int32_t const value = SIGNED_QUOTIENT(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: signed-quotient
    return SIGNED_QUOTIENT((int32_t) sink);
}

#define SIGNED_REMAINDER(x) ((x) % 10)
__attribute__((noinline)) int32_t signedRemainder(int32_t argument)
{
    // shows: argument = -17
    // may show: value = -7
    int32_t const value = SIGNED_REMAINDER(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: signed-remainder
    return SIGNED_REMAINDER((int32_t) sink);
}

#define SIGNED_LESS(x) ((x) < 5)
__attribute__((noinline)) bool signedLess(int32_t argument)
{
    // shows: argument = -1
    // may show: value = true
    bool const value = SIGNED_LESS(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: signed-less
    return SIGNED_LESS((int32_t) sink);
}

#define UNSIGNED_LESS(x) ((x) < 5U)
__attribute__((noinline)) bool unsignedLess(uint32_t argument)
{
    // shows: argument = 4294967295
    // may show: value = false
    bool const value = UNSIGNED_LESS(argument);
    (void) value;
    sink = (uint32_t) argument; // stop: unsigned-less
    return UNSIGNED_LESS((uint32_t) sink);
}

#define WIDE_SIGNED_QUOTIENT(x) ((x) / -3)
__attribute__((noinline)) int64_t wideSignedQuotient(int64_t argument)
{
    // shows: argument = 600000000000
    // shows: value = -200000000000
    int64_t const value = WIDE_SIGNED_QUOTIENT(argument);
    (void) value;
    wideSink = (uint64_t) argument; // stop: wide-signed-quotient
    return WIDE_SIGNED_QUOTIENT((int64_t) wideSink);
}

#define WIDE_SIGNED_REMAINDER(x) ((x) % 1000)
__attribute__((noinline)) int64_t wideSignedRemainder(int64_t argument)
{
    // shows: argument = 600000000007
    // shows: value = 7
    int64_t const value = WIDE_SIGNED_REMAINDER(argument);
    (void) value;
    wideSink = (uint64_t) argument; // stop: wide-signed-remainder
    return WIDE_SIGNED_REMAINDER((int64_t) wideSink);
}

#define WIDE_SIGNED_LESS(x) ((x) < 50000000000)
__attribute__((noinline)) bool wideSignedLess(int64_t argument)
{
    // shows: argument = 600000000000
    // shows: value = false
    bool const value = WIDE_SIGNED_LESS(argument);
    (void) value;
    wideSink = (uint64_t) argument; // stop: wide-signed-less
    return WIDE_SIGNED_LESS((int64_t) wideSink);
}

#define WIDE_UNSIGNED_LESS(x) ((x) < 50000000000U)
__attribute__((noinline)) bool wideUnsignedLess(uint64_t argument)
{
    // shows: argument = 600000000000
    // shows: value = false
    bool const value = WIDE_UNSIGNED_LESS(argument);
    (void) value;
    wideSink = (uint64_t) argument; // stop: wide-unsigned-less
    return WIDE_UNSIGNED_LESS((uint64_t) wideSink);
}

#define WIDE_SHIFT(x) ((x) >> 5)
__attribute__((noinline)) int64_t wideShift(int64_t argument)
{
    // shows: argument = -600000000000
    // shows: value = -18750000000
    int64_t const value = WIDE_SHIFT(argument);
    (void) value;
    wideSink = (uint64_t) argument; // stop: wide-shift
    return WIDE_SHIFT((int64_t) wideSink);
}

#define WIDE_PRODUCT(x) ((x) * 3U + 1U)
__attribute__((noinline)) uint64_t wideProduct(uint64_t argument)
{
    // shows: argument = 600000000000
    // shows: value = 1800000000001
    uint64_t const value = WIDE_PRODUCT(argument);
    (void) value;
    wideSink = (uint64_t) argument; // stop: wide-product
    return WIDE_PRODUCT((uint64_t) wideSink);
}

/// returns: 20
__attribute__((export_name("run"))) int run(void)
{
    EXPECT(scaled(0x80000000U) == 50);
    EXPECT(scaledMore(0x10000000U) == 62);
    EXPECT(widenedHalf(0x80000000U) == 3221225472U);
    EXPECT(shiftedSign(-8) == 4294967295U);
    EXPECT(shiftedTwice(0x10000000U) == 1073741824U);
    EXPECT(largeQuotient(0x80000000U) == -715827882);
    EXPECT(smallQuotient(6U) == -2);
    EXPECT(oddRemainder(7U) == 1);
    EXPECT(!inBounds(-1));
    EXPECT(beyond(-1));
    EXPECT(signedQuotient(100) == -14);
    EXPECT(signedRemainder(-17) == -7);
    EXPECT(signedLess(-1));
    EXPECT(!unsignedLess(4294967295U));
    EXPECT(wideSignedQuotient(600000000000) == -200000000000);
    EXPECT(wideSignedRemainder(600000000007) == 7);
    EXPECT(!wideSignedLess(600000000000));
    EXPECT(!wideUnsignedLess(600000000000U));
    EXPECT(wideShift(-600000000000) == -18750000000);
    EXPECT(wideProduct(600000000000U) == 1800000000001U);
    sink = 20; // stop: run
    return (int) sink;
}
