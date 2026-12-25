// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64 instruction selection, driven by one table: Selection.def's rows, each {name, root operation,
// pattern, requires, cost, emitter}, grouped by root operation in Operation order and tried in table order
// (P5 Decision "Instruction selection: table-driven maximal munch", P6 Decision "Instruction selection"). A
// row applies when the target has every CPU feature it requires and its pattern matches the instruction's
// operands; its emitter is data: an EmitterKind and the forms, condition and parameter it is given,
// interpreted by the selector, so that rows of one shape (every three-register operation, every comparison)
// share one emitter. Every operation with rows has a baseline row (no feature, pattern Any) last among them,
// which every other row falls back to.
//
// The table was built task by task (P6 Task 8 ruling, Tasks 8 to 11), through a table of the operations
// still pending; Task 11 emptied it, and every operation now has its rows (isSelectionTableComplete()).
//
// Selection walks each block bottom-up to decide what each instruction folds: a single-use comparison into
// its branch or select; a single-use shift by a constant into its user's shifted-register operand; a
// single-use multiply into its user's madd or msub; a constant into an immediate. Every folded instruction is
// Pure, so it moves to its user unchanged in meaning (P5 Decision "Effects are a column"). A load or store
// addresses an unclamped checkMemory of offset 0 itself ([base, index], RegisterOffsetAccess): the check is
// still emitted where it stands, with its trap, and only the address moves. It then emits each block
// top-down, in reverse postorder so that every value is defined before it is read, splitting critical edges
// as it goes (R6): no block is added after selection. Constants are synthesized (synthesizeConstant(),
// Pseudo::MoveConstant), and a constant shift amount is masked to its width before it folds, as Wasm masks
// it.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/arm64/AtomicInstructions.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/ShufflePatterns.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/arm64/StubRows.hpp>
#include <isoline/compiler/arm64/VectorSequences.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::arm64
{

/// What a row asks of its root instruction's operands beyond their types: the Pattern column.
enum class Pattern : uint8_t
{
    Any,                    ///< Nothing: every operand in a register.
    RhsArithmeticImmediate, ///< The second operand a constant add/sub takes: imm12, imm12 << 12, or negated.
    RhsLogicalImmediate,    ///< The second operand a constant a logical instruction's bit mask encodes.
    RhsShiftImmediate,      ///< The second operand a constant shift amount, masked to the width.
    RhsNonZeroConstant,     ///< The second operand a nonzero constant: a divisor that cannot trap.
    RhsShiftedRegister,     ///< An operand a single-use shift by a constant, in the block: the second, or the
                            ///< first of a commuting root; a rotate only into and, or and xor
                            ///< (ShiftedRegisterRootTable).
    MultiplyAccumulate,     ///< An operand a single-use integer mul, in the block: madd or msub.
    BitTestIntoBranch,      ///< A branch on a single-bit and, or its comparison with zero: tbz or tbnz.
    ZeroTestIntoBranch,     ///< A branch on an integer eq or ne with zero, or an eqz: cbz or cbnz.
    CompareIntoBranch,      ///< A branch on an integer comparison of one use, in the block: cmp and b.cond.
    FloatCompareIntoBranch, ///< A branch on a float comparison of one use, in the block: fcmp and b.cond.
    CompareIntoSelect,      ///< A select on a comparison of one use, in the block: cmp or fcmp, and csel.
    /// The function's entry: the FunctionEntry poll first in the entry block, or the frame's charge first or
    /// right after it, which the prologue runs (Pseudo::Entry).
    FunctionEntry,
    /// A load's or store's address a checkMemory of offset 0 and one use, in the block, leaves to it under
    /// SpectreGuard::Disabled: [base, index], uxtw for a 32-bit memory.
    RegisterOffsetAccess,
    /// A load's or store's address a guard-page guard (checkMemoryIndex, clampAddress, unguardedAddress)
    /// gives it: register-offset, unscaled or scaled by its offset.
    GuardPageAccess,
    /// The operand an I32 one of AlwaysWWrittenI32Operations defines: a W register's write, which zeroes the
    /// upper half. Not any I32: AAPCS64 leaves an I32 argument's upper half unspecified.
    ZeroExtendedI32Operand,
    /// An i8x16.shuffle whose read lanes are all of one Shuffle's result, of no other use, earlier in the
    /// block: the two composed into one shuffle of that Shuffle's operands.
    ShuffleOfShuffle,
    /// A function whose frame is only checked (intermediate::FrameAccounting::CheckedOnly): its leaveFrame
    /// gives back nothing.
    CheckedOnlyFrame,
    /// A 128-bit add's or sub's second high half (its fourth operand) a constant 0: adc or sbc of xzr, as a
    /// 64-bit addend widened is.
    ZeroSecondHigh,
    /// A leaveFrame right before a tail call: the release is the callee's tail entry's to make, together with
    /// its own charge (Pseudo::TailCallDirect's and Pseudo::TailCallDispatched's pending release), or,
    /// through a row without one, the tail call's own.
    IntoTailCall,
    /// A float vector product with an operand a single-use splat of a scalar, in the block
    /// (SplatOperandTable): the product by lane 0 of the scalar's register.
    SplatOperand,
    /// A conversion of the low half whose operand is a single-use shuffle, in the block, that moves an
    /// operand's high doubleword down: the high half converted (HighHalf).
    HighHalfOperand,
    /// An i32.wrap_i64's operand known below 2^32 (intermediate::knownBitsOf(): a shift right by 32 or
    /// more, a mask, a zero extension): its register already holds the I32, its upper half zero.
    NarrowI64Operand,
};

/// The last Pattern enumerator.
inline constexpr auto LastPattern = Pattern::NarrowI64Operand;

/// The most nodes a pattern's guarantee builds: a logical immediate's, which counts a 64-bit value's bits.
inline constexpr auto PatternGuaranteeNodes = std::size_t { 320 };

/// What a pattern guarantees of the operands of an instruction it matches (#536), as a 1-bit meaning:
/// variable k is operand k's value, as the operation's meaning reads it
/// (intermediate::operationVariableOf(k)).
using PatternGuarantee = machine::Meaning<PatternGuaranteeNodes>;

/// What @p pattern guarantees of the operands of an instruction it matches, as far as a meaning over their
/// values states it: RhsArithmeticImmediate's constant, sign-extended, or its negation, is a 12-bit
/// immediate, shifted by 12 or not; RhsLogicalImmediate's is a bit mask a logical instruction encodes,
/// nonzero, not all ones, and of a run of ones, rotated, in each element of 2, 4, …, the width bits that
/// repeats it; RhsNonZeroConstant's divisor is nonzero; ZeroSecondHigh's fourth operand is 0.
/// @param pattern The pattern.
/// @param type The instruction's type, the width its constant is read at.
/// @return The guarantee; none for a pattern that guarantees nothing of its operands' values.
[[nodiscard]] constexpr std::optional<PatternGuarantee> guaranteeOf(Pattern pattern, intermediate::Type type)
{
    namespace meaning = machine::meaning;
    auto build = machine::MeaningBuilder<PatternGuaranteeNodes> {};
    auto const width = type == intermediate::Type::I32 ? uint8_t { 32 } : uint8_t { 64 };
    auto const constant = [&](uint64_t value, uint8_t bits) {
        return build.constant(value, bits);
    };
    switch (pattern)
    {
        case Pattern::RhsArithmeticImmediate: {
            auto const value = meaning::signExtend(build.variable(1, width), 64);
            auto const isImmediate12 = [&](auto magnitude) {
                auto const unshifted = meaning::bitAnd(magnitude, constant(~uint64_t { 0xFFF }, 64));
                auto const shifted = meaning::bitAnd(magnitude, constant(~uint64_t { 0xFF'F000 }, 64));
                return meaning::bitOr(meaning::equal(unshifted, constant(0, 64)),
                                      meaning::equal(shifted, constant(0, 64)));
            };
            return build.finish(
                meaning::bitOr(isImmediate12(value), isImmediate12(meaning::sub(constant(0, 64), value))));
        }
        case Pattern::RhsLogicalImmediate: {
            // A value that repeats with period e has a run of ones in each element of e bits exactly where it
            // changes from bit to bit (rotated by one) twice per element, and not where it does more often.
            auto const value = build.variable(1, width);
            auto const changes =
                meaning::setBits(meaning::bitXor(value, meaning::rotr(value, constant(1, width))));
            auto encodes = constant(0, 1);
            for (auto const element:
                 std::array<uint8_t, 6> { 2, 4, 8, 16, 32, 64 }
                     | std::views::filter([width](uint8_t bits) { return bits <= width; }))
            {
                auto const repeats = meaning::equal(value, meaning::rotr(value, constant(element, width)));
                auto const oneRun = meaning::equal(changes, constant(2U * width / element, width));
                encodes = meaning::bitOr(encodes, meaning::bitAnd(repeats, oneRun));
            }
            return build.finish(encodes);
        }
        case Pattern::RhsNonZeroConstant: {
            auto const divisor = build.variable(1, width);
            return build.finish(meaning::bitNot(meaning::equal(divisor, constant(0, width))));
        }
        case Pattern::ZeroSecondHigh:
            return build.finish(meaning::equal(build.variable(3, 64), constant(0, 64)));
        default: return std::nullopt;
    }
}

/// The most nodes a shuffle pattern's guarantee builds: an insert of a byte's, which compares each lane.
inline constexpr auto ShuffleGuaranteeNodes = std::size_t { 224 };

/// What a shuffle pattern's row guarantees of a shuffle it matches (#537), as a 1-bit meaning: variable 0 is
/// its sixteen lane indices, index i in byte i (the shuffle's ShuffleLane immediates, as its meaning reads
/// them).
using ShuffleGuarantee = machine::Meaning<ShuffleGuaranteeNodes>;

/// What @p pattern's row (ShufflePatterns.def) guarantees of the lane indices of a shuffle it matches,
/// exactly: where it holds the row matches. A row of no parameter is one of its index vectors for the operand
/// orders (ShufflePatterns.hpp's generator); a dup's every lane its first, a whole lane; an ext's consecutive
/// indices; an insert's one operand's own indices but in exactly one lane, a whole lane of either operand;
/// tbl of one register's of one operand; tbl of two every shuffle.
/// @param pattern The row.
/// @return Its guarantee.
[[nodiscard]] constexpr ShuffleGuarantee shuffleGuaranteeOf(ShufflePattern pattern)
{
    namespace meaning = machine::meaning;
    auto const& row = ShufflePatternTable[std::to_underlying(pattern)];
    auto build = machine::MeaningBuilder<ShuffleGuaranteeNodes> {};
    auto const indices = build.variable(0, 128);
    auto const size = unsigned { row.laneBytes };
    switch (row.shape)
    {
        case ShuffleShape::Dup: {
            // Lane 0's indices copied to every lane: a multiplier of one 1 per lane, whose products stay in
            // their lanes.
            auto repeat = std::array<uint64_t, 2> {};
            for (auto const lane: std::views::iota(0U, 16U / size))
                repeat[(lane * size) / 8] |= uint64_t { 1 } << (8U * ((lane * size) % 8U));
            auto const first = meaning::bitAnd(
                indices,
                meaning::constant128(
                    build, size == 8 ? ~uint64_t { 0 } : (uint64_t { 1 } << (8U * size)) - 1U, 0));
            auto const copied = meaning::mul(first, meaning::constant128(build, repeat[0], repeat[1]));
            return build.finish(
                meaning::bitAnd(meaning::isWholeLanes(indices, size), meaning::equal(indices, copied)));
        }
        case ShuffleShape::Ext: return build.finish(meaning::isConsecutive(indices));
        case ShuffleShape::Insert: {
            auto holds = build.constant(0, 1);
            for (auto const operand: { uint8_t { 0 }, uint8_t { 1 } })
            {
                auto const own = meaning::bitOr(
                    meaning::byteRamp(build), meaning::everyByte(build, static_cast<uint8_t>(16U * operand)));
                auto const differs = meaning::gatheredLanes(
                    meaning::bitXor(indices, own), static_cast<uint8_t>(8U * size), [](auto lane) {
                        return meaning::bitNot(meaning::equal(lane, meaning::constantLike(lane, 0)));
                    });
                auto const one = meaning::constantLike(differs, 1);
                auto const exactlyOne = meaning::bitAnd(
                    meaning::bitNot(meaning::equal(differs, meaning::constantLike(differs, 0))),
                    meaning::equal(meaning::bitAnd(differs, meaning::sub(differs, one)),
                                   meaning::constantLike(differs, 0)));
                holds = meaning::bitOr(holds, exactlyOne);
            }
            return build.finish(meaning::bitAnd(holds, meaning::isWholeLanes(indices, size)));
        }
        case ShuffleShape::TableOne: return build.finish(meaning::isOneOperand(indices));
        case ShuffleShape::TableTwo: return build.finish(build.constant(1, 1));
        default: break;
    }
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

/// The I32 operations every row of which writes a W register (Selection.def), so that their result's
/// upper half is zero: Arm's rule that a write to a W register zeroes bits 63:32 of its X register. A memory
/// check of an index they define takes its register as the index zero-extended (isZeroExtendedI32()). Each
/// row: add (AddW, AddImmediateW, AddShiftedW, MaddW), sub (SubW, SubImmediateW, SubShiftedW, MsubW), mul
/// (MaddW), and, or and xor (their W register, shifted and logical-immediate forms), the shifts (LslvW,
/// AsrvW, LsrvW, UbfmW, SbfmW) and the rotates (RorvW, ExtrW). Arm64Selector.zeroExtendingOperations-
/// WriteOnlyWRegisters holds them to the table: a row of another width added to one of them fails it.
inline constexpr auto ZeroExtendingI32Operations = std::to_array<intermediate::Operation>({
    intermediate::Operation::I32Add,
    intermediate::Operation::I32Sub,
    intermediate::Operation::I32Mul,
    intermediate::Operation::I32And,
    intermediate::Operation::I32Or,
    intermediate::Operation::I32Xor,
    intermediate::Operation::I32Shl,
    intermediate::Operation::I32ShrS,
    intermediate::Operation::I32ShrU,
    intermediate::Operation::I32Rotl,
    intermediate::Operation::I32Rotr,
});

/// What interprets a row: the shape of the code it emits.
enum class EmitterKind : uint8_t
{
    Nothing,            ///< Emits nothing: a removed instruction.
    FloatConstant,      ///< A float constant of its type: floatConstant(), by FloatFormTable's forms.
    FloatCompare,       ///< fcmp (form), then cset of condition.
    Unary,              ///< One instruction of a Def and a Use (form): clz, Cssc's ctz and cnt.
    Binary,             ///< Three registers: form.
    TruncateChecked,    ///< NaN and the root's bounds trapped, then the truncating conversion (form).
    CopySign,           ///< The magnitude's and the sign's bits through General registers: copySign().
    CanonicalizeNan,    ///< A NaN replaced by the canonical NaN of its width: canonicalizeNan().
    LoadContext,        ///< A context value: the step countdown, memory 0's base or bound.
    StoreContext,       ///< The step countdown stored.
    TrapCountdown,      ///< The step countdown stored for the block's trap sites after it: on arm64, before
                        ///< them, as StoreContext does, rather than on each one's trap path as x86-64 does.
    CountdownPastEntry, ///< The countdown less one, or 0: subs #1, then csel hs of it and the countdown.
    /// The interrupt flag's address, loaded from the execution state.
    InterruptFlagAddress,
    Poll,             ///< Pseudo::Poll on the countdown's copy, which it defines, and the flag's address.
    PollCountdown,    ///< Pseudo::PollCountdown on the countdown's copy, which it defines.
    PollStored,       ///< Pseudo::PollStored.
    EntryPoll,        ///< The FunctionEntry poll, run by the prologue: Pseudo::Entry's.
    EnterFrame,       ///< The call depth, then the stack values, each trapping CallStackExhausted.
    EntryCharge,      ///< The frame's charge, run by the prologue: Pseudo::Entry's.
    LeaveFrame,       ///< The depth and the stack values given back.
    Call,             ///< A direct call (Pseudo::CallDirect).
    CallImport,       ///< A call of an import through its dispatch row (Pseudo::CallDispatched).
    CallStub,         ///< A runtime stub under the host convention (Pseudo::CallStub), its status tested.
    TrapIf,           ///< A comparison of the condition with #0, then Pseudo::TrapIf on ne.
    Load,             ///< A load of LoadFormTable's form, addressed as the parameter (an AccessAddress) says.
    Store,            ///< A store of StoreFormTable's form, addressed as the parameter says.
    MemoryBase,       ///< A memory's base through the instance's views.
    MemoryBound,      ///< A memory's size in bytes through the instance's views.
    LoadTableElement, ///< loadRef().
    StoreTableElement, ///< storeRef().
    TableSize,         ///< A table's size through its view.
    LoadDispatchType,  ///< A dispatch row's TypeId.
    TypeId,            ///< A module type's TypeId.
    RefNull,           ///< A null Ref's word.
    RefFunc,           ///< A function's Ref word, from its address.
    RefIsNull,         ///< Whether a Ref's kind is Null: tst of its kind byte, cset eq.
    LoadGlobal,        ///< A global's cell read.
    StoreGlobal,       ///< A global's cell written.
    CallIndirect,      ///< A call through loadTableRow's or checkFunctionReference's row
                       ///< (Pseudo::CallDispatched).
    AtomicLoad,        ///< atomicLoad(): ldar.
    AtomicStore,       ///< atomicStore(): stlr.
    /// atomicReadModifyWrite() by the parameter's AtomicInstructions: an LSE form, or the LL/SC loop.
    AtomicReadModifyWrite,
    /// atomicCompareExchange() by the parameter's AtomicInstructions: casal, or the LL/SC loop.
    AtomicCompareExchange,
    Fence,            ///< dmb ish (form).
    SharedMemorySize, ///< A shared memory's length, ldar of its view's bytes.
    /// caughtValue (P5b Decision D15): a landing pad's caught value, from its ExecutionState::hostScratch
    /// cell.
    CaughtValue,
    SwappedBinary, ///< Three registers, the operands exchanged: form (cmgt b, a for a.lt_s).
    /// The other operand and lane 0 of the folded splat's scalar (SplatOperand): form (fmul by element).
    ByLaneZero,
    /// The folded shuffle's source's high half widened (form: ushll2, sshll2), then converted (alternate)
    /// (HighHalfOperand).
    HighHalf,
    /// A vector shift by a constant count (RhsShiftImmediate): form (shl, sshr or ushr) by the count masked
    /// to the lane's bits, the parameter; a count of 0 the alternate (shl #0, a copy), as sshr and ushr
    /// encode 1 … lane bits alone.
    VectorShiftImmediate,
    /// A vector sequence (VectorSequences.def), the parameter its VectorSequence.
    VectorSequence,
    /// A row as steps (StepRows.def), the parameter its StepRowId: the step interpreter's
    /// (StepInterpreter.hpp).
    Steps,
    /// canonicalizeNanVector of the lane type its immediate names: the CanonicalizeNanSingles or
    /// CanonicalizeNanDoubles sequence.
    CanonicalizeNanVector,
    VectorLoad,  ///< loadVector by its VectorLoad: ldur q, s or d, ld1r of its address, or ldur d and an
                 ///< extension.
    LaneLoad,    ///< loadLane: the vector copied, then ld1 of one lane at the address.
    LaneStore,   ///< storeLane: st1 of one lane at the address.
    ExtractLane, ///< extractLane: umov, smov, or mov of a float lane, by its size, extension and type.
    ReplaceLane, ///< replaceLane: the vector copied, then ins of the scalar into its lane.
    Shuffle,     ///< i8x16.shuffle by ShufflePatternTable's cheapest match (P5b Decision D12).
    /// v128.const: a vector modified immediate (movi, mvni, fmov) where both halves are one it writes (P5b
    /// Decision D11), else Pseudo::LoadVectorConstant from the module's pool.
    VectorConstant,
    // Garbage collection (P20b Task 24; LoweringAggregates.cpp), from HeapBase to ConvertView one group.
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
    RefI31,      ///< ref.i31: the low 31 bits moved into the address, the I31 kind beside them.
    I31Get,      ///< i31.get: the address shifted down, sign-extended from bit 30 for i31.get_s.
    ConvertView, ///< convertView: the word's view byte rewritten, a null's to its hierarchy's bottom.
    // The control group, which starts here, branches; every kind before it computes a value.
    Jump,           ///< b (form), its arguments the edge's.
    Branch,         ///< cbnz (form) of the condition to the first target, b to the second.
    BitTestBranch,  ///< tbnz or tbz of the folded bit, b to the second target.
    ZeroTestBranch, ///< cbz or cbnz of the folded comparison's operand, b to the second target.
    CompareBranch,  ///< The folded comparison's flags, b.cond to the first target, b to the second.
    Switch,         ///< Pseudo::Switch: the clamped index through a jump table of count + 1 entries.
    Return,         ///< The results to their registers or the result area, then Pseudo::Return.
    Trap,           ///< Pseudo::Trap of its code.
    /// A return_call (P5b Decision D7): of a function of the module, Pseudo::TailCallDirect; of an import,
    /// Pseudo::TailCallDispatched through the import's dispatch row.
    TailCall,
    /// A return_call_indirect or return_call_ref through loadTableRow's or checkFunctionReference's row:
    /// Pseudo::TailCallDispatched.
    TailCallIndirect,
    /// throw (P5b Decision D15): its payload to the host scratch, the Throw stub of its tag, then
    /// Pseudo::ThrowExit.
    Throw,
    /// throw_ref (P5b Decision D15): the ThrowReference stub of its exnref, then Pseudo::ThrowExit.
    ThrowReference,
    /// An operation arm64 does not lower: selection refuses it UnsupportedFeature, naming the feature its
    /// parameter holds, before anything of it is emitted. No row has it since P20b Task 24 lowered garbage
    /// collection; checkModule() refuses a module of an operation no target lowers first, so only a
    /// selection that skipped it would meet one.
    Unlowered,
    /// A runtime stub's call as data (StubRows.def, #528's E6): its parameter is the StubRowId, whose words
    /// the selector passes to the stub as CallStub's.
    StubCall,
};

/// How a Load or Store row addresses memory: its parameter.
enum class AccessAddress : uint8_t
{
    Unscaled,       ///< [pointer, #−bias]: ldur, stur.
    RegisterOffset, ///< [base, index]: the address an unclamped checkMemory of offset 0 left to it.
    /// A guard-page address's (IndexedAddress): the form its offset takes (indexedAccess()), which no row
    /// can know, since a guard-page address is no value of the IR but the guard's address, its offset the
    /// guard's.
    GuardPage,
};

/// The Emitter column: what interprets a row, and the data it is given.
struct Emission
{
    EmitterKind kind = EmitterKind::Nothing; ///< The emitter.
    Mnemonic form = Mnemonic::Brk;           ///< Its main instruction form.
    Mnemonic alternate = Mnemonic::Brk;      ///< A second form: the negated immediate's, the second step's.
    ConditionCode condition = ConditionCode::Equal; ///< A comparison's condition: when its result is 1.
    uint8_t parameter = 0;                          ///< An AccessAddress, an AtomicInstructions, a
                                                    ///< lane's bits or a StepRowId.

    /// Whether both emit alike.
    [[nodiscard]] constexpr bool operator==(Emission const&) const noexcept = default;
};

/// The spelling of Selection.def's Emitter column.
namespace emitters
{
    using enum Mnemonic;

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

    /// Unlowered: a refusal naming @p feature.
    constexpr Emission unlowered(Feature feature) noexcept
    {
        return Emission { .kind = EmitterKind::Unlowered, .parameter = std::to_underlying(feature) };
    }

    /// An emitter of @p kind with the form @p form.
    constexpr Emission of(EmitterKind kind, Mnemonic form) noexcept
    {
        return Emission { .kind = kind, .form = form };
    }

    /// An emitter of @p kind with the forms @p form and @p alternate.
    constexpr Emission pair(EmitterKind kind, Mnemonic form, Mnemonic alternate) noexcept
    {
        return Emission { .kind = kind, .form = form, .alternate = alternate };
    }

    /// An emitter of comparison @p kind of @p form (and @p alternate for a negated immediate) whose result is
    /// 1 on @p condition.
    constexpr Emission compare(EmitterKind kind,
                               Mnemonic form,
                               Mnemonic alternate,
                               ConditionCode condition) noexcept
    {
        return Emission { .kind = kind, .form = form, .alternate = alternate, .condition = condition };
    }

    /// A SwappedBinary of @p form.
    constexpr Emission swapped(Mnemonic form) noexcept
    {
        return Emission { .kind = EmitterKind::SwappedBinary, .form = form };
    }

    /// A VectorShiftImmediate of @p form, or of @p zero for a count of 0, in lanes of @p laneBits.
    constexpr Emission vectorShiftImmediate(Mnemonic form, Mnemonic zero, uint8_t laneBits) noexcept
    {
        return Emission {
            .kind = EmitterKind::VectorShiftImmediate, .form = form, .alternate = zero, .parameter = laneBits
        };
    }

    /// The vector sequence @p sequence.
    constexpr Emission sequence(VectorSequence sequence) noexcept
    {
        return Emission { .kind = EmitterKind::VectorSequence, .parameter = std::to_underlying(sequence) };
    }

    /// The stub call of StubRows.def's row @p row.
    constexpr Emission stubCall(StubRowId row) noexcept
    {
        return Emission { .kind = EmitterKind::StubCall, .parameter = std::to_underlying(row) };
    }

    /// The steps of @p row (StepRows.def).
    constexpr Emission steps(StepRowId row) noexcept
    {
        return Emission { .kind = EmitterKind::Steps, .parameter = std::to_underlying(row) };
    }

    /// The steps of the shared row @p row (StepRows.def, #528's E2), its row form @p form and its row
    /// alternate @p alternate (machine::rowForm(), rowAlternate()).
    constexpr Emission steps(StepRowId row, Mnemonic form, Mnemonic alternate = Mnemonic::Brk) noexcept
    {
        return Emission { .kind = EmitterKind::Steps,
                          .form = form,
                          .alternate = alternate,
                          .parameter = std::to_underlying(row) };
    }

    /// An atomic read-modify-write or compare-exchange of @p kind, made of @p instructions.
    constexpr Emission atomic(EmitterKind kind, AtomicInstructions instructions) noexcept
    {
        return Emission { .kind = kind, .parameter = static_cast<uint8_t>(instructions) };
    }

    /// A memory access of @p kind (Load or Store), addressed as @p address says.
    constexpr Emission access(EmitterKind kind, AccessAddress address) noexcept
    {
        return Emission { .kind = kind, .parameter = static_cast<uint8_t>(address) };
    }
} // namespace emitters

/// The form an Instruction step @p step of a Steps row emits for the selection row of @p emitter: its own, or
/// the selection row's where it names a row form (machine::resolveRowForm()).
[[nodiscard]] constexpr Mnemonic formOf(machine::Step const& step, Emission const& emitter) noexcept
{
    return machine::resolveRowForm(step.form, emitter.form, emitter.alternate);
}

/// @return Whether @p emitter leaves its result a guard-page address (IndexedAddress) that its accesses read:
/// a
///         row of steps that binds one (bindsAddress()).
[[nodiscard]] constexpr bool leavesGuardPageAddress(Emission const& emitter) noexcept
{
    return emitter.kind == EmitterKind::Steps && bindsAddress(static_cast<StepRowId>(emitter.parameter));
}

/// What a branch, a trap or a select may fold of a comparison row: the flags it sets.
enum class Comparison : uint8_t
{
    None,      ///< No comparison: nothing folds.
    Integer,   ///< An integer comparison: a row of steps ending in its cset (comparisonConditionOf()).
    Float,     ///< A float comparison: fcmp (FloatCompare).
    RefIsNull, ///< ref.is_null: tst of the kind byte.
};

/// @return Which comparison @p emitter emits, if any.
[[nodiscard]] constexpr Comparison comparisonOf(Emission const& emitter) noexcept
{
    switch (emitter.kind)
    {
        case EmitterKind::FloatCompare: return Comparison::Float;
        case EmitterKind::RefIsNull: return Comparison::RefIsNull;
        case EmitterKind::Steps:
            if (comparisonConditionOf(static_cast<StepRowId>(emitter.parameter)))
                return Comparison::Integer;
            return Comparison::None;
        default: return Comparison::None;
    }
}

/// @return The condition under which the comparison @p emitter emits is 1: its steps'
/// (comparisonConditionOf()) or a float comparison's; none for any other emitter.
[[nodiscard]] constexpr std::optional<ConditionCode> conditionOf(Emission const& emitter) noexcept
{
    switch (comparisonOf(emitter))
    {
        case Comparison::Integer: return comparisonConditionOf(static_cast<StepRowId>(emitter.parameter));
        case Comparison::Float:
        case Comparison::RefIsNull: return emitter.condition;
        case Comparison::None: break;
    }
    return std::nullopt;
}

/// The Requires column's spelling: the CPU features a row needs, Baseline for none.
namespace requirements
{
    inline constexpr auto Baseline = machine::CpuFeatures {};                             ///< Every arm64.
    inline constexpr auto Cssc = machine::CpuFeatures {}.with(machine::CpuFeature::Cssc); ///< FEAT_CSSC.
    inline constexpr auto Lse = machine::CpuFeatures {}.with(machine::CpuFeature::Lse);   ///< FEAT_LSE.
} // namespace requirements

/// How many rows Selection.def has, counted before SelectionRowId so that its underlying type can follow the
/// row count: one byte per row (a + 1 expansion would be a macro replacement list clang-tidy refuses).
inline constexpr auto SelectionDefinitionRows = std::to_array<bool>({
#define ISOLINE_ARM64_SELECTION(name, root, pattern, requirement, cost, emitter) true,
#include <isoline/compiler/arm64/Selection.def>
#undef ISOLINE_ARM64_SELECTION
                                                                    })
                                                    .size();

/// The smallest unsigned type with a value for each of @p Rows rows: a byte up to 256, else 16 bits.
template <std::size_t Rows>
using SmallestRowIndex = std::conditional_t<(Rows <= 256), uint8_t, uint16_t>;

static_assert(std::is_same_v<SmallestRowIndex<256>, uint8_t>
                  && std::is_same_v<SmallestRowIndex<257>, uint16_t>,
              "a byte numbers 256 rows, and the 257th widens the index");
static_assert(SelectionDefinitionRows <= 65'536, "SmallestRowIndex numbers at most 65'536 rows");

/// A row of the selection table: one enumerator per row of Selection.def, in its order. Its type is the
/// smallest that numbers every row (SmallestRowIndex), so it widens by itself at the 257th row, and
/// clang-tidy's performance-enum-size, which refuses a type wider than the enumerators need, holds at every
/// row count.
enum class SelectionRowId : SmallestRowIndex<SelectionDefinitionRows>
{
#define ISOLINE_ARM64_SELECTION(name, root, pattern, requirement, cost, emitter) name,
#include <isoline/compiler/arm64/Selection.def>
#undef ISOLINE_ARM64_SELECTION
};

/// One row of the selection table.
struct SelectionRow
{
    SelectionRowId row;               ///< The row; equal to its index.
    std::string_view name;            ///< Its name.
    intermediate::Operation root;     ///< The operation it selects.
    Pattern pattern;                  ///< What it asks of the operands.
    machine::CpuFeatures requirement; ///< The CPU features it needs; none for every arm64.
    uint8_t cost;                     ///< The instructions it emits, about: the statistics'.
    Emission emitter;                 ///< What emits it.
};

/// Every selection row, in Selection.def's order.
inline constexpr auto SelectionTable = std::to_array<SelectionRow>({
#define ISOLINE_ARM64_SELECTION(rowName, rowRoot, rowPattern, rowRequires, rowCost, rowEmitter) \
    SelectionRow { .row = SelectionRowId::rowName,                                              \
                   .name = #rowName,                                                            \
                   .root = intermediate::Operation::rowRoot,                                    \
                   .pattern = Pattern::rowPattern,                                              \
                   .requirement = requirements::rowRequires,                                    \
                   .cost = (rowCost),                                                           \
                   .emitter = [] {                                                              \
                       using namespace emitters;                                                \
                       using enum EmitterKind;                                                  \
                       using enum ConditionCode;                                                \
                       using enum AtomicInstructions;                                           \
                       return rowEmitter;                                                       \
                   }() },
#include <isoline/compiler/arm64/Selection.def>
#undef ISOLINE_ARM64_SELECTION
});

/// How many selection rows there are.
inline constexpr auto SelectionRowCount = SelectionTable.size();

/// The last SelectionRowId enumerator, as SelectionTable counts them. C++23 cannot tell it from the enum's
/// last enumerator, as both come from Selection.def; a reflection check compares the two.
inline constexpr auto LastSelectionRowId = static_cast<SelectionRowId>(SelectionRowCount - 1);

static_assert(SelectionRowCount == SelectionDefinitionRows
                  && SelectionRowCount - 1
                         <= std::numeric_limits<std::underlying_type_t<SelectionRowId>>::max(),
              "every row has a SelectionRowId");

/// Where an operation's rows lie in SelectionTable: [begin, end).
struct RowRange
{
    uint16_t begin = 0; ///< Its first row.
    uint16_t end = 0;   ///< One past its last.
};

/// Per Operation, its rows in a table of SelectionTable's shape.
using RowRanges = std::array<RowRange, intermediate::OperationCount>;

/// Per Operation, the rows of @p table whose root it is: [the first, one past the last); an empty range for
/// an operation without rows. The one grouping of a table by operation, which the selector and the tests run.
/// @param table The rows, grouped by root operation.
/// @return The ranges.
[[nodiscard]] constexpr RowRanges rowsByOperation(std::span<SelectionRow const> table) noexcept
{
    auto ranges = RowRanges {};
    for (auto const index: std::views::iota(std::size_t { 0 }, table.size()))
    {
        auto& range = ranges[static_cast<std::size_t>(table[index].root)];
        if (range.begin == range.end)
            range.begin = static_cast<uint16_t>(index);
        range.end = static_cast<uint16_t>(index + 1);
    }
    return ranges;
}

/// Per Operation, its rows in SelectionTable.
inline constexpr auto RowsByOperation = rowsByOperation(SelectionTable);

/// Whether @p table is in order and complete: one row per enumerator at its index; rows grouped by root
/// operation in Operation order; every operation has rows, its last row its baseline (needing no feature,
/// matching Any).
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
    "SelectionTable must hold its rows in Operation order, every operation with its baseline row last");

/// The operations whose I32 result's register holds it with its upper half zero however they are selected:
/// a load's and an atomic load's (a W register's write), and i32.wrap_i64's (a W move, or its operand's own
/// register where that is known below 2^32). Rows are decided before any
/// is emitted, so an extend reads such an I32 as it is (Pattern::ZeroExtendedI32Operand) by its operation;
/// the guards of an index read it as it is only where its row did write it so (isZeroExtendedI32()). Not
/// every I32: AAPCS64 leaves an I32 argument's upper half unspecified.
inline constexpr auto AlwaysWWrittenI32Operations = std::to_array<intermediate::Operation>({
    intermediate::Operation::Load,
    intermediate::Operation::AtomicLoad,
    intermediate::Operation::I32WrapI64,
});

static_assert(
    std::ranges::all_of(SelectionTable,
                        [](SelectionRow const& row) {
                            if (row.root != intermediate::Operation::I32WrapI64)
                                return true;
                            if (row.emitter.kind != EmitterKind::Steps)
                                return false;
                            auto const& first =
                                stepRow(static_cast<StepRowId>(row.emitter.parameter)).used().front();
                            return (first.kind == machine::StepKind::Instruction
                                    && first.form == std::to_underlying(Mnemonic::OrrW))
                                   || (row.pattern == Pattern::NarrowI64Operand
                                       && first.kind == machine::StepKind::Bind);
                        }),
    "AlwaysWWrittenI32Operations: every i32.wrap_i64 row must be a W move, or keep an operand "
    "known below 2^32 in its register");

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
    /// A selector generating code for @p features, passing arguments under @p internal, by @p table's rows.
    /// @param features The CPU features rows may require.
    /// @param internal The internal convention, which the function's arguments arrive under.
    /// @param table The rows: SelectionTable, or a table of its shape a test owns. Referenced, so it must
    ///              outlive the selector.
    Selector(machine::CpuFeatures features,
             machine::ConventionRow const& internal,
             std::span<SelectionRow const> table) noexcept:
        _features { features }, _internal { &internal }, _table { table }, _ranges { rowsByOperation(table) }
    {
    }

    /// Selects @p function.
    /// @param function A verified, optimized function.
    /// @param context The compile's context: its configuration, the module, the cancellation and the arena.
    /// @return The machine function, its critical edges split; or Cancelled.
    [[nodiscard]] std::expected<machine::MachineFunction, CompileError> select(
        intermediate::Function const& function, machine::SelectionContext const& context);

    /// The rows selected so far.
    [[nodiscard]] SelectionStatistics const& statistics() const noexcept { return _statistics; }

  private:
    machine::CpuFeatures _features;
    machine::ConventionRow const* _internal;
    std::span<SelectionRow const> _table;
    RowRanges _ranges; ///< Per operation, its rows in _table.
    SelectionStatistics _statistics {};
};

/// The name of @p row.
[[nodiscard]] constexpr std::string_view nameOf(SelectionRowId row) noexcept
{
    return SelectionTable[static_cast<std::size_t>(row)].name;
}

} // namespace isoline::compiler::arm64
