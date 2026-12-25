// SPDX-License-Identifier: Apache-2.0
// x86-64's selection tables and the checks their static_asserts run at compile time, at run time: the vector
// sequences' well-formedness (VectorSequences.hpp), the vector choices' completeness (VectorChoices.hpp), the
// selection rows' encodings and fusions (Selector.hpp), the shuffle generators (ShufflePatterns.hpp) and the
// pseudo-instructions' constraints (Instructions.hpp); each check then refused on a table or a row broken one
// way at a time, so that what it refuses is seen refused.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/compiler/machine/Contracts.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/VectorChoices.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>

namespace x64 = isoline::compiler::x86_64;
namespace sequences = isoline::compiler::x86_64::sequences;

using isoline::compiler::machine::OperandRole;
using isoline::compiler::x86_64::EmitterKind;
using isoline::compiler::x86_64::encodingRow;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::OperandKind;
using isoline::compiler::x86_64::OperandSlot;
using isoline::compiler::x86_64::SelectionRow;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::SequenceDefinitions;
using isoline::compiler::x86_64::SequenceSlot;
using isoline::compiler::x86_64::SequenceStep;
using isoline::compiler::x86_64::VectorEncoding;
using isoline::compiler::x86_64::VectorSequence;
using isoline::compiler::x86_64::VectorSequenceRow;

namespace
{

/// A row of the steps @p steps (its name the first sequence's: the checks below read the steps alone).
[[nodiscard]] VectorSequenceRow rowOf(std::initializer_list<SequenceStep> steps)
{
    return x64::sequenceOf(VectorSequence {}, steps);
}

/// SelectionTable, copied for a test to break.
[[nodiscard]] std::vector<SelectionRow> selectionTable()
{
    return { SelectionTable.begin(), SelectionTable.end() };
}

} // namespace

TEST_CASE("X86_64Selector.sequenceSpellingPacksItsOperands")
{
    // VectorSequences.def's spelling, which the table evaluates at compile time, at run time.
    using isoline::compiler::x86_64::LaneImmediate;
    using isoline::compiler::x86_64::SequenceStepKind;
    // lane(): ((lane >> 1) & 1) × 8 + 2 of lane 3 is 10, packed and unpacked again.
    auto const lane = sequences::lane(1, 1, 8, 2);
    CHECK(lane.slot == SequenceSlot::Lane);
    CHECK(LaneImmediate::unpacked(lane.value).of(3) == 10);
    CHECK(LaneImmediate::unpacked(sequences::lane().value).of(5) == 5);
    CHECK(sequences::imm(-3).value == -3);
    auto const broadcast = sequences::broadcast(0x8000'0000U);
    CHECK(broadcast.slot == SequenceSlot::Constant);
    CHECK(broadcast.value == 0x8000'0000);
    // count(): a shift's count masked, plus what it adds.
    auto const count = sequences::count(15, 8);
    CHECK(count.slot == SequenceSlot::Count);
    CHECK(x64::countImmediateOf(count.value, 17) == 1 + 8);
    auto const matrix = sequences::shiftMatrix(sequences::V0, x64::ByteShift::RightSigned);
    CHECK(matrix.kind == SequenceStepKind::ShiftMatrix);
    CHECK(matrix.constant == std::to_underlying(x64::ByteShift::RightSigned));
    auto const mask = sequences::shiftMask(sequences::V1, x64::ShiftMask::QuadwordSign);
    CHECK(mask.kind == SequenceStepKind::ShiftMask);
    CHECK(mask.operands[0].slot == SequenceSlot::Vector1);
    CHECK(sequences::masked(sequences::step(Mnemonic::VpadddRRR, { sequences::Res })).mask
          == x64::Opmask::K1);
    // The pool's constants, each lane's value repeated.
    CHECK(sequences::splat64(sequences::V0, 7).high == 7);
    CHECK(sequences::splat32(sequences::V0, 0x8000'0001U).constant == 0x8000'0001'8000'0001U);
    CHECK(sequences::poolBytes(sequences::V0, 0x7F).high == 0x7F7F'7F7F'7F7F'7F7FU);
    CHECK(sequences::poolWords(sequences::V0, 0x00FF).constant == 0x00FF'00FF'00FF'00FFU);
}

TEST_CASE("X86_64Selector.vectorSequencesAreWellFormed")
{
    // The table's static_assert, part by part, at run time.
    for (auto const part: std::views::iota(std::size_t { 0 }, x64::VectorSequenceCheckParts))
    {
        INFO("part " << part);
        CHECK(x64::isWellFormedPart(part));
    }
    CHECK(x64::areWellFormedParts(std::make_index_sequence<x64::VectorSequenceCheckParts> {}));
    using namespace sequences;
    // A legacy step, a VEX one and an EVEX one, each well formed.
    CHECK(x64::isWellFormed(rowOf({ step(PadddRR, { Res, Op0, Op1 }) })));
    CHECK(x64::isWellFormed(rowOf({ step(VpadddRRR, { Res, Op0, Op1 }) })));
    CHECK(x64::isWellFormed(rowOf({ step(VpternlogdRRRI, { Res, Op0, Op1, Op2, imm(0x96) }) })));
    // No step, or a step of no operand.
    CHECK_FALSE(x64::isWellFormed(rowOf({})));
    CHECK_FALSE(x64::isWellFormed(rowOf({ SequenceStep { .form = PadddRR } })));
    // A legacy step with a write mask, of too few operands, of a source no step defined, of an immediate
    // where its form takes a register, or defining an operand.
    CHECK_FALSE(x64::isWellFormed(rowOf({ masked(step(PadddRR, { Res, Op0, Op1 })) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(PadddRR, { Res, Op0 }) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(PadddRR, { Res, Op0, V3 }) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(PadddRR, { Res, Op0, imm(1) }) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(PadddRR, { Op1, Op0, Op1 }) })));
    // A VEX step of too few operands, one with a write mask though it is no two-address form, and a VEX
    // store, whose first operand is no destination.
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(VpadddRRR, { Res, Op0 }) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ masked(step(VpadddRRR, { Res, Op0, Op1 })) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(VmovdquMR, { Mem, Op0 }) })));
    // A two-address EVEX step whose destination starts as a source no step defined.
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(VpternlogdRRRI, { Res, V0, Op0, Op1, imm(0x96) }) })));
    // A legacy store, and a store of a General register: rows of no result.
    CHECK(x64::isWellFormed(rowOf({ step(MovdquMR, { Mem, Op0 }) })));
    CHECK(x64::isWellFormed(rowOf({ step(MovdRX, { G0, Op0 }), step(Mov32MR, { Mem, G0 }) })));
    // General steps: a two-address one after the source its destination starts as; refused with a write
    // mask, of too few operands, after a source no step defined, or writing what its form only reads.
    CHECK(x64::isWellFormed(
        rowOf({ step(MovdRX, { G0, Op0 }), step(Shr32RI8, { G1, G0, imm(3) }), step(MovdXR, { Res, G1 }) })));
    CHECK_FALSE(
        x64::isWellFormed(rowOf({ step(MovdRX, { G0, Op0 }), masked(step(Shr32RI8, { G1, G0, imm(3) })) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(MovdRX, { G0, Op0 }), step(Shr32RI8, { G1, imm(3) }) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(Shr32RI8, { G1, G0, imm(3) }) })));
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(MovdRX, { G0, Op0 }), step(Cmp32RR, { G0, G0 }) })));
    // A row that defines no result and stores nothing.
    CHECK_FALSE(x64::isWellFormed(rowOf({ step(PadddRR, { V0, Op0, Op1 }) })));
}

TEST_CASE("X86_64Selector.sequenceDefinitionsTrackWhatIsDefined")
{
    // What a sequence's steps define, slot by slot: a register slot once, by a register of its kind; k1
    // once; a source a register defined of the slot's kind, k1 once written, a broadcast of a memory operand
    // that broadcasts, the access where any address may be.
    using namespace sequences;
    auto definitions = SequenceDefinitions {};
    CHECK_FALSE(definitions.define(Mem, OperandKind::Vector));
    CHECK_FALSE(definitions.define(V0, OperandKind::Memory128));
    CHECK_FALSE(definitions.define(G0, OperandKind::Vector));
    CHECK(definitions.define(G0, OperandKind::General64));
    CHECK_FALSE(definitions.define(G0, OperandKind::General64));
    CHECK_FALSE(definitions.defineMask(V0));
    auto const use = [](OperandKind kind) {
        return OperandSlot { .kind = kind, .role = OperandRole::Use };
    };
    auto const& memoryRow = encodingRow(Mnemonic::VpadddRRM);
    CHECK_FALSE(definitions.takes(use(OperandKind::Opmask), K1, memoryRow));
    CHECK(definitions.defineMask(K1));
    CHECK_FALSE(definitions.defineMask(K1));
    CHECK(definitions.takes(use(OperandKind::Opmask), K1, memoryRow));
    CHECK_FALSE(definitions.takes(
        OperandSlot { .kind = OperandKind::Vector, .role = OperandRole::Def }, Op0, memoryRow));
    CHECK(definitions.takes(use(OperandKind::General64), G0, memoryRow));
    CHECK_FALSE(definitions.takes(use(OperandKind::Vector), G0, memoryRow));
    CHECK_FALSE(definitions.takes(use(OperandKind::Vector), V1, memoryRow));
    CHECK(definitions.takes(use(OperandKind::Memory128), broadcast(1), memoryRow));
    CHECK_FALSE(
        definitions.takes(use(OperandKind::Memory128), broadcast(1), encodingRow(Mnemonic::VmovdquRM)));
    CHECK(definitions.takes(use(OperandKind::Memory128), Mem, memoryRow));
    CHECK_FALSE(definitions.takes(use(OperandKind::Memory128Aligned), Mem, memoryRow));
    CHECK_FALSE(definitions.takes(use(OperandKind::Address), Mem, memoryRow));
}

TEST_CASE("X86_64Selector.sequenceEncodingsAndMemoryForms")
{
    // The least encoding a row is emitted in: Legacy for legacy forms, Vex for a VEX row's form as it is,
    // Evex for an EVEX row's form, a write mask or a broadcast constant (a pool step changes none of it).
    using namespace sequences;
    auto const legacy = rowOf({ pool(V0, 1, 2), step(PadddRR, { Res, Op0, V0 }) });
    auto const vex = rowOf({ step(VpadddRRR, { Res, Op0, Op1 }) });
    auto const evex = rowOf({ step(VpternlogdRRRI, { Res, Op0, Op1, Op2, imm(0x96) }) });
    auto const broadcasting = rowOf({ step(VpadddRRM, { Res, Op0, broadcast(1) }) });
    CHECK(x64::minimumEncodingOf(legacy) == VectorEncoding::Legacy);
    CHECK(x64::minimumEncodingOf(vex) == VectorEncoding::Vex);
    CHECK(x64::minimumEncodingOf(evex) == VectorEncoding::Evex);
    CHECK(x64::minimumEncodingOf(broadcasting) == VectorEncoding::Evex);
    CHECK(x64::isEmittableIn(legacy, VectorEncoding::Legacy));
    CHECK(x64::isEmittableIn(vex, VectorEncoding::Evex));
    CHECK_FALSE(x64::isEmittableIn(evex, VectorEncoding::Vex));
    // A legacy form is itself in Legacy, its VEX form in Vex; an EVEX row's form has none in Vex.
    CHECK(x64::encodedFormOf(PadddRR, VectorEncoding::Legacy) == PadddRR);
    CHECK(x64::encodedFormOf(Shr32RI8, VectorEncoding::Vex) == Shr32RI8);
    CHECK(x64::encodedFormOf(PadddRR, VectorEncoding::Vex) == VpadddRRR);
    CHECK_FALSE(x64::encodedFormOf(VpternlogdRRRI, VectorEncoding::Vex).has_value());
    CHECK(x64::isImmediateKind(OperandKind::Signed8));
    CHECK_FALSE(x64::isImmediateKind(OperandKind::Vector));
    // The memory form of a step: its register operand's position past a two-address destination's source;
    // none for a constant's step, for a form of none in the encoding, or where that operand is no register.
    auto const memory = x64::memoryStepFormOf(step(PadddRR, { Res, Op0, V0 }), VectorEncoding::Legacy);
    REQUIRE(memory.has_value());
    CHECK(memory->position == 2);
    CHECK_FALSE(x64::memoryStepFormOf(pool(V0, 1, 2), VectorEncoding::Legacy).has_value());
    CHECK_FALSE(
        x64::memoryStepFormOf(step(VpternlogdRRRI, { Res, Op0, Op1, Op2, imm(0) }), VectorEncoding::Vex)
            .has_value());
    CHECK_FALSE(
        x64::memoryStepFormOf(step(VpadddRRR, { Res, Op0, imm(1) }), VectorEncoding::Vex).has_value());
}

TEST_CASE("X86_64Selector.vectorEncodingsAreRequired")
{
    // Selector.hpp's static_asserts at run time: every vector sequence row is emitted in an encoding its
    // sequence allows and its features run, and every fusion row is a VEX or EVEX sequence; refused where an
    // EVEX sequence's row asks for Legacy, a VEX row drops AVX, or a fusion row is legacy.
    CHECK(x64::areVectorEncodingsRequired());
    CHECK(x64::areFusionRowsSequenced());
    auto const rowOfEncoding = [](std::vector<SelectionRow>& table, VectorEncoding encoding) {
        auto const found = std::ranges::find_if(table, [&](SelectionRow const& row) {
            return row.emitter.kind == EmitterKind::VectorSequence && row.emitter.encoding == encoding
                   && !x64::isFusionPattern(row.pattern);
        });
        REQUIRE(found != table.end());
        return found;
    };
    auto legacyEvex = selectionTable();
    auto const evexRow = rowOfEncoding(legacyEvex, VectorEncoding::Evex);
    REQUIRE(x64::minimumEncodingOf(
                x64::vectorSequenceRow(static_cast<VectorSequence>(evexRow->emitter.parameter)))
            == VectorEncoding::Evex);
    evexRow->emitter.encoding = VectorEncoding::Legacy;
    CHECK_FALSE(x64::areVectorEncodingsRequired(legacyEvex));
    auto ungated = selectionTable();
    rowOfEncoding(ungated, VectorEncoding::Vex)->requirement = {};
    CHECK_FALSE(x64::areVectorEncodingsRequired(ungated));
    auto legacyFusion = selectionTable();
    auto const fusion = std::ranges::find_if(
        legacyFusion, [](SelectionRow const& row) { return x64::isFusionPattern(row.pattern); });
    REQUIRE(fusion != legacyFusion.end());
    fusion->emitter.encoding = VectorEncoding::Legacy;
    CHECK_FALSE(x64::areFusionRowsSequenced(legacyFusion));
}

TEST_CASE("X86_64Selector.vectorChoicesAreComplete")
{
    // VectorChoices.hpp's static_assert at run time; refused where a row's lane is past its shape's, or a
    // shape loses its SSE2 rows.
    CHECK(x64::isVectorChoiceTableComplete());
    auto pastItsLanes = std::vector(x64::VectorChoiceTable.begin(), x64::VectorChoiceTable.end());
    pastItsLanes.front().lane = 16;
    CHECK_FALSE(x64::isVectorChoiceTableComplete(pastItsLanes));
    auto withoutSse2 = std::vector(x64::VectorChoiceTable.begin(), x64::VectorChoiceTable.end());
    auto const operation = x64::VectorChoiceTable.front().operation;
    auto const shape = x64::VectorChoiceTable.front().shape;
    std::erase_if(withoutSse2, [&](x64::VectorChoiceRow const& row) {
        return row.operation == operation && row.shape == shape && row.tier == x64::VectorTier::Sse2;
    });
    REQUIRE(withoutSse2.size() < x64::VectorChoiceTable.size());
    CHECK_FALSE(x64::isVectorChoiceTableComplete(withoutSse2));
}

TEST_CASE("X86_64Selector.tableShufflesHaveNoFixedLanes")
{
    // A shape no fixed generator describes (pshufb's tables) has no lanes of its own: matchShuffle() reads
    // its operands off the shuffle instead.
    auto const table = std::ranges::find(
        x64::ShufflePatternTable, x64::ShuffleShape::TableOne, &x64::ShufflePatternRow::shape);
    REQUIRE(table != x64::ShufflePatternTable.end());
    CHECK_FALSE(x64::detail::lanesOf(*table, 0, 1, 0).has_value());
}

TEST_CASE("X86_64Selector.pseudoInstructionConstraints")
{
    // The contracts' constraint spelling, which Instructions.hpp's tables evaluate at compile time, at run time: a low
    // Float operand is xmm0 to xmm15's; a tail call's layout has the internal convention's arguments and no
    // result.
    auto const low = isoline::compiler::machine::contract::lowFloat(OperandRole::Use).constraint;
    CHECK(low.role == OperandRole::Use);
    CHECK(low.registerClass == isoline::compiler::machine::RegisterClass::Float);
    CHECK(low.subset == isoline::compiler::machine::RegisterSubset::Low16);
    using Constraints = x64::PseudoConstraints<x64::SystemVConvention>;
    auto const tail = Constraints::tailCall(x64::TailDirectLead);
    CHECK(tail.lead == Constraints::TailDirectLayout.lead);
    CHECK(tail.arguments == Constraints::TailDirectLayout.arguments);
    CHECK(tail.arguments == Constraints::DirectLayout.arguments);
    CHECK(tail.results == 0);
}
