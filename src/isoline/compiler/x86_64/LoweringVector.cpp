// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/LoweringVector.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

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

VectorSequenceRow shuffleSequenceOf(ShuffleShapeRow const& row,
                                    ShuffleLanes const& lanes,
                                    ShuffleMatch const& match) noexcept
{
    using namespace sequences;
    auto const& pattern = ShufflePatternTable[std::to_underlying(match.pattern)];
    auto const operandOf = [&](ShuffleOperand operand) {
        switch (operand)
        {
            case ShuffleOperand::Result: return Res;
            case ShuffleOperand::First: return match.first == 0 ? Op0 : Op1;
            case ShuffleOperand::Second: return match.second == 0 ? Op0 : Op1;
            case ShuffleOperand::Operand0: return Op0;
            case ShuffleOperand::Operand1: return Op1;
            case ShuffleOperand::Parameter: return imm(match.parameter);
            case ShuffleOperand::Vector0: return V0;
            case ShuffleOperand::Vector1: return V1;
            case ShuffleOperand::Vector2: return V2;
            case ShuffleOperand::Vector3: break;
        }
        return V3;
    };
    auto const constantOf = [&](ShuffleIndices indices) {
        switch (indices)
        {
            case ShuffleIndices::TableOfFirst: return pshufbIndicesOf(lanes, match.first);
            case ShuffleIndices::TableOfOperand0: return pshufbIndicesOf(lanes, 0);
            case ShuffleIndices::TableOfOperand1: return pshufbIndicesOf(lanes, 1);
            case ShuffleIndices::Permute: return permuteIndicesOf(lanes);
            case ShuffleIndices::None: break;
        }
        return std::array<uint64_t, 2> {}; // uncovered(exhaustive-switch)
    };
    // The sequence names no row of VectorSequences.def: any enumerator names it.
    auto sequence = VectorSequenceRow { .sequence = VectorSequence {}, .count = row.count };
    for (auto const [index, step]: core::views::enumerate(std::span(row.steps).first(row.count)))
    {
        auto& made = sequence.steps[static_cast<std::size_t>(index)];
        if (step.indices != ShuffleIndices::None)
        {
            auto const constant = constantOf(step.indices);
            made = pool(operandOf(step.operands[0]), constant[0], constant[1]);
            continue;
        }
        made = SequenceStep { .form = step.form.value_or(pattern.form), .count = step.count };
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
            made.operands[position] = operandOf(step.operands[position]);
    }
    return sequence;
}

std::array<VirtualRegister, 2> vectorHalvesOf(Writer const& writer, VirtualRegister vector)
{
    auto const low = writer.general();
    writer.emit(Mnemonic::MovqRX, { writer.def(low), writer.use(vector) });
    auto const shuffled = writer.wide();
    writer.emit(Mnemonic::PshufdRRI, { writer.def(shuffled), writer.use(vector), immediate(0xEE) });
    auto const high = writer.general();
    writer.emit(Mnemonic::MovqRX, { writer.def(high), writer.use(shuffled) });
    return { low, high };
}

VirtualRegister joinedHalves(Writer const& writer,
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

namespace
{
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
        return joinedHalves(writer, encoding, results);
    }
} // namespace

VirtualRegister fusedMultiplyAddStub(Writer const& writer,
                                     CallConventions const& conventions,
                                     VectorEncoding encoding,
                                     FusedMultiplyAddOperation operation,
                                     std::array<VirtualRegister, 3> operands)
{
    auto const a = vectorHalvesOf(writer, operands[0]);
    auto const b = vectorHalvesOf(writer, operands[1]);
    auto const c = vectorHalvesOf(writer, operands[2]);
    return stubPerHalf(
        writer, conventions, encoding, RuntimeStub::VectorFusedMultiplyAdd, [&](std::size_t half) {
            auto const selected =
                materializeInteger(writer, IntegerWidth::Bits32, std::to_underlying(operation));
            return std::array { selected, a[half], b[half], c[half] };
        });
}

} // namespace isoline::compiler::x86_64
