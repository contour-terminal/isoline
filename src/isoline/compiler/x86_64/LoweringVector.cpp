// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/LoweringVector.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>

namespace isoline::compiler::x86_64
{

using machine::VirtualRegister;

std::optional<VectorSequenceRow> shuffleSequenceOf(ShuffleLanes const& lanes,
                                                   ShuffleMatch const& match) noexcept
{
    using namespace sequences;
    auto const& pattern = ShufflePatternTable[std::to_underlying(match.pattern)];
    auto const operandSlot = [](uint8_t operand) {
        return operand == 0 ? Op0 : Op1;
    };
    auto const first = operandSlot(match.first);
    auto const second = operandSlot(match.second);
    auto const parameter = imm(match.parameter);
    // The sequence names no row of VectorSequences.def: any enumerator names it.
    auto const name = VectorSequence {};
    switch (pattern.shape)
    {
        case ShuffleShape::Copy: return sequenceOf(name, { step(pattern.form, { Res, first }) });
        case ShuffleShape::ShuffleDoublewords:
        case ShuffleShape::ShuffleLowWords:
        case ShuffleShape::ShuffleHighWords:
            return sequenceOf(name, { step(pattern.form, { Res, first, parameter }) });
        case ShuffleShape::UnpackLow:
        case ShuffleShape::UnpackHigh:
        case ShuffleShape::MoveLow: return sequenceOf(name, { step(pattern.form, { Res, first, second }) });
        case ShuffleShape::ShuffleSingles:
        case ShuffleShape::BlendWords:
            return sequenceOf(name, { step(pattern.form, { Res, first, second, parameter }) });
        case ShuffleShape::AlignRight:
            // palignr of the high half (the second) by the low one (the first).
            return sequenceOf(name, { step(pattern.form, { Res, second, first, parameter }) });
        case ShuffleShape::TableOne: {
            auto const indices = pshufbIndicesOf(lanes, match.first);
            return sequenceOf(name,
                              { pool(V0, indices[0], indices[1]), step(pattern.form, { Res, first, V0 }) });
        }
        case ShuffleShape::TableTwo: {
            auto const low = pshufbIndicesOf(lanes, 0);
            auto const high = pshufbIndicesOf(lanes, 1);
            return sequenceOf(name,
                              { pool(V0, low[0], low[1]),
                                pool(V1, high[0], high[1]),
                                step(pattern.form, { V2, Op0, V0 }),
                                step(pattern.form, { V3, Op1, V1 }),
                                step(Mnemonic::PorRR, { Res, V2, V3 }) });
        }
        case ShuffleShape::PermuteTwo: {
            // The indices overwritten by the bytes they select: vpermi2b's destination starts as them.
            auto const indices = permuteIndicesOf(lanes);
            return sequenceOf(
                name, { pool(V0, indices[0], indices[1]), step(pattern.form, { Res, V0, Op0, Op1 }) });
        }
        case ShuffleShape::Words: break;
    }
    return std::nullopt;
}

VirtualRegister shuffleWords(Writer const& writer,
                             VectorEncoding encoding,
                             ShuffleLanes const& lanes,
                             std::array<VirtualRegister, 2> operands)
{
    constexpr auto Words = std::size_t { 8 };
    auto const wordAt = [&](std::size_t word) {
        return detail::wholeLaneAt(lanes, word, 2);
    };
    auto const inPlace = [&](uint8_t operand) {
        return std::ranges::count_if(std::views::iota(std::size_t { 0 }, Words), [&](std::size_t word) {
            return wordAt(word) == std::pair { operand, word };
        });
    };
    auto const start = inPlace(1) > inPlace(0) ? uint8_t { 1 } : uint8_t { 0 };
    // pextrw of the word holding byte index @p byte of the operands.
    auto const extract = [&](uint8_t byte) {
        auto const bits = writer.general();
        writer.emit(Mnemonic::PextrwRRI,
                    { writer.def(bits), writer.use(operands[byte / 16U]), immediate((byte % 16) / 2) });
        return bits;
    };
    auto result = operands[start];
    for (auto const word: std::views::iota(std::size_t { 0 }, Words))
    {
        auto const whole = wordAt(word);
        if (whole == std::pair { start, word })
            continue;
        auto const bits = [&] {
            if (whole)
                return extract(lanes[2 * word]);
            auto const made = writer.general();
            auto const low = lanes[2 * word];
            auto const high = lanes[(2 * word) + 1];
            auto const lowWord = extract(low);
            if (low % 2 == 1)
                writer.emit(Mnemonic::Shr32RI8, { writer.useDef(lowWord), immediate(8) });
            writer.emit(Mnemonic::Movzx32R8, { writer.def(made), writer.use(lowWord) });
            auto const highWord = extract(high);
            if (high % 2 == 1)
                writer.emit(Mnemonic::And32RI, { writer.useDef(highWord), immediate(0xFF00) });
            else
                writer.emit(Mnemonic::Shl32RI8, { writer.useDef(highWord), immediate(8) });
            writer.emit(Mnemonic::Or32RR, { writer.useDef(made), writer.use(highWord) });
            return made;
        }();
        auto const inserted = writer.wide();
        auto const lane = immediate(static_cast<int64_t>(word));
        if (encoding == VectorEncoding::Legacy)
        {
            writer.emit(Mnemonic::MovapsRR, { writer.def(inserted), writer.use(result) });
            writer.emit(Mnemonic::PinsrwRRI, { writer.useDef(inserted), writer.use(bits), lane });
        }
        else
            writer.emit(Mnemonic::VpinsrwRRRI,
                        { writer.def(inserted), writer.use(result), writer.use(bits), lane });
        result = inserted;
    }
    // Every word in place is the start operand's Copy, which a cheaper row matches: never the fallback's.
    Require(result != operands[start]);
    return result;
}

namespace
{
    /// The two 64-bit halves of @p vector in General registers, the low first: movq, and movq of pshufd's
    /// high half.
    [[nodiscard]] std::array<VirtualRegister, 2> halvesOf(Writer const& writer, VirtualRegister vector)
    {
        auto const low = writer.general();
        writer.emit(Mnemonic::MovqRX, { writer.def(low), writer.use(vector) });
        auto const shuffled = writer.wide();
        writer.emit(Mnemonic::PshufdRRI, { writer.def(shuffled), writer.use(vector), immediate(0xEE) });
        auto const high = writer.general();
        writer.emit(Mnemonic::MovqRX, { writer.def(high), writer.use(shuffled) });
        return { low, high };
    }

    /// The vector of halves @p halves, the low first: movq of each, punpcklqdq (its VEX form in @p
    /// encoding's).
    [[nodiscard]] VirtualRegister joined(Writer const& writer,
                                         VectorEncoding encoding,
                                         std::array<VirtualRegister, 2> halves)
    {
        auto const low = writer.wide();
        writer.emit(Mnemonic::MovqXR, { writer.def(low), writer.use(halves[0]) });
        auto const high = writer.wide();
        writer.emit(Mnemonic::MovqXR, { writer.def(high), writer.use(halves[1]) });
        auto const result = writer.wide();
        if (encoding == VectorEncoding::Legacy)
        {
            writer.emit(Mnemonic::MovapsRR, { writer.def(result), writer.use(low) });
            writer.emit(Mnemonic::PunpcklqdqRR, { writer.useDef(result), writer.use(high) });
        }
        else
            writer.emit(Mnemonic::VpunpcklqdqRRR, { writer.def(result), writer.use(low), writer.use(high) });
        return result;
    }

    /// The vector of @p stub called once per 64-bit half, the low first, on the words @p wordsOf gives for
    /// that half (a callable of the half's index), joined back (D10's SSE2 fallback by a stub).
    template <typename WordsOf>
    [[nodiscard]] VirtualRegister stubPerHalf(Writer const& writer,
                                              CallConventions const& conventions,
                                              VectorEncoding encoding,
                                              RuntimeStub stub,
                                              WordsOf const& wordsOf)
    {
        auto results = std::array<VirtualRegister, 2> {};
        for (auto const half: { std::size_t { 0 }, std::size_t { 1 } })
            results[half] = callStub(writer, conventions, stub, wordsOf(half));
        return joined(writer, encoding, results);
    }
} // namespace

VirtualRegister fusedMultiplyAddStub(Writer const& writer,
                                     CallConventions const& conventions,
                                     VectorEncoding encoding,
                                     FusedMultiplyAddOperation operation,
                                     std::array<VirtualRegister, 3> operands)
{
    auto const a = halvesOf(writer, operands[0]);
    auto const b = halvesOf(writer, operands[1]);
    auto const c = halvesOf(writer, operands[2]);
    return stubPerHalf(
        writer, conventions, encoding, RuntimeStub::VectorFusedMultiplyAdd, [&](std::size_t half) {
            auto const selected =
                materializeInteger(writer, IntegerWidth::Bits32, std::to_underlying(operation));
            return std::array { selected, a[half], b[half], c[half] };
        });
}

VirtualRegister swizzleStub(Writer const& writer,
                            CallConventions const& conventions,
                            VectorEncoding encoding,
                            VirtualRegister vector,
                            VirtualRegister indices)
{
    auto const bytes = halvesOf(writer, vector);
    auto const selectors = halvesOf(writer, indices);
    return stubPerHalf(writer, conventions, encoding, RuntimeStub::VectorSwizzle, [&](std::size_t half) {
        return std::array { bytes[0], bytes[1], selectors[half] };
    });
}

} // namespace isoline::compiler::x86_64
