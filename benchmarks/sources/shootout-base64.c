/* SPDX-License-Identifier: BSD-3-Clause AND ISC
 *
 * shootout-base64, from Sightglass (https://github.com/bytecodealliance/sightglass at f0d2040f,
 * benchmarks/shootout/src/base64.c), which distributes it under The Computer Language Benchmarks
 * Game's 3-clause BSD licence (Copyright (c) 2004-2008 Brent Fulgham, 2005-2020 Isaac Gouy).
 * It reproduces libsodium's sodium_bin2base64() and sodium_base642bin() (sodium/codecs.c),
 * Copyright (c) 2013-2026 Frank Denis, under the ISC licence.
 * PROVENANCE.md has its licence chain and NOTICE the licences' texts.
 *
 * Adapted for Isoline (benchmarks/shim/benchmark.h): freestanding, without output, and with main()
 * turned into run(iterations), which repeats the measured loop and returns a checksum of its result.
 */
#include "benchmark.h"

#define base64_ENCODED_LEN(BIN_LEN, VARIANT)                                                       \
    (((BIN_LEN) / 3U) * 4U                                                                         \
     + ((((BIN_LEN) - ((BIN_LEN) / 3U) * 3U) | (((BIN_LEN) - ((BIN_LEN) / 3U) * 3U) >> 1)) & 1U)   \
           * (4U - (~((((VARIANT) & 2U) >> 1) - 1U) & (3U - ((BIN_LEN) - ((BIN_LEN) / 3U) * 3U)))) \
     + 1U)

#define EQ(x, y) ((((0U - ((unsigned int) (x) ^ (unsigned int) (y))) >> 8) & 0xFF) ^ 0xFF)
#define GT(x, y) ((((unsigned int) (y) - (unsigned int) (x)) >> 8) & 0xFF)
#define GE(x, y) (GT(y, x) ^ 0xFF)
#define LT(x, y) GT(y, x)
#define LE(x, y) GE(y, x)

static int b64_byte_to_char(unsigned int x)
{
    return (LT(x, 26) & (x + 'A')) | (GE(x, 26) & LT(x, 52) & (x + ('a' - 26)))
           | (GE(x, 52) & LT(x, 62) & (x + ('0' - 52))) | (EQ(x, 62) & '+') | (EQ(x, 63) & '/');
}

static unsigned int b64_char_to_byte(int c)
{
    unsigned int const x =
        (GE(c, 'A') & LE(c, 'Z') & (c - 'A')) | (GE(c, 'a') & LE(c, 'z') & (c - ('a' - 26)))
        | (GE(c, '0') & LE(c, '9') & (c - ('0' - 52))) | (EQ(c, '+') & 62) | (EQ(c, '/') & 63);

    return x | (EQ(x, 0) & (EQ(c, 'A') ^ 0xFF));
}

static int b64_byte_to_urlsafe_char(unsigned int x)
{
    return (LT(x, 26) & (x + 'A')) | (GE(x, 26) & LT(x, 52) & (x + ('a' - 26)))
           | (GE(x, 52) & LT(x, 62) & (x + ('0' - 52))) | (EQ(x, 62) & '-') | (EQ(x, 63) & '_');
}

static unsigned int b64_urlsafe_char_to_byte(int c)
{
    unsigned const x = (GE(c, 'A') & LE(c, 'Z') & (c - 'A')) | (GE(c, 'a') & LE(c, 'z') & (c - ('a' - 26)))
                       | (GE(c, '0') & LE(c, '9') & (c - ('0' - 52))) | (EQ(c, '-') & 62) | (EQ(c, '_') & 63);

    return x | (EQ(x, 0) & (EQ(c, 'A') ^ 0xFF));
}

#define VARIANT_NO_PADDING_MASK 0x2U
#define VARIANT_URLSAFE_MASK    0x4U

static void base64_check_variant(int const variant)
{
    if ((((unsigned int) variant) & ~0x6U) != 0x1U)
    {
        for (;;)
            ;
    }
}

static size_t base64_encoded_len(size_t const bin_len, int const variant)
{
    base64_check_variant(variant);

    return base64_ENCODED_LEN(bin_len, variant);
}

static char* bin2base64(char* const b64,
                        size_t const b64_maxlen,
                        unsigned char const* const bin,
                        size_t const bin_len,
                        int const variant)
{
    size_t acc_len = (size_t) 0;
    size_t b64_len;
    size_t b64_pos = (size_t) 0;
    size_t bin_pos = (size_t) 0;
    size_t nibbles;
    size_t remainder;
    unsigned int acc = 0U;

    base64_check_variant(variant);
    nibbles = bin_len / 3;
    remainder = bin_len - 3 * nibbles;
    b64_len = nibbles * 4;
    if (remainder != 0)
    {
        if ((((unsigned int) variant) & VARIANT_NO_PADDING_MASK) == 0U)
        {
            b64_len += 4;
        }
        else
        {
            b64_len += 2 + (remainder >> 1);
        }
    }
    if (b64_maxlen <= b64_len)
    {
        for (;;)
            ;
    }
    if ((((unsigned int) variant) & VARIANT_URLSAFE_MASK) != 0U)
    {
        while (bin_pos < bin_len)
        {
            acc = (acc << 8) + bin[bin_pos++];
            acc_len += 8;
            while (acc_len >= 6)
            {
                acc_len -= 6;
                b64[b64_pos++] = (char) b64_byte_to_urlsafe_char((acc >> acc_len) & 0x3F);
            }
        }
        if (acc_len > 0)
        {
            b64[b64_pos++] = (char) b64_byte_to_urlsafe_char((acc << (6 - acc_len)) & 0x3F);
        }
    }
    else
    {
        while (bin_pos < bin_len)
        {
            acc = (acc << 8) + bin[bin_pos++];
            acc_len += 8;
            while (acc_len >= 6)
            {
                acc_len -= 6;
                b64[b64_pos++] = (char) b64_byte_to_char((acc >> acc_len) & 0x3F);
            }
        }
        if (acc_len > 0)
        {
            b64[b64_pos++] = (char) b64_byte_to_char((acc << (6 - acc_len)) & 0x3F);
        }
    }
    benchmark_require(b64_pos <= b64_len);
    while (b64_pos < b64_len)
    {
        b64[b64_pos++] = '=';
    }
    do
    {
        b64[b64_pos++] = 0U;
    } while (b64_pos < b64_maxlen);

    return b64;
}

static int _base642bin_skip_padding(char const* const b64,
                                    size_t const b64_len,
                                    size_t* const b64_pos_p,
                                    char const* const ignore,
                                    size_t padding_len)
{
    int c;

    while (padding_len > 0)
    {
        if (*b64_pos_p >= b64_len)
        {
            errno = ERANGE;
            return -1;
        }
        c = b64[*b64_pos_p];
        if (c == '=')
        {
            padding_len--;
        }
        else if (ignore == NULL || strchr(ignore, c) == NULL)
        {
            errno = EINVAL;
            return -1;
        }
        (*b64_pos_p)++;
    }
    return 0;
}

static int base642bin(unsigned char* const bin,
                      size_t const bin_maxlen,
                      char const* const b64,
                      size_t const b64_len,
                      char const* const ignore,
                      size_t* const bin_len,
                      char const** const b64_end,
                      int const variant)
{
    size_t acc_len = (size_t) 0;
    size_t b64_pos = (size_t) 0;
    size_t bin_pos = (size_t) 0;
    int is_urlsafe;
    int ret = 0;
    unsigned int acc = 0U;
    unsigned int d;
    char c;

    base64_check_variant(variant);
    is_urlsafe = ((unsigned int) variant) & VARIANT_URLSAFE_MASK;
    while (b64_pos < b64_len)
    {
        c = b64[b64_pos];
        if (is_urlsafe)
        {
            d = b64_urlsafe_char_to_byte(c);
        }
        else
        {
            d = b64_char_to_byte(c);
        }
        if (d == 0xFF)
        {
            if (ignore != NULL && strchr(ignore, c) != NULL)
            {
                b64_pos++;
                continue;
            }
            break;
        }
        acc = (acc << 6) + d;
        acc_len += 6;
        if (acc_len >= 8)
        {
            acc_len -= 8;
            if (bin_pos >= bin_maxlen)
            {
                errno = ERANGE;
                ret = -1;
                break;
            }
            bin[bin_pos++] = (acc >> acc_len) & 0xFF;
        }
        b64_pos++;
    }
    if (acc_len > 4U || (acc & ((1U << acc_len) - 1U)) != 0U)
    {
        ret = -1;
    }
    else if (ret == 0 && (((unsigned int) variant) & VARIANT_NO_PADDING_MASK) == 0U)
    {
        ret = _base642bin_skip_padding(b64, b64_len, &b64_pos, ignore, acc_len / 2);
    }
    if (ret != 0)
    {
        bin_pos = (size_t) 0U;
    }
    else if (ignore != NULL)
    {
        while (b64_pos < b64_len && strchr(ignore, b64[b64_pos]) != NULL)
        {
            b64_pos++;
        }
    }
    if (b64_end != NULL)
    {
        *b64_end = &b64[b64_pos];
    }
    else if (b64_pos != b64_len)
    {
        errno = EINVAL;
        ret = -1;
    }
    if (bin_len != NULL)
    {
        *bin_len = bin_pos;
    }
    return ret;
}

BENCHMARK_EXPORT int64_t run(int32_t iterations)
{
    benchmark_reset_arena();
    size_t len = 1000;
    size_t b64_len = base64_encoded_len(len, 1);
    unsigned char* bin = calloc(len, 1);
    char* b64 = malloc(b64_len);
    BLACK_BOX(len);
    uint64_t checksum = BENCHMARK_CHECKSUM_SEED;
    for (int32_t i = 0; i < iterations; i++)
    {
        bin[(size_t) i % len] ^= (unsigned char) i;
        BLACK_BOX(bin);
        bin2base64(b64, b64_len, bin, len, 1);
        base642bin(bin, len, b64, b64_len, NULL, NULL, NULL, 1);
        checksum = benchmark_mix(checksum, (unsigned char) b64[(size_t) i % (b64_len - 1)]);
    }
    return (int64_t) benchmark_mix_bytes(checksum, bin, len);
}
