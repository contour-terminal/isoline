// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/testing/VectorModifiedImmediates.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::compiler::arm64::ArithmeticImmediate;
using isoline::compiler::arm64::ConstantSynthesisTable;
using isoline::compiler::arm64::decodeFloatImmediate;
using isoline::compiler::arm64::decodeLogicalImmediate;
using isoline::compiler::arm64::encodeArithmeticImmediate;
using isoline::compiler::arm64::encodeFloatImmediate;
using isoline::compiler::arm64::encodeLogicalImmediate;
using isoline::compiler::arm64::ImmediateShift;
using isoline::compiler::arm64::ImmediateSign;
using isoline::compiler::arm64::LogicalImmediate;
using isoline::compiler::arm64::LogicalImmediateCount32;
using isoline::compiler::arm64::LogicalImmediateCount64;
using isoline::compiler::arm64::LogicalImmediateRow;
using isoline::compiler::arm64::logicalImmediates;
using isoline::compiler::arm64::maskOf;
using isoline::compiler::arm64::OperandWidth;
using isoline::compiler::arm64::SynthesisOperation;
using isoline::compiler::arm64::synthesisRowFor;
using isoline::compiler::arm64::SynthesisRule;
using isoline::compiler::arm64::SynthesisStep;
using isoline::compiler::arm64::synthesizeConstant;

namespace
{

constexpr auto BothWidths = std::to_array({ OperandWidth::X64, OperandWidth::W32 });

/// The forms a first instruction may take for a register of @p width: its own, and for X64 the W form, which
/// zero-extends.
std::vector<OperandWidth> formsFor(OperandWidth width)
{
    if (width == OperandWidth::X64)
        return { OperandWidth::X64, OperandWidth::W32 };
    return { OperandWidth::W32 };
}

/// Every N:immr:imms field combination of @p width (N only 0 for W32), whether reserved or not.
std::vector<LogicalImmediate> everyEncoding(OperandWidth width)
{
    auto encodings = std::vector<LogicalImmediate> {};
    auto const nValues = width == OperandWidth::X64 ? 2 : 1;
    for (auto const n: std::views::iota(0, nValues))
        for (auto const immr: std::views::iota(0, 64))
            for (auto const imms: std::views::iota(0, 64))
                encodings.push_back({ .n = static_cast<uint8_t>(n),
                                      .immr = static_cast<uint8_t>(immr),
                                      .imms = static_cast<uint8_t>(imms) });
    return encodings;
}

/// The table LogicalImmediates.def must be, derived here at run time: every valid encoding's value, the
/// smallest immr kept per value, sorted by value.
std::vector<LogicalImmediateRow> deriveTable(OperandWidth width)
{
    auto rows = std::vector<LogicalImmediateRow> {};
    for (auto const encoding: everyEncoding(width))
        if (auto const value = decodeLogicalImmediate(encoding, width))
            rows.push_back({ .value = *value, .encoding = encoding });
    std::ranges::sort(
        rows, {}, [](LogicalImmediateRow const& row) { return std::tuple { row.value, row.encoding.immr }; });
    auto const duplicates = std::ranges::unique(rows, {}, &LogicalImmediateRow::value);
    rows.erase(duplicates.begin(), duplicates.end());
    return rows;
}

/// The value @p steps leave in a register of @p width, as the instructions define it.
uint64_t simulate(std::span<SynthesisStep const> steps, OperandWidth width)
{
    auto result = uint64_t { 0 };
    for (auto const& step: steps)
    {
        // A movk keeps the register's other bits, so it must be of the register's own width; a first
        // instruction may be the W form, which zero-extends.
        if (step.operation == SynthesisOperation::Movk)
            CHECK(step.width == width);
        CHECK((step.width == width || width == OperandWidth::X64));
        auto const formMask = maskOf(step.width);
        auto const placed = uint64_t { step.halfword } << step.shift;
        switch (step.operation)
        {
            case SynthesisOperation::Movz: result = placed & formMask; break;
            case SynthesisOperation::Movn: result = ~placed & formMask; break;
            case SynthesisOperation::Movk:
                result = ((result & ~(uint64_t { 0xFFFF } << step.shift)) | placed) & formMask;
                break;
            case SynthesisOperation::OrrImmediate:
                REQUIRE(step.logical.has_value());
                REQUIRE(decodeLogicalImmediate(*step.logical, step.width).has_value());
                result = *decodeLogicalImmediate(*step.logical, step.width);
                break;
        }
    }
    return result;
}

/// How many of @p width's halfwords of @p a and @p b differ.
uint32_t differingHalfwords(uint64_t a, uint64_t b, OperandWidth width)
{
    auto count = uint32_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, isoline::compiler::arm64::halfwordsOf(width)))
        if (((a ^ b) >> (16 * index) & 0xFFFF) != 0)
            ++count;
    return count;
}

/// The fewest instructions of the vocabulary (movz, movn or orr, then movks) that write @p value, by brute
/// force over the whole logical-immediate table.
/// The logical immediate LogicalThenMovk must start from: the fewest halfwords wrong, the smallest value
/// among equals, by brute force over the whole table.
std::pair<LogicalImmediate, OperandWidth> nearestLogicalImmediate(uint64_t value, OperandWidth width)
{
    auto best = std::optional<std::tuple<uint32_t, uint64_t, std::size_t, LogicalImmediate, OperandWidth>> {};
    auto const forms = formsFor(width);
    for (auto const position: std::views::iota(std::size_t { 0 }, forms.size()))
        for (auto const& row: logicalImmediates(forms[position]))
        {
            auto const form = forms[position];
            auto const candidate = std::tuple {
                differingHalfwords(row.value, value, width), row.value, position, row.encoding, form
            };
            if (!best
                || std::tie(std::get<0>(candidate), std::get<1>(candidate), std::get<2>(candidate))
                       < std::tie(std::get<0>(*best), std::get<1>(*best), std::get<2>(*best)))
                best = candidate;
        }
    REQUIRE(best.has_value());
    return { std::get<3>(*best), std::get<4>(*best) };
}

uint32_t optimalSteps(uint64_t value, OperandWidth width)
{
    // Every first instruction worth trying: a movz or movn of each form writing one of the value's
    // halfwords, and every logical immediate of each form; then a movk per halfword it leaves wrong.
    auto best = std::numeric_limits<uint32_t>::max();
    auto const consider = [&](uint64_t first) {
        best = std::min(best, 1 + differingHalfwords(first, value, width));
    };
    for (auto const form: formsFor(width))
    {
        for (auto const index: std::views::iota(uint32_t { 0 }, isoline::compiler::arm64::halfwordsOf(form)))
        {
            auto const placed = ((value >> (16 * index)) & 0xFFFF) << (16 * index);
            consider(placed);
            consider(~(~placed & (uint64_t { 0xFFFF } << (16 * index))) & maskOf(form));
        }
        for (auto const& row: logicalImmediates(form))
            consider(row.value);
    }
    return best;
}

std::vector<SynthesisStep> synthesize(uint64_t value, OperandWidth width)
{
    std::pmr::monotonic_buffer_resource memory;
    auto const steps = synthesizeConstant(value, width, memory);
    return { steps.begin(), steps.end() };
}

/// Seeded values for both widths: uniform words, words of 0x0000/0xFFFF/random halfwords, and logical
/// immediates with one or two halfwords replaced, so that every rule is reached.
std::vector<uint64_t> sampleValues(std::size_t count, OperandWidth width)
{
    // splitmix64: the same words on every host and run.
    auto state = uint64_t { 20'261'128 };
    auto const generator = [&state] {
        state += 0x9E37'79B9'7F4A'7C15ULL;
        auto mix = state;
        mix = (mix ^ (mix >> 30U)) * 0xBF58'476D'1CE4'E5B9ULL;
        mix = (mix ^ (mix >> 27U)) * 0x94D0'49BB'1331'11EBULL;
        return mix ^ (mix >> 31U);
    };
    auto const& table = logicalImmediates(width);
    auto values = std::vector<uint64_t> {};
    values.reserve(count);
    auto const halfwords = isoline::compiler::arm64::halfwordsOf(width);
    auto const halfwordAt = [](uint64_t value, uint32_t index) {
        return (value >> (16 * index)) & 0xFFFF;
    };
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        auto value = generator();
        switch (index % 3)
        {
            case 0: break;
            case 1: {
                auto structured = uint64_t { 0 };
                for (auto const halfword: std::views::iota(uint32_t { 0 }, halfwords))
                {
                    auto const fillers = std::to_array<uint64_t>({ 0, 0xFFFF, halfwordAt(generator(), 0) });
                    structured |= fillers[generator() % fillers.size()] << (16 * halfword);
                }
                value = structured;
                break;
            }
            default: {
                value = table[generator() % table.size()].value;
                auto const replaced = 1 + (generator() % 2);
                for ([[maybe_unused]] auto const time: std::views::iota(uint64_t { 0 }, replaced))
                {
                    auto const halfword = static_cast<uint32_t>(generator() % halfwords);
                    value = (value & ~(uint64_t { 0xFFFF } << (16 * halfword)))
                            | (halfwordAt(generator(), 0) << (16 * halfword));
                }
                break;
            }
        }
        values.push_back(value & maskOf(width));
    }
    // Every 2^k ± 1 the width holds.
    for (auto const bit: std::views::iota(0U, isoline::compiler::arm64::bitsOf(width)))
    {
        auto const power = uint64_t { 1 } << bit;
        values.push_back((power + 1) & maskOf(width));
        values.push_back((power - 1) & maskOf(width));
    }
    return values;
}

constexpr auto movz(uint16_t halfword, uint8_t shift, OperandWidth width = OperandWidth::X64)
{
    return SynthesisStep { .operation = SynthesisOperation::Movz,
                           .width = width,
                           .halfword = halfword,
                           .shift = shift,
                           .logical = {} };
}

constexpr auto movn(uint16_t halfword, uint8_t shift, OperandWidth width = OperandWidth::X64)
{
    return SynthesisStep { .operation = SynthesisOperation::Movn,
                           .width = width,
                           .halfword = halfword,
                           .shift = shift,
                           .logical = {} };
}

constexpr auto movk(uint16_t halfword, uint8_t shift, OperandWidth width = OperandWidth::X64)
{
    return SynthesisStep { .operation = SynthesisOperation::Movk,
                           .width = width,
                           .halfword = halfword,
                           .shift = shift,
                           .logical = {} };
}

} // namespace

TEST_CASE("Immediates.tableMatchesDecodeBitMasks")
{
    // Re-derived from every N:immr:imms: 7'680 valid 64-bit encodings and 3'648 valid 32-bit ones, of 5'334
    // and 1'302 distinct values, which LogicalImmediates.def holds at their smallest immr, sorted.
    for (auto const width: BothWidths)
    {
        CAPTURE(width);
        auto const valid = std::ranges::count_if(everyEncoding(width), [width](auto encoding) {
            return decodeLogicalImmediate(encoding, width).has_value();
        });
        CHECK(valid == (width == OperandWidth::X64 ? 7'680 : 3'648));
        auto const derived = deriveTable(width);
        auto const checkedIn = logicalImmediates(width);
        CHECK(derived.size()
              == (width == OperandWidth::X64 ? LogicalImmediateCount64 : LogicalImmediateCount32));
        CHECK(checkedIn.size() == derived.size());
        CHECK(std::ranges::equal(derived, checkedIn));
    }
    CHECK(LogicalImmediateCount64 == 5'334);
    CHECK(LogicalImmediateCount32 == 1'302);
}

TEST_CASE("Arm64Immediates.modifiedImmediatesRoundTrip")
{
    // D11: VectorModifiedImmediates.def is re-derived here from decodeVectorModifiedImmediate()
    // (AdvSIMDExpandImm) alone, as its generator derives it (each value at the first form writing it), and
    // must equal it row for row. Every row decodes to its value and encodes back to its own fields; every
    // form writes some value first.
    namespace arm64 = isoline::compiler::arm64;
    auto const derived = arm64::testing::deriveVectorModifiedImmediates();
    auto const checkedIn = arm64::vectorModifiedImmediates();
    CHECK(derived.size() == arm64::VectorModifiedImmediateCount);
    CHECK(checkedIn.size() == derived.size());
    CHECK(std::ranges::equal(derived, checkedIn));
    CHECK(arm64::VectorModifiedImmediateCount == 5'078);
    CHECK(std::ranges::adjacent_find(
              checkedIn, std::ranges::greater_equal {}, &arm64::VectorModifiedImmediateRow::value)
          == checkedIn.end());
    auto forms = std::set<arm64::VectorImmediateForm> {};
    for (auto const& row: checkedIn)
    {
        CAPTURE(row.value);
        CHECK(arm64::decodeVectorModifiedImmediate(row.encoding) == row.value);
        CHECK(arm64::encodeVectorModifiedImmediate(row.value) == row.encoding);
        auto const form = arm64::vectorImmediateFormOf(row.encoding);
        REQUIRE(form.has_value());
        forms.insert(form->form);
    }
    CHECK(forms.size() == arm64::VectorImmediateFormTable.size());
    // D11's two: zero is movi .4s, #0; all ones is mvni .4s, #0. The ARM ARM's expansions of each form.
    CHECK(arm64::encodeVectorModifiedImmediate(0)
          == arm64::VectorModifiedImmediate { .op = 0, .cmode = 0b0000, .imm8 = 0 });
    CHECK(arm64::encodeVectorModifiedImmediate(~uint64_t { 0 })
          == arm64::VectorModifiedImmediate { .op = 1, .cmode = 0b0000, .imm8 = 0 });
    using Known = std::tuple<uint8_t, uint8_t, uint8_t, uint64_t>;
    for (auto const& [op, cmode, imm8, value]: std::to_array<Known>({
             { 0, 0b0010, 0x12, 0x0000'1200'0000'1200 },        // movi .4s, #0x12, lsl #8
             { 0, 0b0110, 0xAB, 0xAB00'0000'AB00'0000 },        // movi .4s, #0xab, lsl #24
             { 0, 0b1010, 0xFF, 0xFF00'FF00'FF00'FF00 },        // movi .8h, #0xff, lsl #8
             { 1, 0b1000, 0x01, 0xFFFE'FFFE'FFFE'FFFE },        // mvni .8h, #1
             { 0, 0b1100, 0x12, 0x0000'12FF'0000'12FF },        // movi .4s, #0x12, msl #8
             { 0, 0b1101, 0x12, 0x0012'FFFF'0012'FFFF },        // movi .4s, #0x12, msl #16
             { 1, 0b1101, 0x12, 0xFFED'0000'FFED'0000 },        // mvni .4s, #0x12, msl #16
             { 0, 0b1110, 0x5A, 0x5A5A'5A5A'5A5A'5A5A },        // movi .16b, #0x5a
             { 1, 0b1110, 0b1000'0001, 0xFF00'0000'0000'00FF }, // movi .2d, byte mask
             { 0, 0b1111, 0x70, 0x3F80'0000'3F80'0000 },        // fmov .4s, #1.0
             { 1, 0b1111, 0x84, 0xC004'0000'0000'0000 },        // fmov .2d, #-2.5
         }))
    {
        CAPTURE(op, cmode, imm8);
        CHECK(arm64::decodeVectorModifiedImmediate({ .op = op, .cmode = cmode, .imm8 = imm8 }) == value);
    }
    // orr and bic (an odd cmode below 0b1100) write no constant, nor do fields past their widths; a value no
    // form writes is the constant pool's.
    CHECK_FALSE(arm64::decodeVectorModifiedImmediate({ .op = 0, .cmode = 0b0001, .imm8 = 1 }).has_value());
    CHECK_FALSE(arm64::decodeVectorModifiedImmediate({ .op = 1, .cmode = 0b1011, .imm8 = 1 }).has_value());
    CHECK_FALSE(arm64::decodeVectorModifiedImmediate({ .op = 2, .cmode = 0b0000, .imm8 = 0 }).has_value());
    CHECK_FALSE(arm64::decodeVectorModifiedImmediate({ .op = 0, .cmode = 16, .imm8 = 0 }).has_value());
    CHECK_FALSE(arm64::encodeVectorModifiedImmediate(0x0102'0304'0506'0708).has_value());
    CHECK_FALSE(arm64::encodeVectorModifiedImmediate(0x0000'0001'0000'0002).has_value());
}

TEST_CASE("Immediates.decodeBitMasksOnKnownEncodings")
{
    // The ARM ARM's examples, and the reserved encodings: N=1 for W32, an element of all ones, fields wider
    // than the instruction's.
    CHECK(decodeLogicalImmediate({ .n = 0, .immr = 0, .imms = 0b111100 }, OperandWidth::X64)
          == 0x5555'5555'5555'5555);
    CHECK(decodeLogicalImmediate({ .n = 1, .immr = 0, .imms = 0 }, OperandWidth::X64) == 1);
    CHECK(decodeLogicalImmediate({ .n = 1, .immr = 1, .imms = 0 }, OperandWidth::X64)
          == uint64_t { 1 } << 63);
    CHECK(decodeLogicalImmediate({ .n = 1, .immr = 0, .imms = 62 }, OperandWidth::X64)
          == ~uint64_t { 0 } >> 1);
    CHECK(decodeLogicalImmediate({ .n = 0, .immr = 0, .imms = 7 }, OperandWidth::W32) == 0xFF);
    CHECK(decodeLogicalImmediate({ .n = 0, .immr = 0, .imms = 0b100111 }, OperandWidth::W32) == 0x00FF'00FF);
    CHECK_FALSE(decodeLogicalImmediate({ .n = 1, .immr = 0, .imms = 0 }, OperandWidth::W32).has_value());
    CHECK_FALSE(decodeLogicalImmediate({ .n = 1, .immr = 0, .imms = 63 }, OperandWidth::X64).has_value());
    CHECK_FALSE(
        decodeLogicalImmediate({ .n = 0, .immr = 0, .imms = 0b111110 }, OperandWidth::X64).has_value());
    CHECK_FALSE(
        decodeLogicalImmediate({ .n = 0, .immr = 0, .imms = 0b111111 }, OperandWidth::X64).has_value());
    CHECK_FALSE(decodeLogicalImmediate({ .n = 2, .immr = 0, .imms = 0 }, OperandWidth::X64).has_value());
    CHECK_FALSE(decodeLogicalImmediate({ .n = 1, .immr = 64, .imms = 0 }, OperandWidth::X64).has_value());
    CHECK_FALSE(decodeLogicalImmediate({ .n = 1, .immr = 0, .imms = 64 }, OperandWidth::X64).has_value());
}

TEST_CASE("Immediates.everyLogicalImmediateRoundTrips")
{
    for (auto const width: BothWidths)
    {
        CAPTURE(width);
        for (auto const& row: logicalImmediates(width))
        {
            auto const encoding = encodeLogicalImmediate(row.value, width);
            REQUIRE(encoding.has_value());
            CHECK(*encoding == row.encoding);
            CHECK(decodeLogicalImmediate(*encoding, width) == row.value);
        }
    }
    // A value past the operand width encodes no W32 immediate, though X64's encodes it.
    CHECK_FALSE(encodeLogicalImmediate(uint64_t { 0xFF } << 32, OperandWidth::W32).has_value());
    CHECK(encodeLogicalImmediate(uint64_t { 0xFF } << 32, OperandWidth::X64).has_value());
}

TEST_CASE("Immediates.encodingIsCanonical")
{
    // 0x5555'5555'5555'5555 has 32 encodings (immr 0, 2, …, 62 rotate by whole elements): the smallest
    // immr, 0, is the one chosen. And for every valid encoding, the chosen one has no larger immr.
    auto const alternating = std::ranges::count_if(everyEncoding(OperandWidth::X64), [](auto encoding) {
        return decodeLogicalImmediate(encoding, OperandWidth::X64) == 0x5555'5555'5555'5555;
    });
    CHECK(alternating == 32);
    auto const chosen = encodeLogicalImmediate(0x5555'5555'5555'5555, OperandWidth::X64);
    REQUIRE(chosen.has_value());
    CHECK(*chosen == LogicalImmediate { .n = 0, .immr = 0, .imms = 0b111100 });
    for (auto const width: BothWidths)
        for (auto const encoding: everyEncoding(width))
            if (auto const value = decodeLogicalImmediate(encoding, width))
            {
                auto const canonical = encodeLogicalImmediate(*value, width);
                REQUIRE(canonical.has_value());
                CHECK(canonical->immr <= encoding.immr);
                CHECK(canonical->n == encoding.n);
                CHECK(canonical->imms == encoding.imms);
            }
}

TEST_CASE("Immediates.knownLogicalImmediates")
{
    CHECK(encodeLogicalImmediate(0x5555'5555'5555'5555, OperandWidth::X64).has_value());
    CHECK_FALSE(encodeLogicalImmediate(0, OperandWidth::X64).has_value());
    CHECK_FALSE(encodeLogicalImmediate(~uint64_t { 0 }, OperandWidth::X64).has_value());
    CHECK_FALSE(encodeLogicalImmediate(0x1234, OperandWidth::X64).has_value());
    CHECK_FALSE(encodeLogicalImmediate(0xFFFF'FFFF, OperandWidth::W32).has_value());
    CHECK_FALSE(encodeLogicalImmediate(uint64_t { 1 } << 32, OperandWidth::W32).has_value());
}

TEST_CASE("Immediates.synthesisIsMinimalOnAnchors")
{
    auto const steps = [](uint64_t value) {
        return synthesize(value, OperandWidth::X64);
    };
    auto const zero = steps(0);
    CHECK(zero == std::vector { movz(0, 0) });
    CHECK(steps(0xFFFF'FFFF'FFFF'FFFE) == std::vector { movn(1, 0) });
    CHECK(steps(0x1234'0000'0000'5678) == std::vector { movz(0x5678, 0), movk(0x1234, 48) });
    auto const orr = steps(0x00FF'00FF'00FF'00FF);
    REQUIRE(orr.size() == 1);
    CHECK(orr[0].operation == SynthesisOperation::OrrImmediate);
    CHECK(orr[0].logical == encodeLogicalImmediate(0x00FF'00FF'00FF'00FF, OperandWidth::X64));
    CHECK(steps(0x1234'5678'9ABC'DEF0).size() == 4);
    // A logical immediate one halfword off: orr, then one movk.
    auto const patched = steps(0x00FF'00FF'00FF'1234);
    REQUIRE(patched.size() == 2);
    CHECK(patched[0].operation == SynthesisOperation::OrrImmediate);
    CHECK(patched[1] == movk(0x1234, 0));
    // W32: two halfwords at most, and movn within 32 bits.
    CHECK(synthesize(0xFFFF'FFFE, OperandWidth::W32).size() == 1);
    CHECK(synthesize(0x1234'5678, OperandWidth::W32)
          == std::vector { movz(0x5678, 0, OperandWidth::W32), movk(0x1234, 16, OperandWidth::W32) });
}

TEST_CASE("Immediates.tiesGoToTheEarlierRow")
{
    // Three steps by both the movz and the movn row: the movz row, the earlier, wins.
    CHECK(synthesize(0x0000'FFFF'1234'5678, OperandWidth::X64)
          == std::vector { movz(0x5678, 0), movk(0x1234, 16), movk(0xFFFF, 32) });
    // Two logical immediates one halfword off, 0x1'8000 (wrong in the top halfword) and
    // 0xFF00'0000'0001'FFFF (in the bottom one): the smaller value.
    auto const nearest = synthesize(0xFF00'0000'0001'8000, OperandWidth::X64);
    REQUIRE(nearest.size() == 2);
    CHECK(nearest[0].logical == encodeLogicalImmediate(0x1'8000, OperandWidth::X64));
    CHECK(nearest[1] == movk(0xFF00, 48));
    // A single movn that is a logical immediate too: the movn row.
    CHECK(synthesisRowFor(0xFFFF'FFFF'FFFF'FFFE, OperandWidth::X64).rule == SynthesisRule::SingleMovn);
}

TEST_CASE("Immediates.wordFormsZeroExtend")
{
    // A 64-bit constant whose upper word is zero starts in the W form where that is shorter: `movn w0`
    // (0x0807'FFFF, which llc materializes in one instruction too), `orr w0, wzr` (0x00FF'00FF, no X
    // logical immediate), and `movn w0` before a movk of the upper word.
    CHECK(synthesize(0x0807'FFFF, OperandWidth::X64) == std::vector { movn(0xF7F8, 16, OperandWidth::W32) });
    auto const orr = synthesize(0x00FF'00FF, OperandWidth::X64);
    REQUIRE(orr.size() == 1);
    CHECK(orr[0].width == OperandWidth::W32);
    CHECK(orr[0].logical == encodeLogicalImmediate(0x00FF'00FF, OperandWidth::W32));
    CHECK(synthesize(0x1234'0000'FFF7'FFFF, OperandWidth::X64)
          == std::vector { movn(0x0008, 16, OperandWidth::W32), movk(0x1234, 48) });
    // Where both forms are as short, the X form.
    CHECK(synthesize(0xFF, OperandWidth::X64) == std::vector { movz(0xFF, 0) });
    CHECK(synthesize(0xFFFF'FFFF'FFFF'0000, OperandWidth::X64) == std::vector { movn(0xFFFF, 0) });
}

TEST_CASE("Immediates.synthesisReproducesTheValue")
{
    // 100'000 seeded values plus every 2^k ± 1: the steps write the value, in at most four (two for W32)
    // instructions, as many as the chosen row's cost; and on a slice, as few as the vocabulary allows.
    for (auto const width: BothWidths)
    {
        CAPTURE(width);
        auto const values = sampleValues(width == OperandWidth::X64 ? 100'000 : 20'000, width);
        auto checkedOptimal = std::size_t { 0 };
        auto nearestChecked = std::size_t { 0 };
        for (auto const value: values)
        {
            auto const steps = synthesize(value, width);
            auto const& row = synthesisRowFor(value, width);
            if (simulate(steps, width) != value || steps.size() != row.cost(value, width)
                || steps.size() > isoline::compiler::arm64::halfwordsOf(width) || steps.empty())
            {
                CAPTURE(value, steps.size());
                FAIL("synthesis does not write the value in its row's cost");
            }
            if (checkedOptimal < 2'000)
            {
                ++checkedOptimal;
                CAPTURE(value);
                CHECK(steps.size() == optimalSteps(value, width));
                if (row.rule == SynthesisRule::LogicalThenMovk)
                {
                    ++nearestChecked;
                    auto const [encoding, form] = nearestLogicalImmediate(value, width);
                    CHECK(steps.front().logical == encoding);
                    CHECK(steps.front().width == form);
                }
            }
        }
        CHECK(checkedOptimal >= 2'000);
        if (width == OperandWidth::X64)
            CHECK(nearestChecked > 0);
    }
}

TEST_CASE("Immediates.everySynthesisRuleIsExercised")
{
    // Each row is the one chosen for at least one value, and the anchors name which.
    auto const anchors = std::to_array<std::pair<uint64_t, SynthesisRule>>({
        { 0, SynthesisRule::SingleMovz },
        { 0xFFFF'FFFF'FFFF'FFFE, SynthesisRule::SingleMovn },
        { 0x00FF'00FF'00FF'00FF, SynthesisRule::LogicalImmediate },
        { 0x1234'0000'0000'5678, SynthesisRule::MovzThenMovk },
        { 0xFFFF'1234'FFFF'5678, SynthesisRule::MovnThenMovk },
        { 0x00FF'00FF'00FF'1234, SynthesisRule::LogicalThenMovk },
    });
    auto seen = std::set<SynthesisRule> {};
    for (auto const& [value, rule]: anchors)
    {
        CAPTURE(value);
        CHECK(synthesisRowFor(value, OperandWidth::X64).rule == rule);
        seen.insert(synthesisRowFor(value, OperandWidth::X64).rule);
    }
    CHECK(seen.size() == ConstantSynthesisTable.size());
    // LogicalThenMovk two halfwords off: three steps, where movz and movn need four.
    auto const twoOff = synthesize(0x00FF'00FF'5678'1234, OperandWidth::X64);
    REQUIRE(twoOff.size() == 3);
    CHECK(twoOff[0].operation == SynthesisOperation::OrrImmediate);
}

TEST_CASE("Immediates.floatImmediates")
{
    CHECK(encodeFloatImmediate(1.0) == 0x70);
    CHECK(encodeFloatImmediate(-2.5) == 0x84);
    CHECK(encodeFloatImmediate(31.0) == 0x3F);
    CHECK(encodeFloatImmediate(0.125) == 0x40);
    CHECK_FALSE(encodeFloatImmediate(0.1).has_value());
    CHECK_FALSE(encodeFloatImmediate(std::numeric_limits<double>::quiet_NaN()).has_value());
    CHECK_FALSE(encodeFloatImmediate(0.0).has_value());
    CHECK_FALSE(encodeFloatImmediate(-0.0).has_value());
    CHECK_FALSE(encodeFloatImmediate(32.0).has_value());
    CHECK_FALSE(encodeFloatImmediate(std::numeric_limits<double>::infinity()).has_value());
    // Every imm8 round-trips, and the 256 values are distinct.
    auto values = std::set<double> {};
    for (auto const encoded: std::views::iota(0, 256))
    {
        auto const value = decodeFloatImmediate(static_cast<uint8_t>(encoded));
        values.insert(value);
        CHECK(encodeFloatImmediate(value) == static_cast<uint8_t>(encoded));
        CHECK(std::abs(value) >= 0.125);
        CHECK(std::abs(value) <= 31.0);
    }
    CHECK(values.size() == 256);
}

TEST_CASE("Immediates.arithmeticImmediates")
{
    using Expected = std::optional<ArithmeticImmediate>;
    auto const immediate = [](uint16_t value, ImmediateShift shift, ImmediateSign sign) {
        return Expected { ArithmeticImmediate { .immediate12 = value, .shift = shift, .sign = sign } };
    };
    CHECK(encodeArithmeticImmediate(0) == immediate(0, ImmediateShift::None, ImmediateSign::AsIs));
    CHECK(encodeArithmeticImmediate(4095) == immediate(4095, ImmediateShift::None, ImmediateSign::AsIs));
    CHECK(encodeArithmeticImmediate(4096) == immediate(1, ImmediateShift::Lsl12, ImmediateSign::AsIs));
    CHECK(encodeArithmeticImmediate(0xFFF'000)
          == immediate(0xFFF, ImmediateShift::Lsl12, ImmediateSign::AsIs));
    CHECK(encodeArithmeticImmediate(-1) == immediate(1, ImmediateShift::None, ImmediateSign::Negated));
    CHECK(encodeArithmeticImmediate(-4096) == immediate(1, ImmediateShift::Lsl12, ImmediateSign::Negated));
    CHECK_FALSE(encodeArithmeticImmediate(4097).has_value());
    CHECK_FALSE(encodeArithmeticImmediate(0x1000'000).has_value());
    CHECK_FALSE(encodeArithmeticImmediate(-4097).has_value());
    CHECK_FALSE(encodeArithmeticImmediate(std::numeric_limits<int64_t>::min()).has_value());
    CHECK_FALSE(encodeArithmeticImmediate(std::numeric_limits<int64_t>::max()).has_value());
}

TEST_CASE("Contract.Immediates.synthesisOfAValuePastTheWidth", "[.contract]")
{
    // A W32 constant with bits above 31 is a selector bug, not a value to truncate.
    isoline::runtime::testing::endAtContractViolation();
    std::pmr::monotonic_buffer_resource memory;
    std::ignore = synthesizeConstant(uint64_t { 1 } << 32, OperandWidth::W32, memory);
    FAIL("SURVIVED: a W32 constant past 32 bits");
}
