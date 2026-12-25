// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64 instruction selection, driven by one table: Selection.def's rows, each {name, root operation,
// pattern, requires, cost, emitter}, grouped by root operation in Operation order and tried in table order
// (P5 Decision "Instruction selection: table-driven maximal munch"). A row applies when the target has every
// CPU feature it requires (its Requires set is a subset of the target's, P5b D25) and its pattern matches the
// instruction's operands; its emitter is data: an
// EmitterKind and the forms, condition and parameter it is given, interpreted by the selector, so that rows
// of one shape (every ALU operation, every comparison) share one emitter. Every operation has a baseline row
// (no feature, pattern Any) last among its rows, which every other row falls back to.
//
// Selection walks each block bottom-up to decide what each instruction folds: a single-use load later folded
// into its user's memory operand, across only Pure and MayTrap instructions (P5 Decision "Effects are a
// column"); a single-use comparison into its branch or select; a constant into an immediate. It then emits
// each block top-down, in reverse postorder so that every value is defined before it is read, splitting
// critical edges as it goes (R6): no block is added after selection.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/StepInterpreter.hpp>
#include <isoline/compiler/x86_64/StubRows.hpp>
#include <isoline/compiler/x86_64/VectorChoices.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>

namespace isoline::compiler::x86_64
{

/// What a row asks of its root instruction's operands beyond their types: the Pattern column.
enum class Pattern : uint8_t
{
    Any,             ///< Nothing: every operand in a register.
    RhsConst32,      ///< The second operand a constant that fits a sign-extended 32-bit immediate.
    RhsNonZeroConst, ///< The second operand a nonzero constant: a divisor that cannot trap.
    /// A 128-bit add's or sub's right high half (its fourth operand) a constant that fits a sign-extended
    /// 8-bit immediate: adc or sbb of the immediate, the constant in no register (most often zero, a word
    /// added to a 128-bit value).
    HighRhsConst8,
    StoredConst,      ///< A store's value a constant its immediate form holds (StoreFormTable).
    RhsSingleUseLoad, ///< The second operand a full-width load of one use, in the block, foldable here.
    /// The second operand a float constant, read from the function's pool as the instruction's memory
    /// operand, so that no register holds it.
    RhsFloatConst,
    /// The first operand of a commutative operation a float constant that is no NaN: RhsFloatConst with the
    /// operands exchanged. (Of two NaNs, x86-64 gives the first; of one, that one, whichever it is.)
    LhsFloatConst,
    AddressAddConst, ///< An add of a 32-bit constant, as lea: the result in a register of its own.
    /// An add of a 32-bit constant to an add of the same type, of one use, in the block: one lea of both
    /// registers and the constant, so that the sum makes one hop on its chain, not two (#42).
    AddOfAddConst,
    ScaledIndexAdd, ///< An add of a shl by 1, 2 or 3 of one use, in the block: lea with the index scaled.
    AndOfNot,       ///< An and of a not (a xor with all ones) of one use, in the block: andn.
    /// A branch on a comparison of one use, in the block: an integer or float ordering compare, a zero test
    /// or a ref.is_null (isFoldableComparison()), as cmp, test or ucomis, and jcc.
    CompareIntoBranch,
    CompareIntoSelect, ///< A select on a comparison CompareIntoBranch folds: its cmp or test, and cmovcc.
    /// A trapIf on a comparison CompareIntoBranch folds: its cmp or test, and a jcc to the trap site.
    CompareIntoTrap,
    /// A MemoryCopy stub call whose operands lie below 2^32: its memories constants, its offsets and count
    /// I32s translation zero-extended (a 32-bit memory's), or I64 constants below 2^32 (a 64-bit memory's
    /// too), the extensions of one use folded.
    NarrowMemoryCopy,
    /// A SharedMemoryCopy stub call (either memory shared) whose operands lie below 2^32, as
    /// NarrowMemoryCopy.
    NarrowSharedMemoryCopy,
    /// A MemoryFill stub call whose operands lie below 2^32: its memory a constant, its offset, value and
    /// count narrow, as NarrowMemoryCopy's.
    NarrowMemoryFill,
    /// A SharedMemoryFill stub call whose operands lie below 2^32, as NarrowMemoryFill.
    NarrowSharedMemoryFill,
    /// An atomic read-modify-write whose result nothing reads, of an operation with a lock form in memory of
    /// a constant (AtomicReadModifyWriteRow::unusedImmediate) and its operand a constant that fits its imm8
    /// (inMemoryImmediateOf()).
    UnusedResultConst,
    /// An atomic read-modify-write whose result nothing reads, of an operation with a lock form in memory for
    /// it (AtomicReadModifyWriteRow::unused): an add, a sub, an and, an or or a xor.
    UnusedResult,
    /// A store of an add, sub, and, or or xor (StoredOperationTable) of one use whose first operand is a load
    /// of one use of the same address, memory and width, all three in the block with nothing between the load
    /// and the store that a load may not pass, and whose second operand is a constant that fits an imm8
    /// (inMemoryImmediateOf()): the three are one plain instruction in memory (AtomicReadModifyWriteRow's
    /// plainImmediate). An unshared memory's read-modify-write, as translation lowers it, or `m[i] += c`.
    StoredReadModifyWriteConst,
    /// The same of any second operand, in a register (AtomicReadModifyWriteRow's plain).
    StoredReadModifyWrite,
    /// The function's entry: the FunctionEntry poll first in the entry block, or the frame's charge first or
    /// right after it. Both run in the prologue, before the frame is allocated (enterFrame()).
    FunctionEntry,
    /// A v128 bitwise tree (BitwiseOperationTable) of at most MaxBitwiseNodes nodes over at most three
    /// distinct leaves, its interior nodes of one use each, in the block, and at least one of them: one
    /// vpternlogd (P5b Decision D23). Matched iteratively, breadth first from the root.
    BitwiseTree3,
    /// v128.or of i32x4.shl(x, c) and i32x4.shr_u(x, d), each of one use, in the block, with constant counts
    /// that sum to 32 modulo 32 each: vprold by c (VectorRotateTable).
    RotateWordsByConstant,
    /// The same of i64x2's shifts, whose counts sum to 64: vprolq.
    RotateQuadwordsByConstant,
    /// i32x4.add of an i32x4.dot_i16x8_s of one use, in the block, and another vector: vpdpwssd.
    DotAccumulate,
    /// A leaveFrame of a function whose frame was only checked (intermediate::FrameAccounting::CheckedOnly):
    /// nothing to give back.
    CheckedOnlyFrame,
};

/// The last Pattern enumerator.
inline constexpr auto LastPattern = Pattern::CheckedOnlyFrame;

/// The most nodes a pattern's guarantee builds.
inline constexpr auto PatternGuaranteeNodes = std::size_t { 8 };

/// What a pattern guarantees of the operands of an instruction it matches (#536), as a 1-bit meaning:
/// variable k is operand k's value, as the operation's meaning reads it
/// (intermediate::operationVariableOf(k)).
using PatternGuarantee = machine::Meaning<PatternGuaranteeNodes>;

[[nodiscard]] constexpr PatternGuarantee rotateGuaranteeOf(Pattern pattern);

/// What @p pattern guarantees of the operands of an instruction it matches, as far as a meaning over their
/// values states it: RhsConst32's immediate fits a sign-extended 32-bit one, RhsNonZeroConst's divisor is
/// nonzero, HighRhsConst8's fourth operand fits a sign-extended 8-bit immediate; a rotate pattern's shift
/// counts (variable 0 its shl's, 1 its shr_u's, #537) sum to its lanes' width, each taken modulo it
/// (rotateGuaranteeOf()). BitwiseTree3 and DotAccumulate guarantee nothing of their operands' values: what
/// they fuse is an identity of every value, X86_64Selector.fusionGuaranteesHold's.
/// @param pattern The pattern.
/// @param type The type of the instruction's first operand, which RhsConst32 reads its constant at (an I32
///             operation's any constant fits, its form 32 bits wide), and of RhsNonZeroConst's divisor.
/// @return The guarantee; none for a pattern that guarantees nothing of its operands' values.
[[nodiscard]] constexpr std::optional<PatternGuarantee> guaranteeOf(Pattern pattern, intermediate::Type type)
{
    namespace meaning = machine::meaning;
    auto build = machine::MeaningBuilder<PatternGuaranteeNodes> {};
    auto const isI32 = type == intermediate::Type::I32;
    auto const fitsSignExtended = [&](uint16_t operand, uint8_t bits) {
        auto const value = build.variable(operand, 64);
        return meaning::equal(
            meaning::signExtend(meaning::extract(value, static_cast<uint8_t>(bits - 1U), 0), 64), value);
    };
    switch (pattern)
    {
        case Pattern::RhsConst32:
            if (isI32)
                return build.finish(build.constant(1, 1));
            return build.finish(fitsSignExtended(1, 32));
        case Pattern::RhsNonZeroConst: {
            auto const divisor = build.variable(1, isI32 ? 32 : 64);
            return build.finish(meaning::bitNot(meaning::equal(divisor, build.constant(0, divisor.width))));
        }
        case Pattern::HighRhsConst8: return build.finish(fitsSignExtended(3, 8));
        case Pattern::RotateWordsByConstant:
        case Pattern::RotateQuadwordsByConstant: return rotateGuaranteeOf(pattern);
        default: return std::nullopt;
    }
}

/// A rotate pattern's shifts (P5b Decision D23): or(shl(x, c), shr_u(x, width − c)) is a rotate left by c.
struct VectorRotateRow
{
    Pattern pattern;                    ///< The pattern.
    intermediate::Operation shiftLeft;  ///< Its shl.
    intermediate::Operation shiftRight; ///< Its shr_u.
    uint8_t width;                      ///< Its lanes' width in bits, which the counts sum to.
};

/// Every rotate pattern, by the lanes AVX-512 rotates (vprold, vprolq; it has no byte or word rotate).
inline constexpr auto VectorRotateTable = std::to_array<VectorRotateRow>({
    { .pattern = Pattern::RotateWordsByConstant,
      .shiftLeft = intermediate::Operation::I32x4Shl,
      .shiftRight = intermediate::Operation::I32x4ShrU,
      .width = 32 },
    { .pattern = Pattern::RotateQuadwordsByConstant,
      .shiftLeft = intermediate::Operation::I64x2Shl,
      .shiftRight = intermediate::Operation::I64x2ShrU,
      .width = 64 },
});

/// What a rotate pattern guarantees (#537): its shifts' constant counts, variable 0 the shl's and 1 the
/// shr_u's (32 bits each, as the shifts' meanings read them), sum to its row's lane width, each taken modulo
/// the width, as the selector matches them: or(shl(x, c), shr_u(x, d)) is then a rotate left by c.
/// @param pattern RotateWordsByConstant or RotateQuadwordsByConstant.
/// @return The guarantee.
[[nodiscard]] constexpr PatternGuarantee rotateGuaranteeOf(Pattern pattern)
{
    namespace meaning = machine::meaning;
    auto const row = std::ranges::find(VectorRotateTable, pattern, &VectorRotateRow::pattern);
    Require(row != VectorRotateTable.end());
    auto build = machine::MeaningBuilder<PatternGuaranteeNodes> {};
    auto const mask = build.constant(row->width - 1U, 32);
    auto const sum = meaning::add(meaning::bitAnd(build.variable(0, 32), mask),
                                  meaning::bitAnd(build.variable(1, 32), mask));
    return build.finish(meaning::equal(sum, build.constant(row->width, 32)));
}

/// The most nodes a shuffle pattern's guarantee builds.
inline constexpr auto ShuffleGuaranteeNodes = std::size_t { 96 };

/// What a shuffle pattern's row guarantees of a shuffle it matches (#537), as a 1-bit meaning: variable 0 is
/// its sixteen lane indices, index i in byte i (the shuffle's ShuffleLane immediates, as its meaning reads
/// them).
using ShuffleGuarantee = machine::Meaning<ShuffleGuaranteeNodes>;

/// What @p pattern's row (ShufflePatterns.def) guarantees of the lane indices of a shuffle it matches,
/// exactly: where it holds the row matches. A row of no parameter is one of its index vectors for the operand
/// orders (ShufflePatterns.hpp's generator); pshufd's (and shufps's halves) whole doublewords of one operand;
/// pshuflw's and pshufhw's whole words of one operand, the other half kept and the shuffled one's words its
/// own; palignr's consecutive indices from a byte that is no operand's first; pblendw's each word its own of
/// either operand; pshufb's of one operand; the rest every shuffle.
/// @param pattern The row.
/// @return Its guarantee.
[[nodiscard]] constexpr ShuffleGuarantee shuffleGuaranteeOf(ShufflePattern pattern)
{
    namespace meaning = machine::meaning;
    auto const& row = ShufflePatternTable[std::to_underlying(pattern)];
    auto build = machine::MeaningBuilder<ShuffleGuaranteeNodes> {};
    auto const indices = build.variable(0, 128);
    auto const nibbles = [&](uint64_t low, uint64_t high) {
        return meaning::bitAnd(indices, meaning::constant128(build, low, high));
    };
    constexpr auto LowNibbles = uint64_t { 0x0F0F'0F0F'0F0F'0F0F };
    constexpr auto HalfBits = uint64_t { 0x0808'0808'0808'0808 };
    switch (row.shape)
    {
        case ShuffleShape::Copy:
        case ShuffleShape::UnpackLow:
        case ShuffleShape::UnpackHigh:
        case ShuffleShape::MoveLow: {
            auto candidates = std::array<std::array<uint64_t, 2>, 4> {};
            auto count = std::size_t { 0 };
            for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
                for (auto const second: { uint8_t { 0 }, uint8_t { 1 } })
                    if (auto const lanes = detail::lanesOf(row, first, second, 0))
                    {
                        auto candidate = std::array<uint64_t, 2> {};
                        for (auto const byte: std::views::iota(0U, 16U))
                            candidate[byte / 8] |= uint64_t { (*lanes)[byte] } << (8U * (byte % 8U));
                        candidates[count++] = candidate;
                    }
            return build.finish(meaning::isOneOf(indices, candidates, count));
        }
        case ShuffleShape::ShuffleDoublewords:
            return build.finish(
                meaning::bitAnd(meaning::isWholeLanes(indices, 4), meaning::isOneOperand(indices)));
        case ShuffleShape::ShuffleSingles:
            return build.finish(meaning::bitAnd(meaning::isWholeLanes(indices, 4),
                                                meaning::bitAnd(meaning::isOneOperand(indices, 0x00FF),
                                                                meaning::isOneOperand(indices, 0xFF00))));
        case ShuffleShape::ShuffleLowWords:
        case ShuffleShape::ShuffleHighWords: {
            // The kept half's words its own (bytes 8–15 of pshuflw's, 0–7 of pshufhw's), the shuffled half's
            // indices in that half of the operand (bit 3 clear for pshuflw's, set for pshufhw's).
            auto const isLow = row.shape == ShuffleShape::ShuffleLowWords;
            auto const kept = isLow ? meaning::equal(nibbles(0, LowNibbles),
                                                     meaning::constant128(build, 0, 0x0F0E'0D0C'0B0A'0908))
                                    : meaning::equal(nibbles(LowNibbles, 0),
                                                     meaning::constant128(build, 0x0706'0504'0302'0100, 0));
            auto const shuffled =
                isLow ? meaning::equal(nibbles(HalfBits, 0), build.constant(0, 128))
                      : meaning::equal(nibbles(0, HalfBits), meaning::constant128(build, 0, HalfBits));
            return build.finish(meaning::bitAnd(
                meaning::bitAnd(meaning::isWholeLanes(indices, 2), meaning::isOneOperand(indices)),
                meaning::bitAnd(kept, shuffled)));
        }
        case ShuffleShape::AlignRight: {
            auto const offset = meaning::extract(indices, 3, 0);
            return build.finish(
                meaning::bitAnd(meaning::isConsecutive(indices),
                                meaning::bitNot(meaning::equal(offset, build.constant(0, 4)))));
        }
        case ShuffleShape::BlendWords:
            return build.finish(
                meaning::bitAnd(meaning::isWholeLanes(indices, 2),
                                meaning::equal(nibbles(LowNibbles, LowNibbles), meaning::byteRamp(build))));
        case ShuffleShape::TableOne: return build.finish(meaning::isOneOperand(indices));
        case ShuffleShape::TableTwo:
        case ShuffleShape::PermuteTwo:
        case ShuffleShape::Words: break;
    }
    return build.finish(build.constant(1, 1));
}

/// What interprets a row: the shape of the code it emits.
enum class EmitterKind : uint8_t
{
    Nothing,       ///< Emits nothing: a removed instruction.
    FloatConstant, ///< A float constant: zero by xorps, any other loaded from the function's pool.
    FloatCompare,  ///< ucomis (operands in order or swapped), setcc of an above-or-equal-style condition.
    FloatEqual,    ///< ucomis, sete and setnp, and'd.
    FloatNotEqual, ///< ucomis, setne and setp, or'd.
    Unary,         ///< One instruction of a Def and a Use: a bit count, a conversion, sqrt, a move.
    FloatBinary,   ///< A float op of two registers: two-address, or its VEX form of three operands under AVX.
    FloatBinaryMemory, ///< The same of a register and the folded load's memory operand.
    /// The same of a register and the function's pool entry of the operand RhsFloatConst or LhsFloatConst
    /// names.
    FloatBinaryConstant,
    Rounding,     ///< roundss/roundsd with its mode (SSE4.1).
    RoundingStub, ///< callStub(FloatRound) with its operation (baseline).
    Sequence,     ///< A lowering sequence (Lowering.hpp), by its Sequence.
    /// A vector sequence (VectorSequences.hpp), by its VectorSequence, in the row's VectorEncoding.
    VectorSequence,
    /// canonicalizeNanVector: the CanonicalizeNanSingles or CanonicalizeNanDoubles sequence, by the lanes
    /// its immediate names, in the row's VectorEncoding (P5b Decision D13).
    CanonicalizeNanVector,
    /// v128.const (P5b Decision D11): pxor for zero, pcmpeqd for all ones, else a load of the module's pool,
    /// in the function's encoding (vectorEncodingFor()).
    VectorConstant,
    /// The vector sequence VectorChoiceTable chooses for the instruction's shape and lane at the row's
    /// VectorTier (its parameter), in the function's encoding: a vector load, a lane's load, store, extract
    /// or replace (P5b Task 23).
    VectorChoice,
    /// i8x16.shuffle by ShufflePatternTable's cheapest row the target's features run (P5b Decision D12), in
    /// the function's encoding.
    Shuffle,
    /// i8x16.swizzle without SSSE3, which has no byte permutation: the VectorSwizzle stub per 64-bit half of
    /// the indices (D10: an SSE2 fallback may be a stub).
    SwizzleStub,
    /// A relaxed fused multiply-add below the FMA tier (P5b D14, ruled 2026-12-11): the
    /// VectorFusedMultiplyAdd stub per 64-bit half, its FusedMultiplyAddOperation the parameter.
    FusedMultiplyAddStub,
    Load,                        ///< A load by LoadFormTable.
    Store,                       ///< A store by StoreFormTable.
    StoreImmediate,              ///< A store of a constant by its StoreFormTable row's immediate form.
    MemoryBase,                  ///< A memory's base through the instance's views.
    MemoryBound,                 ///< A memory's size through the instance's views.
    AtomicStore,                 ///< atomicStore(): xchg.
    AtomicReadModifyWrite,       ///< atomicReadModifyWrite(): lock xadd, xchg, or Pseudo::AtomicLoop.
    AtomicUnusedReadModifyWrite, ///< readModifyWriteInMemory(): lock add, sub, and, or or xor in memory.
    /// readModifyWriteInMemoryImmediate(): the same of an imm8.
    AtomicUnusedReadModifyWriteImmediate,
    /// readModifyWriteInMemory() without the lock: a store of a load's add, sub, and, or or xor, folded.
    StoredReadModifyWrite,
    /// readModifyWriteInMemoryImmediate() without the lock: the same of an imm8.
    StoredReadModifyWriteImmediate,
    AtomicCompareExchange, ///< atomicCompareExchange(): lock cmpxchg.
    Fence,                 ///< Its form alone: mfence.
    LoadTableElement,      ///< loadRef().
    StoreTableElement,     ///< storeRef().
    TableSize,             ///< A table's size through its view.
    LoadDispatchType,      ///< A dispatch row's TypeId.
    TypeId,                ///< A module type's TypeId.
    RefNull,               ///< A null Ref's word.
    RefFunc,               ///< A function's Ref word, from its address.
    RefIsNull,             ///< Whether a Ref's kind is Null.
    LoadGlobal,            ///< A global's cell read.
    StoreGlobal,           ///< A global's cell written.
    LoadContext,           ///< A context value: the step countdown, memory 0's base or bound.
    TrapCountdown,         ///< The step countdown named to the trap sites after it (Writer::trapsStore()).
    CountdownPastEntry,    ///< The countdown less one, or 0: its copy, sub 1, cmovb back from it.
    InterruptFlagAddress,  ///< The interrupt flag's address, loaded from the execution state.
    StoreContext,          ///< The step countdown stored.
    Poll,                  ///< The Poll pseudo-instruction on a copy of the countdown and the flag's address.
    PollCountdown,         ///< The PollCountdown pseudo-instruction on a copy of the countdown.
    PollStored,            ///< The PollStored pseudo-instruction.
    EnterFrame,            ///< chargeFrame().
    LeaveFrame,            ///< releaseFrame().
    Call,                  ///< callDirect().
    CallIndirect,          ///< callIndirect(): call_indirect's and call_reference's.
    CallImport,            ///< callImport().
    CallStub,              ///< callStub().
    TailCall,         ///< tailCallDirect() or tailCallImport(): return_call, by its callee (P5b Decision D7).
    TailCallIndirect, ///< tailCallIndirect(): return_call_indirect's and return_call_reference's.
    CopyMemory,       ///< Pseudo::CopyMemory: memory.copy's checks inline, its stub out of line.
    SharedCopyMemory, ///< Pseudo::SharedCopyMemory: a shared memory.copy's checks and rep movsb inline.
    FillMemory, ///< Pseudo::FillMemory: memory.fill's checks and fill call inline, its stub out of line.
    SharedFillMemory, ///< Pseudo::SharedFillMemory: a shared memory.fill's, through the fill kernel.
    TrapIf,           ///< test, a trap on non-zero.
    CompareTrapIf,    ///< The folded comparison, a trap on its condition.
    Jump,             ///< jmp, its arguments the edge's.
    Branch,           ///< The Branch pseudo-instruction.
    CompareBranch,    ///< The CompareBranch pseudo-instruction on the folded comparison.
    Switch,           ///< The Switch pseudo-instruction.
    Return,           ///< The results to their registers or the result area; the Return pseudo-instruction.
    Trap,             ///< The Trap pseudo-instruction.
    /// caughtValue (P5b Decision D15): a landing pad's caught value, from its ExecutionState::hostScratch
    /// cell.
    CaughtValue,
    /// throw (P5b Decision D15): its payload to the host scratch, the Throw stub of its tag, then
    /// Pseudo::ThrowExit.
    Throw,
    /// throw_ref (P5b Decision D15): the ThrowReference stub of its exnref, then Pseudo::ThrowExit.
    ThrowReference,
    EntryPoll,   ///< The FunctionEntry poll, run by the prologue: the Entry pseudo-instruction's.
    EntryCharge, ///< The frame's charge, run by the prologue: the Entry pseudo-instruction's.
    // Garbage collection (P20b; LoweringAggregates.cpp), from HeapBase to ConvertView one group.
    HeapBase,    ///< heapBase: the GC heap view's base, and its start and bound for the accesses of it.
    LoadField,   ///< loadField: an object's heap-bound check (D12), then the field's load.
    StoreField,  ///< storeField: an object's heap-bound check (D12), then the field's store.
    ArrayLength, ///< arrayLength: the header's heap-bound check, then the length's load.
    TestCast,    ///< testCast: a kind mask, or the supertype display of the header's TypeId (D11).
    /// allocateStruct and allocateArray: the operands to the host scratch, then the AllocateObject stub.
    AllocateObject,
    /// reserveObject: the inline allocation's bump, its room, steps and interrupt tested without a branch.
    ReserveObject,
    BulkArray, ///< bulkArray: the operands to the host scratch, then the BulkArray stub.
    /// copyArrayInline: both arrays' checks without a branch (checkArrayCopy()), then the CopyElements stub.
    CopyArrayInline,
    RefEq,       ///< ref.eq: both words compared but for their views' bytes.
    RefI31,      ///< ref.i31: the low 31 bits shifted into the address, the I31 kind beside them.
    I31Get,      ///< i31.get: the address shifted down, sign-extended from bit 30 for i31.get_s.
    ConvertView, ///< convertView: the word's view byte rewritten, a null's to its hierarchy's bottom.
    /// An operation x86-64 does not lower: selection refuses it UnsupportedFeature, naming the feature its
    /// parameter holds, before anything of it is emitted. No row is one today (the tail-call terminators'
    /// were, until P5b Task 6 lowered them); checkModule() refuses such a feature's modules first, so only a
    /// selection that skipped it would meet one.
    Unlowered,
    /// A row written as steps (StepRows.def): its parameter is the StepRowId, emitSteps() interprets it.
    Steps,
    /// A runtime stub's call as data (StubRows.def, #528's E6): its parameter is the StubRowId, whose words
    /// the selector passes to callStub().
    StubCall,
};

/// The lowering sequences a Sequence row emits.
enum class Sequence : uint8_t
{
    FloatMin,           ///< floatMin().
    FloatMax,           ///< floatMax().
    FloatAbs,           ///< floatSign(Abs).
    FloatNeg,           ///< floatSign(Neg).
    FloatCopysign,      ///< floatSign(Copysign).
    TruncateChecked,    ///< truncateChecked() of the operation's TruncationTable row.
    TruncateSaturating, ///< truncateSaturating() of the operation's TruncationTable row.
    ConvertU32,         ///< convertU32().
    ConvertU64,         ///< convertU64ToF32() or convertU64ToF64().
    CanonicalizeNan,    ///< canonicalizeNan().
};

/// The last Sequence enumerator.
inline constexpr auto LastSequence = Sequence::CanonicalizeNan;

/// The order a FloatCompare row compares its operands in.
enum class OperandOrder : uint8_t
{
    InOrder, ///< ucomis a, b.
    Swapped, ///< ucomis b, a: lt and le as gt and ge.
};

/// The Emitter column: what interprets a row, and the data it is given.
struct Emission
{
    EmitterKind kind = EmitterKind::Nothing;           ///< The emitter.
    Mnemonic form = Mnemonic::Ud2;                     ///< Its main instruction form.
    Mnemonic alternate = Mnemonic::Ud2;                ///< A second form: an imm8 variant.
    ConditionCode condition = ConditionCode::Overflow; ///< A comparison's condition.
    /// A Sequence, a VectorSequence, an OperandOrder, a RoundingMode, a StepRowId or a
    /// FloatRoundOperation: 16 bits wide, as VectorSequence is (P5b Task 21's integer sequences took it past
    /// 256).
    uint16_t parameter = 0;
    VectorEncoding encoding = VectorEncoding::Legacy; ///< A vector sequence's: legacy SSE, or VEX under AVX.

    /// Whether both emit alike.
    [[nodiscard]] constexpr bool operator==(Emission const&) const noexcept = default;
};

/// The spelling of Selection.def's Emitter column.
namespace emitters
{
    using enum Mnemonic;
    // Once here rather than in each row's emitter, whose using-directive of this namespace reaches it: a
    // using-enum declaration of every row's would repeat each enumerator's shadow once per row.
    using enum VectorSequence;

    /// Nothing at all.
    constexpr Emission nothing() noexcept
    {
        return Emission { .kind = EmitterKind::Nothing };
    }

    /// An emitter of @p kind with nothing but its kind.
    constexpr Emission special(EmitterKind kind) noexcept
    {
        return Emission { .kind = kind };
    }

    /// An emitter of @p kind with the form @p form.
    constexpr Emission of(EmitterKind kind, Mnemonic form) noexcept
    {
        return Emission { .kind = kind, .form = form };
    }

    /// FloatCompare of @p form on @p condition, the operands in @p order.
    constexpr Emission floatCompare(Mnemonic form, ConditionCode condition, OperandOrder order) noexcept
    {
        return Emission { .kind = EmitterKind::FloatCompare,
                          .form = form,
                          .condition = condition,
                          .parameter = static_cast<uint8_t>(order) };
    }

    /// Rounding of @p form in @p mode.
    constexpr Emission rounding(Mnemonic form, RoundingMode mode) noexcept
    {
        return Emission { .kind = EmitterKind::Rounding,
                          .form = form,
                          .parameter = static_cast<uint8_t>(mode) };
    }

    /// RoundingStub of @p operation.
    constexpr Emission roundingStub(FloatRoundOperation operation) noexcept
    {
        return Emission { .kind = EmitterKind::RoundingStub, .parameter = static_cast<uint8_t>(operation) };
    }

    /// Unlowered: a refusal naming @p feature.
    constexpr Emission unlowered(Feature feature) noexcept
    {
        return Emission { .kind = EmitterKind::Unlowered, .parameter = std::to_underlying(feature) };
    }

    /// The stub call of StubRows.def's row @p row.
    constexpr Emission stubCall(StubRowId row) noexcept
    {
        return Emission { .kind = EmitterKind::StubCall, .parameter = std::to_underlying(row) };
    }

    /// The steps of StepRows.def's row @p row.
    constexpr Emission steps(StepRowId row) noexcept
    {
        return Emission { .kind = EmitterKind::Steps, .parameter = std::to_underlying(row) };
    }

    /// The steps of StepRows.def's row @p row, whose rowForm() steps are @p form.
    constexpr Emission steps(StepRowId row, Mnemonic form) noexcept
    {
        return Emission { .kind = EmitterKind::Steps, .form = form, .parameter = std::to_underlying(row) };
    }

    /// The steps of StepRows.def's row @p row, whose rowForm() steps are @p form and rowAlternate() ones
    /// @p alternate.
    constexpr Emission steps(StepRowId row, Mnemonic form, Mnemonic alternate) noexcept
    {
        return Emission { .kind = EmitterKind::Steps,
                          .form = form,
                          .alternate = alternate,
                          .parameter = std::to_underlying(row) };
    }

    /// The steps of StepRows.def's row @p row, whose rowForm() steps are @p form and whose rowCondition()
    /// is @p condition.
    constexpr Emission steps(StepRowId row, Mnemonic form, ConditionCode condition) noexcept
    {
        return Emission { .kind = EmitterKind::Steps,
                          .form = form,
                          .condition = condition,
                          .parameter = std::to_underlying(row) };
    }

    /// The steps of StepRows.def's row @p row, with the forms @p form and @p alternate and the condition
    /// @p condition.
    constexpr Emission steps(StepRowId row,
                             Mnemonic form,
                             Mnemonic alternate,
                             ConditionCode condition) noexcept
    {
        return Emission { .kind = EmitterKind::Steps,
                          .form = form,
                          .alternate = alternate,
                          .condition = condition,
                          .parameter = std::to_underlying(row) };
    }

    /// The lowering sequence @p sequence.
    constexpr Emission sequence(Sequence sequence) noexcept
    {
        return Emission { .kind = EmitterKind::Sequence, .parameter = std::to_underlying(sequence) };
    }

    /// The vector sequence @p sequence, in legacy SSE.
    constexpr Emission vectorSequence(VectorSequence sequence) noexcept
    {
        return Emission { .kind = EmitterKind::VectorSequence, .parameter = std::to_underlying(sequence) };
    }

    /// The vector sequence @p sequence, every step its VEX form (D10: an AVX row's).
    constexpr Emission vexSequence(VectorSequence sequence) noexcept
    {
        return Emission { .kind = EmitterKind::VectorSequence,
                          .parameter = std::to_underlying(sequence),
                          .encoding = VectorEncoding::Vex };
    }

    /// The vector sequence @p sequence in the Evex encoding (D23: an AVX-512 row's; VectorEncoding::Evex).
    constexpr Emission evexSequence(VectorSequence sequence) noexcept
    {
        return Emission {
            .kind = EmitterKind::VectorSequence,
            .parameter = std::to_underlying(sequence),
            .encoding = VectorEncoding::Evex,
        };
    }

    /// canonicalizeNanVector in @p encoding.
    constexpr Emission canonicalizeNanVector(VectorEncoding encoding) noexcept
    {
        return Emission { .kind = EmitterKind::CanonicalizeNanVector, .encoding = encoding };
    }

    /// VectorChoice at @p tier.
    constexpr Emission vectorChoice(VectorTier tier) noexcept
    {
        return Emission { .kind = EmitterKind::VectorChoice, .parameter = std::to_underlying(tier) };
    }

    /// FusedMultiplyAddStub of @p operation.
    constexpr Emission fusedMultiplyAddStub(FusedMultiplyAddOperation operation) noexcept
    {
        return Emission { .kind = EmitterKind::FusedMultiplyAddStub,
                          .parameter = std::to_underlying(operation) };
    }
} // namespace emitters

/// The Requires column's spelling: the CPU features a row needs, Baseline for none.
namespace requirements
{
    inline constexpr auto Baseline = machine::CpuFeatures {};                               ///< Every x86-64.
    inline constexpr auto Ssse3 = machine::CpuFeatures {}.with(machine::CpuFeature::Ssse3); ///< SSSE3.
    inline constexpr auto Sse41 = machine::CpuFeatures {}.with(machine::CpuFeature::Sse41); ///< SSE4.1.
    /// SSE4.1 and SSSE3, which every CPU of SSE4.1 has: a VectorTier::Sse41 row's (its tier's rows below it).
    inline constexpr auto Sse41Tier = Ssse3.with(machine::CpuFeature::Sse41);
    inline constexpr auto Avx = machine::CpuFeatures {}.with(machine::CpuFeature::Avx);     ///< AVX: VEX.
    inline constexpr auto Sse42 = machine::CpuFeatures {}.with(machine::CpuFeature::Sse42); ///< SSE4.2.
    inline constexpr auto AvxSsse3 = Avx.with(machine::CpuFeature::Ssse3); ///< VEX of an SSSE3 row.
    inline constexpr auto AvxSse41 = Avx.with(machine::CpuFeature::Sse41); ///< VEX of an SSE4.1 row.
    inline constexpr auto AvxSse42 = Avx.with(machine::CpuFeature::Sse42); ///< VEX of an SSE4.2 row.
    inline constexpr auto Avx2 = Avx.with(machine::CpuFeature::Avx2);      ///< AVX2, and AVX it implies.
    inline constexpr auto Fma = Avx.with(machine::CpuFeature::Fma);        ///< FMA3, VEX's: and AVX.
    inline constexpr auto Popcnt = machine::CpuFeatures {}.with(machine::CpuFeature::Popcnt); ///< POPCNT.
    inline constexpr auto Lzcnt = machine::CpuFeatures {}.with(machine::CpuFeature::Lzcnt);   ///< LZCNT.
    inline constexpr auto Bmi1 = machine::CpuFeatures {}.with(machine::CpuFeature::Bmi1);     ///< BMI1.
    inline constexpr auto Bmi2 = machine::CpuFeatures {}.with(machine::CpuFeature::Bmi2);     ///< BMI2.
    /// AVX-512 F and VL: EVEX on XMM, what every AVX-512 row needs (D23).
    inline constexpr auto Avx512 =
        machine::CpuFeatures {}.with(machine::CpuFeature::Avx512F).with(machine::CpuFeature::Avx512Vl);
    inline constexpr auto Avx512Dq = Avx512.with(machine::CpuFeature::Avx512Dq);         ///< And DQ.
    inline constexpr auto Avx512Bitalg = Avx512.with(machine::CpuFeature::Avx512Bitalg); ///< And BITALG.
    inline constexpr auto Avx512Bw = Avx512.with(machine::CpuFeature::Avx512Bw);         ///< And BW.
    inline constexpr auto Avx512Vnni = Avx512.with(machine::CpuFeature::Avx512Vnni);     ///< And VNNI.
    /// AVX-VNNI: VEX's vpdpwssd and vpdpbusd, and AVX, which the rest of its rows' VEX sequences need (D23).
    inline constexpr auto AvxVnni = Avx.with(machine::CpuFeature::AvxVnni);
    /// GFNI and AVX: gf2p8affineqb's VEX form, and with AVX-512 VL (D23's encoding) its EVEX one (D29).
    inline constexpr auto AvxGfni = Avx.with(machine::CpuFeature::Gfni);
} // namespace requirements

/// A row of the selection table: one enumerator per row of Selection.def, in its order.
enum class SelectionRowId : uint16_t
{
#define ISOLINE_SELECTION(name, root, pattern, requirement, cost, emitter) name,
#include <isoline/compiler/x86_64/Selection.def>
#undef ISOLINE_SELECTION
};

/// One row of the selection table.
struct SelectionRow
{
    SelectionRowId row;               ///< The row; equal to its index.
    std::string_view name;            ///< Its name.
    intermediate::Operation root;     ///< The operation it selects.
    Pattern pattern;                  ///< What it asks of the operands.
    machine::CpuFeatures requirement; ///< The CPU features it needs, all of them; none for every x86-64.
    uint8_t cost;                     ///< The instructions it emits, about: the statistics'.
    Emission emitter;                 ///< What emits it.
};

/// Every selection row, in Selection.def's order.
inline constexpr auto SelectionTable = std::to_array<SelectionRow>({
#define ISOLINE_SELECTION(rowName, rowRoot, rowPattern, rowRequires, rowCost, rowEmitter) \
    SelectionRow { .row = SelectionRowId::rowName,                                        \
                   .name = #rowName,                                                      \
                   .root = intermediate::Operation::rowRoot,                              \
                   .pattern = Pattern::rowPattern,                                        \
                   .requirement = requirements::rowRequires,                              \
                   .cost = (rowCost),                                                     \
                   .emitter = [] {                                                        \
                       using namespace emitters;                                          \
                       using enum EmitterKind;                                            \
                       using enum ConditionCode;                                          \
                       using enum x86_64::Sequence;                                       \
                       using enum OperandOrder;                                           \
                       using enum RoundingMode;                                           \
                       using enum FloatRoundOperation;                                    \
                       using enum VectorEncoding;                                         \
                       using enum VectorTier;                                             \
                       using enum FusedMultiplyAddOperation;                              \
                       return rowEmitter;                                                 \
                   }() },
#include <isoline/compiler/x86_64/Selection.def>
#undef ISOLINE_SELECTION
});

/// How many selection rows there are.
inline constexpr auto SelectionRowCount = SelectionTable.size();

/// The last SelectionRowId enumerator, as SelectionTable counts them. C++23 cannot tell it from the enum's
/// last enumerator, as both come from Selection.def; a reflection check compares the two.
inline constexpr auto LastSelectionRowId = static_cast<SelectionRowId>(SelectionRowCount - 1);

/// Where an operation's rows lie in SelectionTable: [begin, end).
struct RowRange
{
    uint16_t begin = 0; ///< Its first row.
    uint16_t end = 0;   ///< One past its last.
};

/// Per Operation, its rows.
inline constexpr auto RowsByOperation = [] {
    auto ranges = std::array<RowRange, intermediate::OperationCount> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, SelectionTable.size()))
    {
        auto& range = ranges[static_cast<std::size_t>(SelectionTable[index].root)];
        if (range.begin == range.end)
            range.begin = static_cast<uint16_t>(index);
        range.end = static_cast<uint16_t>(index + 1);
    }
    return ranges;
}();

/// Whether @p table is in order: one row per enumerator at its index; rows grouped by root operation in
/// Operation order; and every operation with rows, the last its baseline: needing no feature, matching Any.
/// @param table The rows; SelectionTable by default.
/// @param ranges Per operation, its rows in @p table; RowsByOperation by default.
[[nodiscard]] constexpr bool isSelectionTableComplete(
    std::span<SelectionRow const> table = SelectionTable,
    std::span<RowRange const> ranges = RowsByOperation) noexcept
{
    auto index = std::size_t { 0 };
    auto previous = std::size_t { 0 };
    for (auto const& row: table)
    {
        auto const root = static_cast<std::size_t>(row.root);
        if (static_cast<std::size_t>(row.row) != index++ || root < previous)
            return false;
        previous = root;
    }
    for (auto const& range: ranges)
    {
        if (range.begin == range.end)
            return false;
        auto const& baseline = table[range.end - 1];
        if (baseline.requirement != machine::CpuFeatures {} || baseline.pattern != Pattern::Any)
            return false;
    }
    return true;
}

static_assert(
    isSelectionTableComplete(),
    "SelectionTable must hold its rows in Operation order, every operation's last row its baseline");

/// Whether every vector sequence row of @p table is emitted in an encoding its sequence allows and its
/// features run: a sequence in at least its minimumEncodingOf(), and an Evex row requiring AVX-512 F and VL
/// (D23); a VEX one requiring AVX (D10). A VectorChoice row's sequences (VectorChoiceTable's of its operation
/// at its tier or below) are emitted in the function's encoding, which its features make at least
/// vectorEncodingFor() of its requirement.
[[nodiscard]] constexpr bool areVectorEncodingsRequired(
    std::span<SelectionRow const> table = SelectionTable) noexcept
{
    return std::ranges::all_of(table, [](SelectionRow const& row) {
        if (row.emitter.kind == EmitterKind::VectorChoice)
            return std::ranges::all_of(VectorChoiceTable, [&](VectorChoiceRow const& choice) {
                return choice.operation != row.root || std::to_underlying(choice.tier) > row.emitter.parameter
                       || isEmittableIn(vectorSequenceRow(choice.sequence),
                                        vectorEncodingFor(row.requirement));
            });
        if (row.emitter.kind != EmitterKind::VectorSequence)
            return true;
        auto const& sequence = vectorSequenceRow(static_cast<VectorSequence>(row.emitter.parameter));
        if (!isEmittableIn(sequence, row.emitter.encoding))
            return false;
        switch (row.emitter.encoding)
        {
            case VectorEncoding::Legacy: return true;
            case VectorEncoding::Vex: return row.requirement.containsAll(requirements::Avx);
            case VectorEncoding::Evex: break;
        }
        return row.requirement.containsAll(requirements::Avx512);
    });
}

static_assert(
    areVectorEncodingsRequired(),
    "a vector sequence row must be emitted in an encoding its sequence allows and its features run");

/// Whether @p pattern is a fusion's (P5b Decision D23): one whose row's vector sequence reads the pattern's
/// operands as Op0–Op2 and its computed immediate as Fused.
[[nodiscard]] constexpr bool isFusionPattern(Pattern pattern) noexcept
{
    return pattern == Pattern::BitwiseTree3 || pattern == Pattern::RotateWordsByConstant
           || pattern == Pattern::RotateQuadwordsByConstant || pattern == Pattern::DotAccumulate;
}

/// Whether every fusion row of @p table is a vector sequence of a VEX or an EVEX encoding (AVX-VNNI's
/// dot-accumulate is VEX's, D23's other fusions EVEX's), and every vector sequence reading Fused a fusion
/// row's: only a fusion pattern gives a sequence its operands and immediate.
[[nodiscard]] constexpr bool areFusionRowsSequenced(
    std::span<SelectionRow const> table = SelectionTable) noexcept
{
    return std::ranges::all_of(table, [](SelectionRow const& row) {
        auto const isSequence = row.emitter.kind == EmitterKind::VectorSequence;
        if (isFusionPattern(row.pattern))
            return isSequence && row.emitter.encoding != VectorEncoding::Legacy;
        if (!isSequence)
            return true;
        auto const& sequence = vectorSequenceRow(static_cast<VectorSequence>(row.emitter.parameter));
        return std::ranges::none_of(
            std::span { sequence.steps.data(), sequence.count }, [](auto const& step) {
                return std::ranges::contains(std::span { step.operands.data(), step.count },
                                             SequenceSlot::Fused,
                                             &SequenceOperand::slot);
            });
    });
}

static_assert(
    areFusionRowsSequenced(),
    "a fusion pattern's row must be a Vex or Evex vector sequence, and only such a row may read Fused");

/// How often each row was selected, by one selector.
struct SelectionStatistics
{
    std::array<uint64_t, SelectionRowCount> hits {}; ///< Per row, its selections.

    /// How often @p row was selected.
    [[nodiscard]] uint64_t hitsOf(SelectionRowId row) const noexcept
    {
        return hits[static_cast<std::size_t>(row)];
    }
};

/// The instruction selector for one target description: selects functions one at a time, counting the rows it
/// selects. Configured at construction; not shared between threads (its statistics are its own).
class Selector
{
  public:
    /// A selector generating code for @p features under @p conventions, by @p table's rows.
    /// @param features The CPU features rows may require.
    /// @param conventions The calls' conventions.
    /// @param table The rows: SelectionTable, which X64Target passes, or a table of its shape that
    ///              testing::TableTarget owns and checks once (isSelectionTableShaped()). Referenced, so it
    ///              must outlive the selector.
    Selector(machine::CpuFeatures features,
             CallConventions conventions,
             std::span<SelectionRow const> table) noexcept:
        _features { features }, _conventions { conventions }, _table { table }
    {
    }

    /// Selects @p function.
    /// @param function A verified, optimized function.
    /// @param context The compile's context: its configuration (the Spectre guard), the module's imported
    ///                functions, the cancellation and the arena.
    /// @return The machine function, its critical edges split; or Cancelled.
    [[nodiscard]] std::expected<machine::MachineFunction, CompileError> select(
        intermediate::Function const& function, machine::SelectionContext const& context);

    /// The rows selected so far.
    [[nodiscard]] SelectionStatistics const& statistics() const noexcept { return _statistics; }

  private:
    machine::CpuFeatures _features;
    CallConventions _conventions;
    std::span<SelectionRow const> _table;
    SelectionStatistics _statistics {};
};

/// The name of @p row.
[[nodiscard]] constexpr std::string_view nameOf(SelectionRowId row) noexcept
{
    return SelectionTable[static_cast<std::size_t>(row)].name;
}

} // namespace isoline::compiler::x86_64
