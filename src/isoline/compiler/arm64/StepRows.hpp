// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's rows as steps (#528): StepRows.def's rows in the shared step form (machine/Steps.hpp), one per
// selection row converted from C++, and the spelling the rows are written in. Each row is checked at build
// time (isWellFormed()); the interpreter that emits them is StepInterpreter.hpp's.

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/machine/ConstantDivision.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/StubCalls.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::compiler::arm64
{

/// arm64's slot for its zero register (wzr or xzr): machine::Slot::ClampZero, the function's zero, which on
/// arm64 is a register of its own. Read, it is 0, as a clamp selects; written, the value is discarded.
inline constexpr auto ZeroSlot = machine::Slot::ClampZero;

/// How an InstructionImmediate operand's value is computed from the IR instruction: from one of its
/// immediates or from the constant one of its operands holds (the constant a pattern folded), as it is or
/// transformed for its form's field. The width is the instruction's result type's (32 or 64 bits). A
/// transform is a computation of the operand's value alone, which the meaning tests repeat
/// (transformedImmediate()).
enum class ImmediateTransform : uint8_t
{
    AsIs,            ///< Immediate `a`, as it is.
    MaskedToWidth,   ///< Immediate `a`, masked to the width (a constant's bits).
    Constant,        ///< Operand `a`'s constant, masked to the width (a logical immediate's).
    AmountRight,     ///< Operand `a`'s constant modulo the width: a right shift's or rotate's amount.
    AmountLeft,      ///< (width − (constant mod width)) mod width: a left shift's rotation, a rotl's ror.
    ShiftLeftTopBit, ///< width − 1 − (constant mod width): lsl's ubfm top bit.
    /// The 12-bit field of operand `a`'s constant as an add/sub immediate (encodeArithmeticImmediate()), its
    /// sign dropped: the form the row picks by Fact::ImmediateEncodes says whether it adds or subtracts.
    ArithmeticImmediate12,
    ArithmeticImmediateShift, ///< That immediate's shift: 1 for lsl #12, else 0.
    // The plan of an unsigned 32-bit division by operand `a`'s constant (machine::unsignedDivision32()).
    DivisionShift,      ///< Its final right shift.
    DivisionMultiplier, ///< Its multiplier.
    Divisor,            ///< The divisor.
    DivisorMask,        ///< The divisor less 1: a power of two's remainder mask.
    // The shift a row folds (Slot::Folded0 shifted by the constant of Slot::Folded1), as a shifted-register
    // operand's fields (foldedShiftImmediate()).
    FoldedShiftType,   ///< Its shift field: lsl 0, lsr 1, asr 2, ror 3.
    FoldedShiftAmount, ///< Its amount field: the constant modulo the width, negated for a rotl.
    AlignmentMask,     ///< Immediate `a`, a span (a power of two), less 1: the low bits an aligned address
                       ///< clears.
    /// Immediate `a`, an offset, modulo immediate `a` + 1, the span after it (alignmentRemainder()).
    AlignmentRemainder,
    // A memory check's static end: immediate `a`, its offset, plus immediate `a` + 1, its size, saturated at
    // 2^64 − 1 (staticEndOf()).
    StaticEnd,      ///< The end itself.
    StaticEnd12,    ///< Its 12-bit field as an add immediate (encodeArithmeticImmediate()).
    StaticEndShift, ///< That immediate's shift: 1 for lsl #12, else 0.
    // An array's element of immediate `a` bytes (a power of two, at most 16).
    ElementShift, ///< log2 of its bytes: the index shifted to its offset.
    ElementEnd,   ///< The array's header and the element: where element 0 ends, an add immediate.
    /// Immediate `a` as it is, a runtime::TrapCode the instruction carries: a Trap step whose second operand
    /// it is takes its code from it rather than from its own `trap` (carriesItsTrapCode()).
    TrapCode,
    /// Operand `a`'s constant modulo the selection row's lane bits (StepInputs::laneBits, emitters::steps()'s
    /// `lanes`), which the interpreter passes as the width: a vector shift's count, as Wasm takes it.
    LaneAmount,
    /// fmov's 8-bit immediate for the f32 immediate `a`'s low 32 bits (encodeFloatImmediate()): the row's
    /// fact (ImmediateEncodes) says it encodes.
    FloatImmediateSingle,
    FloatImmediateDouble, ///< fmov's 8-bit immediate for the f64 immediate `a`.
    /// A null Ref's word of the heap kind immediate `a`: its kind runtime::RefKind::Null, the heap kind at
    /// runtime::RefWordHeapKindShift.
    NullReference,
    // An entry of an array the instance context points at (#540), immediate `a` its index: its offset.
    TimesPointer,         ///< A pointer's: a memory's or a table's view, a global's cell.
    TimesTypeId,          ///< A type's id (runtime::TypeId).
    TimesFunctionAddress, ///< A function's address (runtime::FuncAddr).
    Negated,              ///< Immediate `a`, negated: a displacement below the base (a pointer's bias).
    // A Ref word's view (#540), immediate `a` a binary::AbstractHeapType: the view's byte at
    // runtime::RefWordHeapKindShift.
    ViewBits,       ///< The heap itself, a hierarchy's top: convertView's view of a non-null word.
    BottomViewBits, ///< Its hierarchy's bottom (validate::HeapTable's): convertView's view of a null.
    /// The steps an inline allocation of immediate `a`'s bytes charges (runtime::stepsCharged() of
    /// StepCharge::PerAllocationUnit, D5): a reserveObject's.
    AllocationSteps,
    // An offset from the stack pointer as its address' two add immediates (#541's L4).
    LowTwelveBits,    ///< Its low 12 bits.
    BitsFromTwelveOn, ///< Its bits from 12 on, which an add shifts by 12.
    /// The offset in the execution state of the context slot immediate `a` (contextSlotOffsetOf(), #576).
    ContextSlotOffset,
};

/// The low bits of @p offset below @p span (a power of two): what an alignment check adds to its index, at W
/// width, whose low bits an X index shares ((index + offset) mod span is (index + offset mod span) mod span).
[[nodiscard]] constexpr uint64_t alignmentRemainder(uint64_t offset, uint64_t span) noexcept
{
    return offset & (span - 1);
}

/// A memory check's static end, @p offset + @p size, saturated at 2^64 − 1 where it would pass it (which
/// translation makes an unconditional trap): every index then carries or ends at all ones, past every bound.
[[nodiscard]] constexpr uint64_t staticEndOf(uint64_t offset, uint64_t size) noexcept
{
    return offset > ~uint64_t { 0 } - size ? ~uint64_t { 0 } : offset + size;
}

/// @return Whether @p transform reads two immediates, `a` and `a` + 1 (pairedImmediate()).
[[nodiscard]] constexpr bool readsTwoImmediates(ImmediateTransform transform) noexcept
{
    return transform == ImmediateTransform::AlignmentRemainder || transform == ImmediateTransform::StaticEnd
           || transform == ImmediateTransform::StaticEnd12 || transform == ImmediateTransform::StaticEndShift;
}

/// The value of the transform @p transform of two immediates, @p first and @p second after it
/// (readsTwoImmediates()).
[[nodiscard]] constexpr int64_t pairedImmediate(ImmediateTransform transform,
                                                uint64_t first,
                                                uint64_t second) noexcept
{
    if (transform == ImmediateTransform::AlignmentRemainder)
        return static_cast<int64_t>(alignmentRemainder(first, second));
    auto const end = staticEndOf(first, second);
    if (transform == ImmediateTransform::StaticEnd)
        return static_cast<int64_t>(end);
    // The row's fact (SpanEncodes) says the end encodes.
    auto const encoded = end <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                             ? encodeArithmeticImmediate(static_cast<int64_t>(end))
                             : std::nullopt;
    if (!encoded)
        return 0;
    if (transform == ImmediateTransform::StaticEnd12)
        return encoded->immediate12;
    return encoded->shift == ImmediateShift::Lsl12 ? 1 : 0;
}

static_assert(layoutOf(FunctionDispatchField::TypeId).size == 4
                  && layoutOf(FunctionDispatchField::TypeId).offset % 4 == 0
                  && layoutOf(FunctionDispatchField::TypeId).offset / 4 <= 4095,
              "a dispatch row's type id is a word one scaled ldr w reaches (stepRows::DispatchTypeIdOffset)");

static_assert(
    layoutOf(MemoryViewField::Base).size == 8 && layoutOf(MemoryViewField::Bytes).size == 8
        && layoutOf(TableViewField::Size).size == 8 && layoutOf(MemoryViewField::Base).offset % 8 == 0
        && layoutOf(MemoryViewField::Bytes).offset % 8 == 0 && layoutOf(TableViewField::Size).offset % 8 == 0
        && layoutOf(MemoryViewField::Bytes).offset <= 0xFFF && layoutOf(TableViewField::Size).offset <= 0xFFF,
    "a view's base, length and size are words one scaled ldr x reaches, the length an add immediate's "
    "(stepRows::MemoryViewBase, MemoryViewBytes, TableViewSize)");

static_assert(sizeof(runtime::TypeId) == 4 && sizeof(runtime::FuncAddr) == 4 && sizeof(void*) == 8,
              "a type's id and a function's address are words ldr w reads, a context entry a doubleword "
              "(ImmediateTransform::TimesTypeId, TimesFunctionAddress, TimesPointer)");

static_assert(
    std::ranges::all_of(std::views::iota(uint8_t { 0 },
                                         uint8_t { std::to_underlying(LastInstanceContextField) + 1U }),
                        [](uint8_t field) {
                            auto const& layout = layoutOf(static_cast<InstanceContextField>(field));
                            return layout.offset % 8 == 0 && layout.offset / 8 <= 4095;
                        }),
    "every field of the instance context is a doubleword one scaled ldr x reaches (stepRows::contextAt())");

static_assert(garbagecollection::ArrayHeaderBytes + 16 <= 0xFFF,
              "ImmediateTransform::ElementEnd is an add immediate of 12 bits, unshifted");

/// Which roots a shift folds into as a shifted-register operand.
enum class ShiftRoots : uint8_t
{
    Every,   ///< add, sub and the logical instructions.
    Logical, ///< and, orr and eor only: ror is reserved in add's and sub's shift field.
};

/// How a folded shift's amount becomes the field's.
enum class ShiftAmount : uint8_t
{
    AsGiven, ///< The amount, masked to the width.
    Negated, ///< Its negation modulo the width: rotl by k is ror by (width - k) mod width.
};

/// A shift a shifted-register operand folds: its operation, the shift its field encodes (the same numbers in
/// add's and sub's ArithmeticShiftType as in a logical instruction's ShiftType), the roots it folds into, and
/// how its amount is encoded.
struct FoldableShift
{
    intermediate::Operation operation; ///< The shift.
    uint8_t shiftType;                 ///< lsl 0, lsr 1, asr 2, ror 3.
    ShiftRoots roots;                  ///< The roots it folds into.
    ShiftAmount amount;                ///< How its amount is encoded.
};

/// Every shift a shifted-register operand folds.
inline constexpr auto FoldableShiftTable = std::to_array<FoldableShift>({
    { .operation = intermediate::Operation::I32Shl,
      .shiftType = 0,
      .roots = ShiftRoots::Every,
      .amount = ShiftAmount::AsGiven },
    { .operation = intermediate::Operation::I32ShrS,
      .shiftType = 2,
      .roots = ShiftRoots::Every,
      .amount = ShiftAmount::AsGiven },
    { .operation = intermediate::Operation::I32ShrU,
      .shiftType = 1,
      .roots = ShiftRoots::Every,
      .amount = ShiftAmount::AsGiven },
    { .operation = intermediate::Operation::I32Rotr,
      .shiftType = 3,
      .roots = ShiftRoots::Logical,
      .amount = ShiftAmount::AsGiven },
    { .operation = intermediate::Operation::I32Rotl,
      .shiftType = 3,
      .roots = ShiftRoots::Logical,
      .amount = ShiftAmount::Negated },
    { .operation = intermediate::Operation::I64Shl,
      .shiftType = 0,
      .roots = ShiftRoots::Every,
      .amount = ShiftAmount::AsGiven },
    { .operation = intermediate::Operation::I64ShrS,
      .shiftType = 2,
      .roots = ShiftRoots::Every,
      .amount = ShiftAmount::AsGiven },
    { .operation = intermediate::Operation::I64ShrU,
      .shiftType = 1,
      .roots = ShiftRoots::Every,
      .amount = ShiftAmount::AsGiven },
    { .operation = intermediate::Operation::I64Rotr,
      .shiftType = 3,
      .roots = ShiftRoots::Logical,
      .amount = ShiftAmount::AsGiven },
    { .operation = intermediate::Operation::I64Rotl,
      .shiftType = 3,
      .roots = ShiftRoots::Logical,
      .amount = ShiftAmount::Negated },
});

/// The shift @p operation is, when a shifted-register operand folds it.
[[nodiscard]] constexpr std::optional<FoldableShift> foldableShiftOf(
    intermediate::Operation operation) noexcept
{
    for (auto const& row: FoldableShiftTable)
        if (row.operation == operation)
            return row;
    return std::nullopt;
}

/// The field @p transform (FoldedShiftType or FoldedShiftAmount) of the folded shift @p operation by the
/// constant @p amount, at @p bits (32 or 64).
/// @param transform Which field.
/// @param operation The folded shift (FoldableShiftTable).
/// @param amount Its amount operand's constant.
/// @param bits The instruction's width.
/// @return The field's value; 0 for an operation that is no foldable shift.
[[nodiscard]] constexpr int64_t foldedShiftImmediate(ImmediateTransform transform,
                                                     intermediate::Operation operation,
                                                     uint64_t amount,
                                                     uint64_t bits) noexcept
{
    auto const shift = foldableShiftOf(operation);
    if (!shift)
        return 0;
    if (transform == ImmediateTransform::FoldedShiftType)
        return shift->shiftType;
    auto const masked = amount & (bits - 1);
    return static_cast<int64_t>(shift->amount == ShiftAmount::Negated ? (bits - masked) % bits : masked);
}

/// @return Whether @p transform reads the shift a row folds (foldedShiftImmediate()).
[[nodiscard]] constexpr bool readsFoldedShift(ImmediateTransform transform) noexcept
{
    return transform == ImmediateTransform::FoldedShiftType
           || transform == ImmediateTransform::FoldedShiftAmount;
}

/// Where the constants of the folded instruction's operands (Slot::Folded0 and Folded1) follow the
/// instruction's own operands' among an InstructionImmediate's constants.
inline constexpr auto FoldedConstantBase = uint8_t { 4 };

/// Where a Condition operand's code comes from.
enum class ConditionSource : uint8_t
{
    AsWritten, ///< The code the operand holds.
    Folded, ///< The condition of the comparison the row folds (comparisonConditionOf()), whose flags it sets.
    FoldedInverse, ///< That condition's inverse.
};

/// What a Derive step's provider derives: a register that already holds the value it names. One enumerator
/// per row of StepProviders.def, in its order.
enum class Derivation : uint8_t
{
#define ISOLINE_ARM64_STEP_PROVIDER(Name, ...) Name,
#include <isoline/compiler/arm64/StepProviders.def>
#undef ISOLINE_ARM64_STEP_PROVIDER
};

/// One row of DerivationTable.
struct DerivationRow
{
    Derivation derivation;          ///< The provider; equal to the row's index.
    std::string_view name;          ///< Its name in StepProviders.def.
    machine::ProviderEffect effect; ///< Whether it may emit code: then it is the selector's.
    std::string_view meaning;       ///< What it defines, and from what.
};

/// Every provider of arm64's Derive steps, at its enumerator's index (StepProviders.def).
inline constexpr auto DerivationTable = std::to_array<DerivationRow>({
#define ISOLINE_ARM64_STEP_PROVIDER(Name, Effect, Meaning) \
    { .derivation = Derivation::Name,                      \
      .name = #Name,                                       \
      .effect = machine::ProviderEffect::Effect,           \
      .meaning = (Meaning) },
#include <isoline/compiler/arm64/StepProviders.def>
#undef ISOLINE_ARM64_STEP_PROVIDER
});

static_assert(machine::isProviderTable(DerivationTable, &DerivationRow::derivation),
              "DerivationTable must hold one row per Derivation, at the index of its enumerator");

/// @return What @p derivation does to the code: EmitsNothing for each, which the interpreter derives itself
///         (#541's L9).
[[nodiscard]] constexpr machine::ProviderEffect effectOf(Derivation derivation) noexcept
{
    return DerivationTable[std::to_underlying(derivation)].effect;
}

/// Where a Memory operand's displacement comes from (stepRows::memoryAt(), memoryAtOffset()): set in its
/// `value`, whose low byte then names the instruction's immediate that is the displacement; clear, `value` is
/// the displacement.
inline constexpr auto DisplacementFromImmediate = int32_t { 1 } << 30;

/// What an InstructionImmediate operand's value is read from, before its transform: its `value`.
enum class ImmediateSource : uint8_t
{
    Immediate,       ///< The IR instruction's immediate `a`.
    OperandConstant, ///< The constant its operand `a` holds (FoldedConstantBase on: the folded
                     ///< instruction's).
    Selected,        ///< The selector's value `a` of the instruction (SelectedValue).
};

/// A value the selector computes of an instruction, which an InstructionImmediate of
/// ImmediateSource::Selected reads (StepInputs::selected): what its address is made of, known to the
/// selector, not the IR instruction.
enum class SelectedValue : uint8_t
{
    PointerBias,   ///< The bias its pointer's check added: at least the access's width; 0 for an
                   ///< InBoundsAddress.
    GuardedOffset, ///< The offset of the guard-page address its operand 0 is (OperandGuarded).
    // Of the type section (#541's L0), each where its row reads it (StepRow::selected).
    /// The kinds a cast to the abstract heap of immediate 0 passes (kindsAcceptedBy(), immediate 2 its
    /// nullability): bit k for runtime::RefKind k.
    KindsAccepted,
    SupertypeDepth, ///< The supertype depth of the type immediate 1 names (supertypeDepthOf()).
    ElementShift,   ///< log2 of the bytes of an element of the array type immediate 0 names.
    ScaledRotation, ///< (64 − ElementShift) mod 64: ubfm's rotation of a count shifted to its bytes.
    ScaledTopBit,   ///< 63 − ElementShift: that ubfm's top bit.
    /// The elements of one granule of the bulk poll (runtime::BulkPollBytes) less 1: the most a count less 1
    /// may be for an inline copy.
    GranuleElementsLessOne,
    /// The bit a branch on a single bit tests (bitTestOf(), #541's L1): tbz's and tbnz's immediate.
    TestedBit,
    CodeIndex,        ///< The code index of the function a direct call names (its immediate 0, #541's L4).
    ResultAreaOffset, ///< The offset from the stack pointer of the area a call's results in memory lie in.
    Stub,             ///< The runtime stub a stub call calls (CallSpreads::stub, #541's L6).
};

/// How many SelectedValues there are.
inline constexpr auto SelectedValueCount = std::size_t { std::to_underlying(SelectedValue::Stub) + 1U };

static_assert(SelectedValueCount <= 16, "StepRow::selected holds one bit per SelectedValue");

/// The SelectedValues the selector computes of the type section where a row reads them (StepRow::selected):
/// those after GuardedOffset, which an access's address facts give (AddressFacts).
inline constexpr auto TypeSectionSelectedValues = std::to_array<SelectedValue>({
    SelectedValue::KindsAccepted,
    SelectedValue::SupertypeDepth,
    SelectedValue::ElementShift,
    SelectedValue::ScaledRotation,
    SelectedValue::ScaledTopBit,
    SelectedValue::GranuleElementsLessOne,
});

/// The bits of TypeSectionSelectedValues in StepRow::selected: a row that reads none skips them.
inline constexpr auto TypeSectionSelectedMask = [] {
    auto mask = uint16_t { 0 };
    for (auto const value: TypeSectionSelectedValues)
        mask |= static_cast<uint16_t>(1U << std::to_underlying(value));
    return mask;
}();

/// A Memory operand that is a fault site (stepRows::faultSiteAt()): set in its `value`, the access may fault
/// in the guard pages, and names the memory of the instruction's immediate 0 (its ImmediateField::Memory) and
/// the block's trap countdown, as a guard-page access's operand does.
inline constexpr auto FaultSiteMemory = int32_t { 1 } << 29;

/// A Memory operand based at the pinned InstanceContextRegister (x27) rather than a slot
/// (stepRows::contextAt()): set in its `value`, whose bits below PinnedStateMemory are then the displacement.
inline constexpr auto PinnedContextMemory = int32_t { 1 } << 28;

/// A Memory operand based at the pinned ExecutionStateRegister (x28) (stepRows::stateAt()), as
/// PinnedContextMemory.
inline constexpr auto PinnedStateMemory = int32_t { 1 } << 27;

/// A Memory operand whose displacement is the selector's value of the instruction (SelectedValue) its low
/// byte names, under the transform above it, as DisplacementFromImmediate's (stepRows::memoryAtSelected()).
inline constexpr auto DisplacementFromSelected = int32_t { 1 } << 26;

/// A Memory operand of an index (its `b`) that is zero-extended from 32 bits (uxtw): a 32-bit memory's index
/// (stepRows::indexedAt()).
inline constexpr auto IndexZeroExtended = int32_t { 1 } << 25;

/// The flags of a Memory operand's `value`; a constant displacement (stepRows::memoryAtOffset()) lies below
/// the lowest of them, never negative.
inline constexpr auto MemoryFlags = DisplacementFromImmediate | FaultSiteMemory | PinnedContextMemory
                                    | PinnedStateMemory | DisplacementFromSelected | IndexZeroExtended;

/// The displacement bits of a pinned Memory operand's `value`.
inline constexpr auto PinnedDisplacementMask = PinnedStateMemory - 1;

/// Where a memoryAt() operand's transform of its immediate lies in its `value`: the bits above the
/// immediate's position.
inline constexpr auto DisplacementTransformShift = 8;

/// Where a Steps row's main and alternate forms come from where the selection row names a table rather than
/// forms of its own (emitters::steps(row, FormTable), tableFormsOf()): chosen by the instruction's
/// immediates.
enum class FormTable : uint8_t
{
    None,                 ///< The selection row's own forms.
    AtomicAcquireLoad,    ///< The access width's ldar (AtomicWidthTable, immediate 1).
    AtomicReleaseStore,   ///< Its stlr.
    AtomicCompareAndSwap, ///< Its casal.
    /// The operation's FEAT_LSE form at the width (AtomicOperationTable, immediates 2 and 1), the operand's
    /// transform its alternate (OperandTransformed).
    AtomicReadModifyWrite,
    GlobalLoad,  ///< The value's load from word 0 of its cell (ValueFormTable, of the result's type).
    GlobalStore, ///< The value's store into word 0 of its cell (ValueFormTable, of its operand's type).
    /// A load's LoadFormTable row (immediates 3, 1 and 2: its type, size and extension), the column its
    /// address takes: register-offset for a guard-page address at offset 0, scaled where the offset is
    /// (GuardedOffsetScaled), else unscaled.
    Load,
    Store, ///< A store's StoreFormTable row (its value's type, immediate 1), the column as Load's.
    LoadRegisterOffset,  ///< A load's LoadFormTable row, its register-offset column.
    StoreRegisterOffset, ///< A store's StoreFormTable row, its register-offset column.
    /// A loadVector's VectorLoadFormTable row (immediate 2): its load, its extension the alternate.
    VectorLoad,
    LaneLoad,  ///< A loadLane's ld1 of a lane of its width (immediate 1: 1, 2, 4 or 8 bytes).
    LaneStore, ///< A storeLane's st1 of a lane of its width.
    /// A loadField's LoadFormTable row (immediates 3, 1 and 2: its type, a Ref's an I64's, its size and its
    /// extension, none where the size is the type's), a V128's ldur q or ldr q, in the column its
    /// displacement (immediate 0) takes: scaled past an unscaled access's reach where a scaled one reaches
    /// it, else unscaled.
    FieldLoad,
    FieldStore, ///< A storeField's StoreFormTable row (its value's type, a Ref's an I64's, and size), as
                ///< FieldLoad's.
    /// A branch on a single bit's tbz or tbnz, by whether it tests the bit for zero (bitTestOf(), #541's
    /// L1): the selector's, of the folded and.
    BitTestBranch,
    /// A branch on a zero test's cbz or cbnz at the tested register's width (ZeroTestFormTable), by the
    /// test: the selector's, of the folded comparison.
    ZeroTestBranch,
};

/// The rows a loadVector takes by its VectorLoad, from StepRowId::LoadVector on (VectorLoadFormTable).
enum class VectorLoadShape : uint8_t
{
    Whole, ///< ldur q, s or d of its bytes, which writes the register's other bits 0: StepRowId::LoadVector.
    Splat, ///< ld1r of one element into every lane, from a base register alone: LoadVectorSplat.
    Extended, ///< ldur d of eight bytes, then their extension into lanes twice as wide: LoadVectorExtend.
};

/// One VectorLoad's forms and row.
struct VectorLoadForm
{
    intermediate::VectorLoad load; ///< The VectorLoad; equal to the row's index.
    Mnemonic form;                 ///< Its load (machine::rowForm()).
    Mnemonic extension;            ///< Its extension of the eight bytes (machine::rowAlternate()), or Brk.
    VectorLoadShape shape;         ///< Its row.
};

/// Every VectorLoad's forms and row, in enumerator order (intermediate::VectorLoadTable's).
inline constexpr auto VectorLoadFormTable = std::to_array<VectorLoadForm>({
    { intermediate::VectorLoad::Plain, Mnemonic::LdurQ, Mnemonic::Brk, VectorLoadShape::Whole },
    { intermediate::VectorLoad::Splat8, Mnemonic::Ld1rSixteenBytes, Mnemonic::Brk, VectorLoadShape::Splat },
    { intermediate::VectorLoad::Splat16,
      Mnemonic::Ld1rEightHalfwords,
      Mnemonic::Brk,
      VectorLoadShape::Splat },
    { intermediate::VectorLoad::Splat32, Mnemonic::Ld1rFourWords, Mnemonic::Brk, VectorLoadShape::Splat },
    { intermediate::VectorLoad::Splat64,
      Mnemonic::Ld1rTwoDoublewords,
      Mnemonic::Brk,
      VectorLoadShape::Splat },
    { intermediate::VectorLoad::Zero32, Mnemonic::LdurS, Mnemonic::Brk, VectorLoadShape::Whole },
    { intermediate::VectorLoad::Zero64, Mnemonic::LdurD, Mnemonic::Brk, VectorLoadShape::Whole },
    { intermediate::VectorLoad::Extend8x8S,
      Mnemonic::LdurD,
      Mnemonic::SshllEightHalfwords,
      VectorLoadShape::Extended },
    { intermediate::VectorLoad::Extend8x8U,
      Mnemonic::LdurD,
      Mnemonic::UshllEightHalfwords,
      VectorLoadShape::Extended },
    { intermediate::VectorLoad::Extend16x4S,
      Mnemonic::LdurD,
      Mnemonic::SshllFourWords,
      VectorLoadShape::Extended },
    { intermediate::VectorLoad::Extend16x4U,
      Mnemonic::LdurD,
      Mnemonic::UshllFourWords,
      VectorLoadShape::Extended },
    { intermediate::VectorLoad::Extend32x2S,
      Mnemonic::LdurD,
      Mnemonic::SshllTwoDoublewords,
      VectorLoadShape::Extended },
    { intermediate::VectorLoad::Extend32x2U,
      Mnemonic::LdurD,
      Mnemonic::UshllTwoDoublewords,
      VectorLoadShape::Extended },
});

static_assert(VectorLoadFormTable.size() == std::to_underlying(intermediate::LastVectorLoad) + 1U
                  && std::ranges::all_of(std::views::iota(std::size_t { 0 }, VectorLoadFormTable.size()),
                                         [](std::size_t index) {
                                             return std::to_underlying(VectorLoadFormTable[index].load)
                                                    == index;
                                         }),
              "VectorLoadFormTable must hold one row per VectorLoad, at its enumerator's index");

/// The ld1 of a lane of 1, 2, 4 and 8 bytes, at log2 of the width (FormTable::LaneLoad).
inline constexpr auto LaneLoadForms = std::to_array(
    { Mnemonic::Ld1LaneByte, Mnemonic::Ld1LaneHalfword, Mnemonic::Ld1LaneWord, Mnemonic::Ld1LaneDoubleword });
/// The st1 of a lane of 1, 2, 4 and 8 bytes, at log2 of the width (FormTable::LaneStore).
inline constexpr auto LaneStoreForms = std::to_array(
    { Mnemonic::St1LaneByte, Mnemonic::St1LaneHalfword, Mnemonic::St1LaneWord, Mnemonic::St1LaneDoubleword });

/// The value of @p value under @p transform, at @p bits (32 or 64).
/// @param transform The transform.
/// @param value The immediate's bits, or the operand's constant sign-extended from its type's width.
/// @param bits The instruction's width.
/// @return The immediate the step's operand takes.
[[nodiscard]] constexpr int64_t transformedImmediate(ImmediateTransform transform,
                                                     uint64_t value,
                                                     uint64_t bits) noexcept
{
    auto const mask = bits == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << bits) - 1;
    auto const amount = value & (bits - 1);
    switch (transform)
    {
        case ImmediateTransform::AsIs: return static_cast<int64_t>(value);
        case ImmediateTransform::Constant:
        case ImmediateTransform::MaskedToWidth: return static_cast<int64_t>(value & mask);
        case ImmediateTransform::AmountRight:
        case ImmediateTransform::LaneAmount: return static_cast<int64_t>(amount);
        case ImmediateTransform::AmountLeft: return static_cast<int64_t>((bits - amount) % bits);
        case ImmediateTransform::ShiftLeftTopBit: return static_cast<int64_t>(bits - 1 - amount);
        case ImmediateTransform::DivisionShift:
        case ImmediateTransform::DivisionMultiplier:
        case ImmediateTransform::Divisor:
        case ImmediateTransform::DivisorMask: {
            // The row's pattern (RhsNonZeroConstant) matched a nonzero divisor.
            auto const plan = machine::unsignedDivision32(static_cast<uint32_t>(value));
            if (!plan)
                return 0;
            switch (transform)
            {
                case ImmediateTransform::DivisionShift: return plan->shift;
                case ImmediateTransform::DivisionMultiplier: return plan->multiplier;
                case ImmediateTransform::Divisor: return plan->divisor;
                default: return plan->divisor - 1;
            }
        }
        case ImmediateTransform::FoldedShiftType:
        case ImmediateTransform::FoldedShiftAmount: return 0; // foldedShiftImmediate(), of the folded shift
        case ImmediateTransform::AlignmentMask: return static_cast<int64_t>(value - 1);
        case ImmediateTransform::AlignmentRemainder:
        case ImmediateTransform::StaticEnd:
        case ImmediateTransform::StaticEnd12:
        case ImmediateTransform::StaticEndShift: return 0; // pairedImmediate(), of two immediates
        case ImmediateTransform::TrapCode: return static_cast<int64_t>(value);
        case ImmediateTransform::ElementShift: return std::countr_zero(value);
        case ImmediateTransform::ElementEnd:
            return static_cast<int64_t>(garbagecollection::ArrayHeaderBytes + value);
        case ImmediateTransform::FloatImmediateSingle:
            return encodeFloatImmediate(
                       static_cast<double>(std::bit_cast<float>(static_cast<uint32_t>(value))))
                .value_or(0);
        case ImmediateTransform::FloatImmediateDouble:
            return encodeFloatImmediate(std::bit_cast<double>(value)).value_or(0);
        case ImmediateTransform::NullReference:
            return static_cast<int64_t>(uint64_t { std::to_underlying(runtime::RefKind::Null) }
                                        | (value << runtime::RefWordHeapKindShift));
        case ImmediateTransform::TimesPointer: return static_cast<int64_t>(value * sizeof(void*));
        case ImmediateTransform::TimesTypeId: return static_cast<int64_t>(value * sizeof(runtime::TypeId));
        case ImmediateTransform::TimesFunctionAddress:
            return static_cast<int64_t>(value * sizeof(runtime::FuncAddr));
        case ImmediateTransform::Negated: return -static_cast<int64_t>(value);
        case ImmediateTransform::AllocationSteps:
            return static_cast<int64_t>(runtime::stepsCharged(runtime::StepCharge::PerAllocationUnit, value));
        case ImmediateTransform::ViewBits:
            return static_cast<int64_t>(value << runtime::RefWordHeapKindShift);
        case ImmediateTransform::BottomViewBits:
            return value < validate::HeapTable.size()
                       ? static_cast<int64_t>(
                             uint64_t { std::to_underlying(
                                 validate::HeapTable[static_cast<std::size_t>(value)].bottom) }
                             << runtime::RefWordHeapKindShift)
                       : 0;
        case ImmediateTransform::LowTwelveBits: return static_cast<int64_t>(value & 0xFFFU);
        case ImmediateTransform::BitsFromTwelveOn: return static_cast<int64_t>(value >> 12U);
        case ImmediateTransform::ContextSlotOffset: return static_cast<int64_t>(contextSlotOffsetOf(value));
        case ImmediateTransform::ArithmeticImmediate12:
        case ImmediateTransform::ArithmeticImmediateShift: {
            // The row's pattern (RhsArithmeticImmediate) matched an encodable constant.
            auto const encoded = encodeArithmeticImmediate(static_cast<int64_t>(value));
            if (!encoded)
                return 0;
            if (transform == ImmediateTransform::ArithmeticImmediate12)
                return encoded->immediate12;
            return encoded->shift == ImmediateShift::Lsl12 ? 1 : 0;
        }
    }
    return 0; // uncovered(exhaustive-switch)
}

/// The facts arm64's selector computes of an instruction (its factsOf()); a row may name no other.
inline constexpr auto ComputedFacts = machine::Facts { machine::Fact::SpectreGuard,
                                                       machine::Fact::SpeculationBarrier,
                                                       machine::Fact::ImmediateEncodes,
                                                       machine::Fact::DivisionByShift,
                                                       machine::Fact::DivisionAddsBack,
                                                       machine::Fact::DivisorIsOne,
                                                       machine::Fact::FirstOperandFolded,
                                                       machine::Fact::ResultIsWide,
                                                       machine::Fact::ResultIsFloat,
                                                       machine::Fact::ResultIsVector,
                                                       machine::Fact::OffsetIsZero,
                                                       machine::Fact::OffsetEncodes,
                                                       machine::Fact::SpanIsOne,
                                                       machine::Fact::OffsetAlignedToSpan,
                                                       machine::Fact::Index64,
                                                       machine::Fact::HighHalfZero,
                                                       machine::Fact::TrapNamesSubject,
                                                       machine::Fact::ReferenceTestedNonNull,
                                                       machine::Fact::IndexClamp,
                                                       machine::Fact::AddressFolded,
                                                       machine::Fact::EndIsAWordAdd,
                                                       machine::Fact::SpanEncodes,
                                                       machine::Fact::IndexWidened,
                                                       machine::Fact::CountIsZero,
                                                       machine::Fact::LaneIsByte,
                                                       machine::Fact::LaneIsHalfword,
                                                       machine::Fact::LaneIsWord,
                                                       machine::Fact::SignExtends,
                                                       machine::Fact::ScalarIsFloat,
                                                       machine::Fact::ImmediateIsZero,
                                                       machine::Fact::HighHalfSecond,
                                                       machine::Fact::LanesAreDoubles,
                                                       machine::Fact::OperandGuarded,
                                                       machine::Fact::PointerBiasIsZero,
                                                       machine::Fact::GuardedOffsetIsZero,
                                                       machine::Fact::GuardedOffsetEncodes,
                                                       machine::Fact::OperandTransformed,
                                                       machine::Fact::ContextEntryInScaledReach,
                                                       machine::Fact::ReferenceValue,
                                                       machine::Fact::GuardedOffsetUnscaled,
                                                       machine::Fact::GuardedOffsetScaled,
                                                       machine::Fact::PointerBiasUnscaled,
                                                       machine::Fact::StoredValueIsZero,
                                                       machine::Fact::OffsetFitsDisplacement,
                                                       machine::Fact::ObjectChecked,
                                                       machine::Fact::ReachGrows,
                                                       machine::Fact::ElementAccess,
                                                       machine::Fact::ReachEncodes,
                                                       machine::Fact::TypeIsArray,
                                                       machine::Fact::TableIsZero,
                                                       machine::Fact::LimitKnown,
                                                       machine::Fact::WideningKnown,
                                                       machine::Fact::ArrayChecked,
                                                       machine::Fact::ArrayLengthRead,
                                                       machine::Fact::ArrayReachGrows,
                                                       machine::Fact::CastToConcreteType,
                                                       machine::Fact::CastToFunction,
                                                       machine::Fact::CastAcceptsNull,
                                                       machine::Fact::ContextCountdown,
                                                       machine::Fact::ContextMemoryBound,
                                                       machine::Fact::ContextValueBound,
                                                       machine::Fact::ContextViewPaired,
                                                       machine::Fact::FrameCharged,
                                                       machine::Fact::HasResult,
                                                       machine::Fact::PassesResultArea,
                                                       machine::Fact::ResultAreaPastReach,
                                                       machine::Fact::ResultAreaPastAddress,
                                                       machine::Fact::CountdownStored,
                                                       machine::Fact::HasPayload };

/// A step of StepRows.def under construction: a machine::Step, and the facts it applies under added by when()
/// and unless().
struct RowStep
{
    machine::Step step {}; ///< The step.

    /// This step, applying only where every one of @p facts holds as well.
    /// @param facts The facts.
    /// @return The step.
    template <std::same_as<machine::Fact>... Facts>
    [[nodiscard]] consteval RowStep when(Facts... facts) const noexcept
    {
        auto result = *this;
        result.step.when = step.when.unitedWith(machine::Facts { facts... });
        return result;
    }

    /// This step, applying only where none of @p facts holds as well.
    /// @param facts The facts.
    /// @return The step.
    template <std::same_as<machine::Fact>... Facts>
    [[nodiscard]] consteval RowStep unless(Facts... facts) const noexcept
    {
        auto result = *this;
        result.step.unless = step.unless.unitedWith(machine::Facts { facts... });
        return result;
    }
};

/// The exclusive lower bound's bits of the checked truncation @p operation
/// (intermediate::TruncationBoundTable), an f32's zero-extended.
[[nodiscard]] consteval uint64_t lowerBoundOf(intermediate::Operation operation) noexcept
{
    return intermediate::truncationBoundsOf(operation).value_or(intermediate::TruncationBoundRow {}).lower;
}

/// The exclusive upper bound's bits of the checked truncation @p operation.
[[nodiscard]] consteval uint64_t upperBoundOf(intermediate::Operation operation) noexcept
{
    return intermediate::truncationBoundsOf(operation).value_or(intermediate::TruncationBoundRow {}).upper;
}

/// fmov's 8-bit immediate for the float @p bits of @p width (W32: an f32's, in the low 32 bits), a row's
/// constant known when the build runs: the one decodeFloatImmediate() expands to it exactly, or -1 where none
/// does (UnsignedLowerBoundsAreImmediates holds the rows that take one to it).
[[nodiscard]] consteval int32_t floatImmediateOf(uint64_t bits, OperandWidth width) noexcept
{
    auto const value = width == OperandWidth::W32
                           ? static_cast<double>(std::bit_cast<float>(static_cast<uint32_t>(bits)))
                           : std::bit_cast<double>(bits);
    for (auto const encoded: std::views::iota(0, 256))
        if (std::bit_cast<uint64_t>(decodeFloatImmediate(static_cast<uint8_t>(encoded)))
            == std::bit_cast<uint64_t>(value))
            return encoded;
    return -1;
}

/// Each unsigned checked truncation's lower bound, -1, is an fmov immediate: its StepRows.def row moves it
/// so.
inline constexpr auto UnsignedLowerBoundsAreImmediates =
    floatImmediateOf(lowerBoundOf(intermediate::Operation::I32TruncF32U), OperandWidth::W32) >= 0
    && floatImmediateOf(lowerBoundOf(intermediate::Operation::I64TruncF32U), OperandWidth::W32) >= 0
    && floatImmediateOf(lowerBoundOf(intermediate::Operation::I32TruncF64U), OperandWidth::X64) >= 0
    && floatImmediateOf(lowerBoundOf(intermediate::Operation::I64TruncF64U), OperandWidth::X64) >= 0;
static_assert(UnsignedLowerBoundsAreImmediates,
              "an unsigned truncation's lower bound must be an fmov immediate");

/// The 64-bit constants arm64's rows move into a register (Pseudo::MoveConstant) that no step operand's
/// 32-bit value holds: the vector sequences' lane masks and canonical NaNs, copysign's masks, and the checked
/// truncations' bounds fmov's immediate does not stand for. A step names one by Slot::Pool, its `value` the
/// RowConstant (stepRows::rowConstant()): arm64's reading of Pool, whose entries are these rows', not the
/// module's.
enum class RowConstant : uint8_t
{
    ByteLaneBits,         ///< Each byte's bit (1 << i) in byte i: i8x16.bitmask's weights, in both halves.
    HalfwordLaneBitsLow,  ///< Halfword lanes 0 … 3's bits: i16x8.bitmask's low half.
    HalfwordLaneBitsHigh, ///< Halfword lanes 4 … 7's bits: its high half.
    WordLaneBitsLow,      ///< Word lanes 0 and 1's bits: i32x4.bitmask's low half.
    WordLaneBitsHigh,     ///< Word lanes 2 and 3's bits: its high half.
    CanonicalNanSingle,   ///< f32's canonical NaN.
    CanonicalNanDouble,   ///< f64's canonical NaN.
    MagnitudeMaskSingle,  ///< Every bit of an f32 but its sign.
    SignMaskSingle,       ///< An f32's sign bit.
    MagnitudeMaskDouble,  ///< Every bit of an f64 but its sign.
    SignMaskDouble,       ///< An f64's sign bit.
    LowerI32TruncF32S,    ///< I32TruncF32S's lower bound.
    UpperI32TruncF32S,    ///< I32TruncF32S's upper bound.
    UpperI32TruncF32U,    ///< I32TruncF32U's upper bound.
    LowerI32TruncF64S,    ///< I32TruncF64S's lower bound.
    UpperI32TruncF64S,    ///< I32TruncF64S's upper bound.
    UpperI32TruncF64U,    ///< I32TruncF64U's upper bound.
    LowerI64TruncF32S,    ///< I64TruncF32S's lower bound.
    UpperI64TruncF32S,    ///< I64TruncF32S's upper bound.
    UpperI64TruncF32U,    ///< I64TruncF32U's upper bound.
    LowerI64TruncF64S,    ///< I64TruncF64S's lower bound.
    UpperI64TruncF64S,    ///< I64TruncF64S's upper bound.
    UpperI64TruncF64U,    ///< I64TruncF64U's upper bound.
};

/// Each RowConstant's bits, at its enumerator's index.
inline constexpr auto RowConstantTable = std::to_array<uint64_t>({
    0x8040'2010'0804'0201,
    0x0008'0004'0002'0001,
    0x0080'0040'0020'0010,
    0x0000'0002'0000'0001,
    0x0000'0008'0000'0004,
    0x7FC0'0000,
    0x7FF8'0000'0000'0000,
    0x7FFF'FFFF,
    0x8000'0000,
    0x7FFF'FFFF'FFFF'FFFF,
    0x8000'0000'0000'0000,
    lowerBoundOf(intermediate::Operation::I32TruncF32S),
    upperBoundOf(intermediate::Operation::I32TruncF32S),
    upperBoundOf(intermediate::Operation::I32TruncF32U),
    lowerBoundOf(intermediate::Operation::I32TruncF64S),
    upperBoundOf(intermediate::Operation::I32TruncF64S),
    upperBoundOf(intermediate::Operation::I32TruncF64U),
    lowerBoundOf(intermediate::Operation::I64TruncF32S),
    upperBoundOf(intermediate::Operation::I64TruncF32S),
    upperBoundOf(intermediate::Operation::I64TruncF32U),
    lowerBoundOf(intermediate::Operation::I64TruncF64S),
    upperBoundOf(intermediate::Operation::I64TruncF64S),
    upperBoundOf(intermediate::Operation::I64TruncF64U),
});

static_assert(RowConstantTable.size() == std::to_underlying(RowConstant::UpperI64TruncF64U) + 1U,
              "RowConstantTable must hold one row per RowConstant");

/// The spelling of StepRows.def's steps.
namespace stepRows
{
    using enum Mnemonic;
    using enum ConditionCode;
    using enum machine::Fact;
    // Edges and spreads (#541's E14, E15).
    using machine::edge;
    using machine::edgeList;
    using machine::spreadCount;
    using machine::SpreadRule;

    // The slots a row names, by their names alone.
    inline constexpr auto Result = machine::Slot::Result;       ///< The instruction's result.
    inline constexpr auto Operand0 = machine::Slot::Operand0;   ///< Its first operand.
    inline constexpr auto Operand1 = machine::Slot::Operand1;   ///< Its second operand.
    inline constexpr auto Operand2 = machine::Slot::Operand2;   ///< Its third operand.
    inline constexpr auto Operand3 = machine::Slot::Operand3;   ///< Its fourth operand.
    inline constexpr auto General0 = machine::Slot::General0;   ///< A General temporary.
    inline constexpr auto General1 = machine::Slot::General1;   ///< A second General temporary.
    inline constexpr auto General2 = machine::Slot::General2;   ///< A third General temporary.
    inline constexpr auto General3 = machine::Slot::General3;   ///< A fourth General temporary.
    inline constexpr auto General4 = machine::Slot::General4;   ///< A fifth General temporary.
    inline constexpr auto General5 = machine::Slot::General5;   ///< A sixth General temporary.
    inline constexpr auto General6 = machine::Slot::General6;   ///< A seventh General temporary.
    inline constexpr auto General7 = machine::Slot::General7;   ///< An eighth General temporary.
    inline constexpr auto General8 = machine::Slot::General8;   ///< A ninth General temporary.
    inline constexpr auto General9 = machine::Slot::General9;   ///< A tenth General temporary.
    inline constexpr auto General10 = machine::Slot::General10; ///< An eleventh General temporary.
    inline constexpr auto General11 = machine::Slot::General11; ///< A twelfth General temporary.
    inline constexpr auto General12 = machine::Slot::General12; ///< A thirteenth General temporary.
    inline constexpr auto General13 = machine::Slot::General13; ///< A fourteenth General temporary.
    inline constexpr auto General14 = machine::Slot::General14; ///< A fifteenth General temporary.
    inline constexpr auto General15 = machine::Slot::General15; ///< A sixteenth General temporary.
    inline constexpr auto General16 = machine::Slot::General16; ///< A seventeenth General temporary.
    inline constexpr auto General17 = machine::Slot::General17; ///< An eighteenth General temporary.
    inline constexpr auto General18 = machine::Slot::General18; ///< A nineteenth General temporary.
    inline constexpr auto General19 = machine::Slot::General19; ///< A twentieth General temporary.
    inline constexpr auto Float0 = machine::Slot::Float0;       ///< A Float temporary.
    inline constexpr auto Float1 = machine::Slot::Float1;       ///< A second Float temporary.
    inline constexpr auto Float2 = machine::Slot::Float2;       ///< A third Float temporary.
    inline constexpr auto Vector0 = machine::Slot::Vector0;     ///< A vector temporary.
    inline constexpr auto Vector1 = machine::Slot::Vector1;     ///< A second vector temporary.
    inline constexpr auto Vector2 = machine::Slot::Vector2;     ///< A third vector temporary.
    inline constexpr auto Vector3 = machine::Slot::Vector3;     ///< A fourth vector temporary.
    inline constexpr auto Vector4 = machine::Slot::Vector4;     ///< A fifth vector temporary.
    inline constexpr auto Vector5 = machine::Slot::Vector5;     ///< A sixth vector temporary.
    inline constexpr auto Zero = ZeroSlot;                      ///< arm64's zero register.
    inline constexpr auto Folded0 = machine::Slot::Folded0;     ///< The folded instruction's first operand.
    inline constexpr auto Folded1 = machine::Slot::Folded1;     ///< Its second operand.

    // The trap codes a row traps with.
    inline constexpr auto OutOfBoundsMemoryAccess = runtime::TrapCode::OutOfBoundsMemoryAccess; ///< Its code.
    inline constexpr auto IntegerDivideByZero = runtime::TrapCode::IntegerDivideByZero;         ///< Its code.
    inline constexpr auto IntegerOverflow = runtime::TrapCode::IntegerOverflow;                 ///< Its code.
    inline constexpr auto UnalignedAtomic = runtime::TrapCode::UnalignedAtomic;                 ///< Its code.
    inline constexpr auto HeapCorrupted = runtime::TrapCode::HeapCorrupted;                     ///< Its code.
    inline constexpr auto InvalidConversionToInteger =
        runtime::TrapCode::InvalidConversionToInteger; ///< Its code.

    /// A table slot's index shifted to its offset: log2 of RefSlotBytes.
    inline constexpr auto RefSlotShift = static_cast<int64_t>(std::countr_zero(RefSlotBytes));
    /// A Ref's word shifted to its address (intermediate::RefWordAddressShift), its top bit 63: ubfm's
    /// fields.
    inline constexpr auto RefAddressShift = static_cast<int64_t>(runtime::RefWordAddressShift);
    /// A function address shifted to its dispatch row's offset: log2 of sizeof(runtime::FunctionDispatch).
    inline constexpr auto DispatchRowShift =
        static_cast<int64_t>(std::countr_zero(sizeof(runtime::FunctionDispatch)));
    static_assert(std::to_underlying(runtime::RefKind::Null) == 0, "a null Ref's kind byte is 0");
    /// A function Ref's kind byte (runtime::RefKind::Func).
    inline constexpr auto FunctionKind = static_cast<int64_t>(std::to_underlying(runtime::RefKind::Func));
    /// The mask of a Ref's kind byte, which is 0 for a null one (runtime::RefKind::Null).
    inline constexpr auto RefKindMask = int64_t { 0xFF };
    /// Every bit of a Ref's word but its heap kind byte (runtime::RefWordHeapKindShift): what tells two Refs
    /// equal, whatever view of the same value each is (a logical immediate, as its int64_t).
    inline constexpr auto RefClearView =
        static_cast<int64_t>(~(uint64_t { 0xFF } << runtime::RefWordHeapKindShift));
    /// An i31's word but its payload: its kind runtime::RefKind::I31, its heap kind any's.
    inline constexpr auto RefI31Bits = static_cast<int64_t>(
        uint64_t { std::to_underlying(runtime::RefKind::I31) }
        | (uint64_t { std::to_underlying(binary::AbstractHeapType::Any) } << runtime::RefWordHeapKindShift));
    /// The top bit of an i31's 31-bit payload: ubfiz's and sbfx's field.
    inline constexpr auto I31TopBit = int64_t { 30 };
    /// Where a function's dispatch row holds its type's id (FunctionDispatchField::TypeId), a word ldr
    /// reaches.
    inline constexpr auto DispatchTypeIdOffset =
        static_cast<int32_t>(layoutOf(FunctionDispatchField::TypeId).offset);

    /// Where a table view's data word lies, its size word right above it (TableViewField).
    inline constexpr auto TableViewData = static_cast<int32_t>(layoutOf(TableViewField::Data).offset);
    /// Where a RawValue cell's second word lies: a Ref's address (runtime::RawValue's words).
    inline constexpr auto CellHighWord = static_cast<int32_t>(sizeof(runtime::RawValue::words[0]));
    /// A Ref's kinds, its kind and heap kind bytes, in the low 16 bits of its word: uxth's top bit.
    inline constexpr auto RefKindsTopBit = int64_t { 15 };
    /// Where a table view's size word lies.
    inline constexpr auto TableViewSize = static_cast<int32_t>(layoutOf(TableViewField::Size).offset);
    /// Where a memory's view holds its base.
    inline constexpr auto MemoryViewBase = static_cast<int32_t>(layoutOf(MemoryViewField::Base).offset);
    /// Where a memory's view holds its length in bytes.
    inline constexpr auto MemoryViewBytes = static_cast<int32_t>(layoutOf(MemoryViewField::Bytes).offset);
    /// Where the GC heap's view holds its base (GcHeapViewField::Base).
    inline constexpr auto GcHeapViewBase = static_cast<int32_t>(layoutOf(GcHeapViewField::Base).offset);
    /// Where it holds the active half's start.
    inline constexpr auto GcHeapViewStart =
        static_cast<int32_t>(layoutOf(GcHeapViewField::ActiveHalfStart).offset);
    /// Where it holds the heap's bound.
    inline constexpr auto GcHeapViewBound = static_cast<int32_t>(layoutOf(GcHeapViewField::Bound).offset);
    /// Where the GC heap's view holds its bump pointer (GcHeapViewField::Bump).
    /// The step word's byte that says whether the store is interrupted (runtime::Interrupter).
    inline constexpr auto InterruptByte = runtime::Interrupter::InterruptByteOffset;
    inline constexpr auto GcHeapViewBump = static_cast<int32_t>(layoutOf(GcHeapViewField::Bump).offset);
    /// Where it holds the limit of the inline allocations' window.
    inline constexpr auto GcHeapViewLimit = static_cast<int32_t>(layoutOf(GcHeapViewField::Limit).offset);
    static_assert(std::has_single_bit(runtime::AllocationStepBytes),
                  "an allocation's step is a shift of its bytes");
    /// An allocation's bytes rounded up to its steps (D5): AllocationStepBytes − 1 added, then this shift
    /// right.
    inline constexpr auto AllocationStepShift =
        static_cast<int64_t>(std::countr_zero(runtime::AllocationStepBytes));
    /// AllocationStepBytes − 1: the bytes rounded up to a step.
    inline constexpr auto AllocationStepRounding = static_cast<int64_t>(runtime::AllocationStepBytes - 1);
    /// A new struct's Ref word but its address: its kind runtime::RefKind::Struct, viewed by any (D2).
    inline constexpr auto StructKindBits = static_cast<int64_t>(
        uint64_t { std::to_underlying(runtime::RefKind::Struct) }
        | (uint64_t { std::to_underlying(binary::AbstractHeapType::Any) } << runtime::RefWordHeapKindShift));
    /// A new array's: its kind runtime::RefKind::Array, viewed by any.
    inline constexpr auto ArrayKindBits = static_cast<int64_t>(
        uint64_t { std::to_underlying(runtime::RefKind::Array) }
        | (uint64_t { std::to_underlying(binary::AbstractHeapType::Any) } << runtime::RefWordHeapKindShift));
    /// A function Ref's word but its address: its kind runtime::RefKind::Func, its heap kind func's.
    inline constexpr auto RefFuncBits = static_cast<int64_t>(
        uint64_t { std::to_underlying(runtime::RefKind::Func) }
        | (uint64_t { std::to_underlying(binary::AbstractHeapType::Func) } << runtime::RefWordHeapKindShift));

    // A cast's and array.copy's (#541's L0).
    /// Where the GC heap's view holds its zero word, which a cast reads for a referent of no TypeId: an add
    /// immediate.
    inline constexpr auto GcHeapViewZero = static_cast<int32_t>(layoutOf(GcHeapViewField::Zero).offset);
    /// Where it holds the supertype displays (runtime::DisplayEntry, one per TypeId).
    inline constexpr auto GcHeapViewDisplays =
        static_cast<int32_t>(layoutOf(GcHeapViewField::Displays).offset);
    /// Where a display entry holds its depth.
    inline constexpr auto DisplayDepth = static_cast<int32_t>(layoutOf(DisplayEntryField::Depth).offset);
    /// Where it holds its ancestors' TypeIds.
    inline constexpr auto DisplayAncestors =
        static_cast<int32_t>(layoutOf(DisplayEntryField::Ancestors).offset);
    /// A TypeId shifted to its display entry's offset: log2 of sizeof(runtime::DisplayEntry).
    inline constexpr auto DisplayEntryShift =
        static_cast<int64_t>(std::countr_zero(sizeof(runtime::DisplayEntry)));
    /// A TypeId's bytes: the scale of an ancestor's index.
    inline constexpr auto TypeIdBytes = static_cast<uint8_t>(sizeof(runtime::TypeId));
    /// A struct Ref's kind byte (runtime::RefKind::Struct), an array's the next.
    inline constexpr auto StructKind = static_cast<int64_t>(std::to_underlying(runtime::RefKind::Struct));
    /// An object's header end past its offset: the reach a cast checks.
    inline constexpr auto ObjectHeaderEnd = static_cast<int64_t>(garbagecollection::ObjectHeaderBytes);
    /// An array's header end past its offset: where its element 0 lies.
    inline constexpr auto ArrayHeaderEnd = static_cast<int64_t>(garbagecollection::ArrayHeaderBytes);
    static_assert(GcHeapViewZero < 4096 && ObjectHeaderEnd < 4096 && ArrayHeaderEnd < 4096
                      && DispatchTypeIdOffset < 4096,
                  "a cast's and array.copy's constant offsets are add immediates");
    static_assert(std::to_underlying(runtime::RefKind::Array)
                      == std::to_underlying(runtime::RefKind::Struct) + 1,
                  "an object's kinds are adjacent: one unsigned compare tells them");
    inline constexpr auto General20 = machine::Slot::General20; ///< A General temporary.
    inline constexpr auto General21 = machine::Slot::General21; ///< A General temporary.
    inline constexpr auto General22 = machine::Slot::General22; ///< A General temporary.
    inline constexpr auto General23 = machine::Slot::General23; ///< A General temporary.
    inline constexpr auto General24 = machine::Slot::General24; ///< A General temporary.
    inline constexpr auto General25 = machine::Slot::General25; ///< A General temporary.
    inline constexpr auto General26 = machine::Slot::General26; ///< A General temporary.
    inline constexpr auto General27 = machine::Slot::General27; ///< A General temporary.
    inline constexpr auto General28 = machine::Slot::General28; ///< A General temporary.
    inline constexpr auto General29 = machine::Slot::General29; ///< A General temporary.
    inline constexpr auto General30 = machine::Slot::General30; ///< A General temporary.
    inline constexpr auto General31 = machine::Slot::General31; ///< A General temporary.
    inline constexpr auto General32 = machine::Slot::General32; ///< A General temporary.
    inline constexpr auto General33 = machine::Slot::General33; ///< A General temporary.
    inline constexpr auto General34 = machine::Slot::General34; ///< A General temporary.
    inline constexpr auto General35 = machine::Slot::General35; ///< A General temporary.
    inline constexpr auto General36 = machine::Slot::General36; ///< A General temporary.
    inline constexpr auto General37 = machine::Slot::General37; ///< A General temporary.
    inline constexpr auto General38 = machine::Slot::General38; ///< A General temporary.

    // The widths a pseudo-instruction's width operand names.
    inline constexpr auto W32 = static_cast<int64_t>(std::to_underlying(OperandWidth::W32)); ///< 32 bits.
    inline constexpr auto X64 = static_cast<int64_t>(std::to_underlying(OperandWidth::X64)); ///< 64 bits.

    /// @p slot, written.
    constexpr machine::StepOperand def(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::Def };
    }

    /// @p slot, read.
    constexpr machine::StepOperand use(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::Use };
    }

    /// @p slot, read and written.
    consteval machine::StepOperand useDef(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::UseDef };
    }

    /// @p slot, written before the step's uses are read.
    consteval machine::StepOperand early(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::Early };
    }

    /// The immediate @p value.
    constexpr machine::StepOperand imm(int64_t value) noexcept
    {
        return { .slot = machine::Slot::Immediate,
                 .role = machine::Role::Value,
                 .value = static_cast<int32_t>(value) };
    }

    /// The row constant @p constant (RowConstantTable), a 64-bit immediate.
    consteval machine::StepOperand rowConstant(RowConstant constant) noexcept
    {
        return { .slot = machine::Slot::Pool,
                 .role = machine::Role::Value,
                 .value = std::to_underlying(constant) };
    }

    /// The registers a call of @p convention clobbers, as one operand (Slot::Clobber, #541's L2): what a
    /// poll's slow path keeps.
    consteval machine::StepOperand clobber(machine::Convention convention) noexcept
    {
        return { .slot = machine::Slot::Clobber,
                 .role = machine::Role::Value,
                 .value = std::to_underlying(convention) };
    }

    /// The General register @p reg itself, read: the stack pointer or a pinned register (#541's L4).
    consteval machine::StepOperand physicalUse(GeneralRegister reg) noexcept
    {
        return { .slot = machine::Slot::Physical,
                 .role = machine::Role::Use,
                 .value = std::to_underlying(reg) };
    }

    /// The stack offset of the iteration's element under @p transform, as an immediate (#541's L4).
    consteval machine::StepOperand locationOf(
        ImmediateTransform transform = ImmediateTransform::AsIs) noexcept
    {
        auto operand = machine::iterationLocation();
        operand.b = std::to_underlying(transform);
        return operand;
    }

    /// The memory operand at the iteration's element's stack offset from @p base, or from the stack pointer
    /// for Slot::None (#541's L4), @p past bytes on.
    consteval machine::StepOperand memoryAtLocation(machine::Slot base = machine::Slot::None,
                                                    int32_t past = 0) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(machine::Slot::IterationLocation),
                 .value = past };
    }

    /// A ForEach over the elements of @p rule, up to the next endForEach() (machine::forEachOperand()).
    constexpr RowStep forEachOf(machine::SpreadRule rule) noexcept
    {
        return RowStep { machine::forEachOperand(rule) };
    }

    /// The end of the open forEachOf().
    constexpr RowStep endForEach() noexcept
    {
        return RowStep { machine::endForEach() };
    }

    /// The condition @p condition.
    consteval machine::StepOperand cond(ConditionCode condition) noexcept
    {
        return { .slot = machine::Slot::Condition,
                 .role = machine::Role::Value,
                 .value = std::to_underlying(condition) };
    }

    /// The condition of the comparison the row folds, whose flags are set before the row's first step.
    consteval machine::StepOperand foldedCondition() noexcept
    {
        return { .slot = machine::Slot::Condition,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(ConditionSource::Folded) };
    }

    /// The inverse of the condition of the comparison the row folds (foldedCondition()).
    consteval machine::StepOperand foldedInverseCondition() noexcept
    {
        return { .slot = machine::Slot::Condition,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(ConditionSource::FoldedInverse) };
    }

    /// The IR instruction's immediate @p which, under @p transform.
    consteval machine::StepOperand immediateOf(
        uint8_t which, ImmediateTransform transform = ImmediateTransform::AsIs) noexcept
    {
        return { .slot = machine::Slot::InstructionImmediate,
                 .role = machine::Role::Value,
                 .a = which,
                 .b = std::to_underlying(transform),
                 .value = std::to_underlying(ImmediateSource::Immediate) };
    }

    /// The selector's value @p which of the instruction (SelectedValue), under @p transform.
    consteval machine::StepOperand selectedOf(
        SelectedValue which, ImmediateTransform transform = ImmediateTransform::AsIs) noexcept
    {
        return { .slot = machine::Slot::InstructionImmediate,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(which),
                 .b = std::to_underlying(transform),
                 .value = std::to_underlying(ImmediateSource::Selected) };
    }

    /// The memory operand [@p base], a fault site (FaultSiteMemory): an access of a guard-page address.
    consteval machine::StepOperand faultSiteAt(machine::Slot base) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(machine::Slot::None),
                 .value = FaultSiteMemory };
    }

    /// The memory operand [@p base, #displacement], the displacement the selector's value @p which of the
    /// instruction under @p transform (DisplacementFromSelected).
    consteval machine::StepOperand memoryAtSelected(
        machine::Slot base,
        SelectedValue which,
        ImmediateTransform transform = ImmediateTransform::AsIs) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(machine::Slot::None),
                 .value = DisplacementFromSelected | std::to_underlying(which)
                          | (std::to_underlying(transform) << DisplacementTransformShift) };
    }

    /// @p operand, a fault site (FaultSiteMemory) besides: an access of a guard-page address.
    consteval machine::StepOperand faultSite(machine::StepOperand operand) noexcept
    {
        operand.value |= FaultSiteMemory;
        return operand;
    }

    /// The memory operand [@p base, @p index, uxtw]: a 32-bit index zero-extended (IndexZeroExtended).
    consteval machine::StepOperand indexedAtWord(machine::Slot base, machine::Slot index) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(index),
                 .value = IndexZeroExtended };
    }

    /// The trap code the IR instruction carries as its immediate @p which: a Trap step's second operand
    /// (trap(Pseudo, …)).
    consteval machine::StepOperand trapCodeOf(uint8_t which) noexcept
    {
        return immediateOf(which, ImmediateTransform::TrapCode);
    }

    /// The memory operand [@p base, #displacement], the displacement the IR instruction's immediate @p which:
    /// a Memory slot without an index (Slot::None), whose `value` names the immediate
    /// (DisplacementFromImmediate).
    consteval machine::StepOperand memoryAt(machine::Slot base,
                                            uint8_t which,
                                            ImmediateTransform transform = ImmediateTransform::AsIs) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(machine::Slot::None),
                 .value = DisplacementFromImmediate | which
                          | (std::to_underlying(transform) << DisplacementTransformShift) };
    }

    /// The memory operand [@p base, @p index]: a Memory slot of an index, no displacement (a register-offset
    /// form's).
    consteval machine::StepOperand indexedAt(machine::Slot base, machine::Slot index) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(index) };
    }

    /// The memory operand [@p base, @p index, lsl #log2(@p scale)]: an index of @p scale bytes an element
    /// (IndexScale, #541's L0), the bits of `value` an index's operand has no displacement in.
    consteval machine::StepOperand indexedAt(machine::Slot base, machine::Slot index, uint8_t scale) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(index),
                 .value = scale };
    }

    /// The instance context's @p field: [x27, #offset] (PinnedContextMemory).
    consteval machine::StepOperand contextAt(InstanceContextField field) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(machine::Slot::None),
                 .b = std::to_underlying(machine::Slot::None),
                 .value = PinnedContextMemory | static_cast<int32_t>(layoutOf(field).offset) };
    }

    /// The execution state's @p field: [x28, #offset] (PinnedStateMemory).
    consteval machine::StepOperand stateAt(ExecutionStateField field) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(machine::Slot::None),
                 .b = std::to_underlying(machine::Slot::None),
                 .value = PinnedStateMemory | static_cast<int32_t>(layoutOf(field).offset) };
    }

    /// The execution state's context slot the instruction's immediate @p which names: [x28, #offset]
    /// (PinnedStateMemory of an immediate's displacement, ImmediateTransform::ContextSlotOffset).
    consteval machine::StepOperand contextSlotAt(uint8_t which) noexcept
    {
        auto operand = memoryAt(machine::Slot::None, which, ImmediateTransform::ContextSlotOffset);
        operand.value |= PinnedStateMemory;
        return operand;
    }

    /// The memory operand [@p base, #@p displacement]: a Memory slot without an index, of a constant
    /// displacement, never negative and below MemoryFlags' lowest bit.
    consteval machine::StepOperand memoryAtOffset(machine::Slot base, int32_t displacement) noexcept
    {
        return { .slot = machine::Slot::Memory,
                 .role = machine::Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(machine::Slot::None),
                 .value = displacement };
    }

    /// The constant the IR instruction's operand @p which holds (a folded constant), or the folded
    /// instruction's (Folded0, Folded1), under @p transform.
    consteval machine::StepOperand constantOf(machine::Slot which, ImmediateTransform transform) noexcept
    {
        auto const isFolded = which == machine::Slot::Folded0 || which == machine::Slot::Folded1;
        auto const position =
            isFolded
                ? FoldedConstantBase + std::to_underlying(which) - std::to_underlying(machine::Slot::Folded0)
                : std::to_underlying(which) - std::to_underlying(machine::Slot::Operand0);
        return { .slot = machine::Slot::InstructionImmediate,
                 .role = machine::Role::Value,
                 .a = static_cast<uint8_t>(position),
                 .b = std::to_underlying(transform),
                 .value = std::to_underlying(ImmediateSource::OperandConstant) };
    }

    /// The field @p transform (FoldedShiftType or FoldedShiftAmount) of the shift the row folds: Folded0
    /// shifted by Folded1's constant.
    consteval machine::StepOperand foldedShift(ImmediateTransform transform) noexcept
    {
        return constantOf(machine::Slot::Folded1, transform);
    }

    /// A step of @p kind and @p form of @p operands.
    constexpr RowStep stepOf(machine::StepKind kind,
                             uint16_t form,
                             std::initializer_list<machine::StepOperand> operands) noexcept
    {
        auto result = RowStep {};
        result.step.kind = kind;
        result.step.form = form;
        result.step.count = static_cast<uint8_t>(operands.size());
        // A loop, not std::ranges::copy(): StepRowTable makes every row in one constant evaluation.
        auto copied = std::size_t { 0 };
        for (auto const& operand: operands)
            result.step.operands[copied++] = operand;
        return result;
    }

    /// The instruction @p form of @p operands, its destination first.
    consteval RowStep instruction(Mnemonic form,
                                  std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Instruction, std::to_underlying(form), operands);
    }

    /// The selection row's main form of @p operands (machine::rowForm(), #528's E2): one row of steps serves
    /// every selection row of its shape, each naming its own form (emitters::steps(row, form)).
    consteval RowStep rowForm(std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return RowStep { machine::rowForm(operands) };
    }

    /// The block's successors set to none, a trap's (machine::setEdges(), #541's E14).
    consteval RowStep setEdges() noexcept
    {
        return RowStep { machine::setEdges() };
    }

    /// The selection row's alternate form of @p operands (machine::rowAlternate()).
    consteval RowStep rowAlternate(std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return RowStep { machine::rowAlternate(operands) };
    }

    /// The pseudo-instruction @p form of @p operands.
    consteval RowStep pseudo(Pseudo form, std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Pseudo, std::to_underlying(form), operands);
    }

    /// Writes @p value, an immediate, into operand @p position of the function's Entry pseudo-instruction
    /// (machine::entryOperand(), #541's E17).
    consteval RowStep entryOperandOf(uint8_t position, machine::StepOperand value) noexcept
    {
        return { machine::entryOperand(position, value) };
    }

    /// The trap site @p form of @p code: its condition, the code, then the rest of @p operands.
    consteval RowStep trap(Pseudo form,
                           runtime::TrapCode code,
                           std::initializer_list<machine::StepOperand> operands) noexcept
    {
        auto result = stepOf(machine::StepKind::Trap, std::to_underlying(form), operands);
        result.step.trap = code;
        return result;
    }

    /// The trap site @p form of the code the instruction carries: @p operands as written, its condition or
    /// tested register first, then the code (trapCodeOf()), then the rest.
    consteval RowStep trap(Pseudo form, std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Trap, std::to_underlying(form), operands);
    }

    /// The result bound to @p operands, emitting nothing: def(Result), then its base, its index and its
    /// offset (an InstructionImmediate) for a guarded address, or else the registers that hold the
    /// instruction's results, in order.
    consteval RowStep bind(std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Bind, 0, operands);
    }

    /// The result bound to no register of its own, under the facts the step is conditioned on: the accesses
    /// fold its address (CheckMemory's AddressFolded), a load before holds it (LoadContext's
    /// ContextValueBound), or a stub call has none (CallStub's unless HasResult). Only such a condition may
    /// say so (stepRowsAreWellFormed()): a row of an instruction that never has a result is listed in
    /// ResultlessStepRows instead, and defines none.
    consteval RowStep resultInNoRegister() noexcept
    {
        return bind({ def(Result) });
    }

    /// The value of @p slot, which a Derive step reads without reading its register.
    consteval machine::StepOperand valueOf(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::Value };
    }

    /// The register @p derivation gives @p operands' last, into their first: def(slot), then the value it
    /// reads.
    constexpr RowStep derive(Derivation derivation,
                             std::initializer_list<machine::StepOperand> operands) noexcept
    {
        auto result = stepOf(machine::StepKind::Derive, 0, operands);
        result.step.derive = std::to_underlying(derivation);
        return result;
    }

    /// cset of @p condition into the result: csinc of the zero register on its inverse, a comparison row's
    /// last step (comparisonConditionOf()).
    consteval RowStep cset(ConditionCode condition) noexcept
    {
        return instruction(CsincW, { def(Result), use(Zero), use(Zero), cond(*inverse(condition)) });
    }

    /// A new register for @p slot, created before the step that defines it (Derivation::Reserved): where the
    /// register's definition follows a register created after it.
    constexpr RowStep reserve(machine::Slot slot) noexcept
    {
        return derive(Derivation::Reserved, { imm(std::to_underlying(slot)) });
    }

    /// The register of the instruction's operand @p position into @p slot, made where the selector has not
    /// made it yet (Derivation::OperandRegister): an operand past the four operand slots, read where the C++
    /// a row replaced read it (#541's L0).
    constexpr RowStep operandRegister(machine::Slot slot, uint8_t position) noexcept
    {
        return derive(Derivation::OperandRegister, { def(slot), imm(position) });
    }

    /// A call of runtime stub @p stub with @p words, each a register it reads, its value into @p result
    /// unless that is Slot::None (machine::stubCallStep(), #541's E16).
    consteval RowStep stubCall(RuntimeStub stub,
                               std::initializer_list<machine::StepOperand> words,
                               machine::Slot result = machine::Slot::None) noexcept
    {
        return RowStep { machine::stubCallStep(stub, words, result) };
    }

    /// A constant into a register the register allocator may materialize again: def(slot), its value, its
    /// width (W32 or X64), as Pseudo::MoveConstant.
    consteval RowStep constant(std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Constant, std::to_underlying(Pseudo::MoveConstant), operands);
    }
} // namespace stepRows

/// A row of StepRows.def: one enumerator per row, in its order.
enum class StepRowId : uint16_t
{
#define ISOLINE_ARM64_STEP_ROW(name, ...) name,
#include <isoline/compiler/arm64/StepRows.def>
#undef ISOLINE_ARM64_STEP_ROW
};

static_assert(MnemonicCount < machine::RowFormFirstValue && PseudoCount < machine::RowFormFirstValue,
              "a Mnemonic or Pseudo must not take the values that name a selection row's forms");

/// The rows of instructions without a result (machine::RowResult::None), and the rows of a call's, whose
/// results a spread names (SpreadRule::Results): no step of theirs defines Slot::Result, which
/// machine::isWellFormed() checks, as x86-64's StepInterpreter.hpp does.
inline constexpr auto ResultlessStepRows = std::to_array<StepRowId>({
    StepRowId::CheckAlignment,
    StepRowId::AtomicStore,
    StepRowId::Fence,
    StepRowId::Store,
    StepRowId::StoreRegisterOffset,
    StepRowId::StoreGuardPage,
    StepRowId::StoreTableElement,
    StepRowId::StoreGlobal,
    StepRowId::ContextSlotSet32,
    StepRowId::ContextSlotSet64,
    StepRowId::StoreLane,
    StepRowId::StoreField,
    StepRowId::Jump,
    StepRowId::Switch,
    StepRowId::Branch,
    StepRowId::BranchBitTest,
    StepRowId::BranchZeroTest,
    StepRowId::CompareBranch,
    StepRowId::Trap,
    StepRowId::TrapIf,
    StepRowId::TrapIfCompare,
    StepRowId::EntryPoll,
    StepRowId::MemoryCheckShares,
    StepRowId::ArrayCheck,
    StepRowId::SourceArrayCheck,
    StepRowId::StoreContext,
    StepRowId::TrapCountdown,
    StepRowId::PollStored,
    StepRowId::EnterFrameAtEntry,
    StepRowId::EnterFrame,
    StepRowId::LeaveFrame,
    StepRowId::ImportRow,
    StepRowId::SaveContext,
    StepRowId::PassArguments,
    StepRowId::PassResultArea,
    StepRowId::Call,
    StepRowId::CallImport,
    StepRowId::CallThroughRow,
    StepRowId::LoadResults,
    StepRowId::RestoreContext,
    StepRowId::Return,
    StepRowId::LoadTailCountdown,
    StepRowId::TailCall,
    StepRowId::TailCallImport,
    StepRowId::TailCallThroughRow,
    StepRowId::PassPayload,
    StepRowId::Throw,
    StepRowId::ThrowReference,
    StepRowId::CaughtValue,
});

/// The most steps one arm64 row has: machine::MaxSteps, which a cast's (TestCast) and array.copy's inline
/// path reach (#541's L0).
inline constexpr auto MaxRowSteps = machine::MaxSteps;

/// What the selector passes a row besides the instruction's operands, immediates and constants.
enum class SelectorInputs : uint8_t
{
    None, ///< Nothing.
    Heap, ///< The GC heap of the heapBase its operand 0 is, and the block's check of its object.
    /// Those, and the block's check of the array of its operand 3 (array.copy's source, #541's L0).
    HeapAndSource,
};

/// The operand whose array a Derive step of Derivation::CheckedObject or ArrayLength names by an Immediate
/// last (array.copy's source, StepInputs::sourceChecked), and the SourceArrayCheck row checks (#541's L0).
inline constexpr auto SourceArrayOperand = uint8_t { 3 };

/// One row of StepRows.def.
struct StepRow
{
    StepRowId row;                                   ///< The row; equal to its index.
    std::array<machine::Step, MaxRowSteps> steps {}; ///< Its steps; the first count used.
    uint8_t count = 0;                               ///< How many steps.
    machine::Facts named {};                         ///< Every fact a step of it names.
    /// Bit k for each instruction operand k a step reads as a register, bit FoldedConstantBase + j for the
    /// folded instruction's operand j.
    uint8_t operandRegisters = 0;
    /// Folded where a step reads the condition of a comparison the row folds, whose flags the selector sets
    /// before the first step; else AsWritten.
    ConditionSource conditions = ConditionSource::AsWritten;
    /// Single where it is one plain instruction, which the selector emits without the step loop's inputs.
    machine::StepRowShape shape = machine::StepRowShape::Steps;
    /// Heap where a step derives the GC heap's registers or the block's check of an object
    /// (Derivation::HeapOf, CheckedObject), which the selector passes (StepInputs::heap, checked);
    /// HeapAndSource where one names operand 3's array too (StepInputs::sourceChecked); else None.
    SelectorInputs inputs = SelectorInputs::None;
    bool namesEdges = false; ///< machine::namesEdges() of its steps: the selector makes the edges (#541).
    machine::RowResult result = machine::RowResult::Defined; ///< Whether its instruction has a result.
    /// Bit k for each SelectedValue k a step reads (an InstructionImmediate of ImmediateSource::Selected):
    /// the selector computes those of TypeSectionSelectedValues only for a row that reads them (#541's L0).
    uint16_t selected = 0;

    /// @return Its steps.
    [[nodiscard]] constexpr std::span<machine::Step const> used() const noexcept
    {
        return std::span { steps }.first(count);
    }
};

/// The derivations that read the GC heap's registers or the block's check of an object (StepInputs::heap,
/// checked), which the selector passes a row of one (SelectorInputs::Heap).
inline constexpr auto HeapDerivations = std::to_array<uint16_t>({
    std::to_underlying(Derivation::HeapOf),
    std::to_underlying(Derivation::CheckedObject),
    std::to_underlying(Derivation::HeapBase),
    std::to_underlying(Derivation::HeapBound),
    std::to_underlying(Derivation::ArrayLength),
    std::to_underlying(Derivation::ArrayRelative),
});

/// The row @p name of @p steps.
consteval StepRow stepRowOf(StepRowId name, std::initializer_list<RowStep> steps) noexcept
{
    auto row =
        StepRow { .row = name,
                  .count = static_cast<uint8_t>(steps.size()),
                  .result = std::ranges::contains(ResultlessStepRows, name) ? machine::RowResult::None
                                                                            : machine::RowResult::Defined };
    // Copied in this loop, not by std::ranges::copy() through a transform: StepRowTable makes every row in
    // one constant evaluation, within the build's constexpr budget, where each call through a standard
    // algorithm or view costs steps (libstdc++'s more than libc++'s).
    auto copied = std::size_t { 0 };
    for (auto const& [step]: steps)
    {
        row.steps[copied++] = step;
        row.named = row.named.unitedWith(step.when).unitedWith(step.unless);
        if (step.kind == machine::StepKind::Derive && std::ranges::contains(HeapDerivations, step.derive))
        {
            auto const& last = step.operands[step.count - 1U];
            auto const namesSource =
                last.slot == machine::Slot::Immediate && std::cmp_equal(last.value, SourceArrayOperand);
            row.inputs =
                std::max(row.inputs, namesSource ? SelectorInputs::HeapAndSource : SelectorInputs::Heap);
        }
        // A Derive step reads its operand's value through its provider, not its register; SameAs, StubWord
        // and TrapsStore read its register.
        if (step.kind == machine::StepKind::Derive && step.derive != std::to_underlying(Derivation::SameAs)
            && step.derive != std::to_underlying(Derivation::StubWord)
            && step.derive != std::to_underlying(Derivation::TrapsStore))
            continue;
        for (auto const& operand: std::span { step.operands }.first(step.count))
        {
            if (operand.slot == machine::Slot::InstructionImmediate
                && std::cmp_equal(operand.value, std::to_underlying(ImmediateSource::Selected)))
                row.selected |= static_cast<uint16_t>(1U << operand.a);
            if (operand.slot == machine::Slot::Condition
                && operand.a != std::to_underlying(ConditionSource::AsWritten))
                row.conditions = ConditionSource::Folded;
            auto const slots =
                std::array { operand.slot,
                             operand.slot == machine::Slot::Memory ? static_cast<machine::Slot>(operand.a)
                                                                   : machine::Slot::None,
                             operand.slot == machine::Slot::Memory ? static_cast<machine::Slot>(operand.b)
                                                                   : machine::Slot::None };
            for (auto const slot: slots)
            {
                if (std::to_underlying(slot) >= std::to_underlying(machine::Slot::Operand0)
                    && std::to_underlying(slot) <= std::to_underlying(machine::Slot::Operand3))
                    row.operandRegisters |= static_cast<uint8_t>(
                        1U << (std::to_underlying(slot) - std::to_underlying(machine::Slot::Operand0)));
                if (slot == machine::Slot::Folded0 || slot == machine::Slot::Folded1)
                    row.operandRegisters |=
                        static_cast<uint8_t>(1U << (FoldedConstantBase + std::to_underlying(slot)
                                                    - std::to_underlying(machine::Slot::Folded0)));
            }
        }
    }
    row.shape = machine::shapeOf(row.used());
    row.namesEdges = machine::namesEdges(row.used());
    return row;
}

namespace stepRows
{
    // Each row its own constant, made in its own constant evaluation: one evaluation of every row would
    // outgrow the build's constexpr budget (Clang's -fconstexpr-steps) as rows are added, libstdc++'s first.
#define ISOLINE_ARM64_STEP_ROW(name, ...) \
    inline constexpr auto name##Row = stepRowOf(StepRowId::name, { __VA_ARGS__ });
#include <isoline/compiler/arm64/StepRows.def>
#undef ISOLINE_ARM64_STEP_ROW
} // namespace stepRows

/// Every row of StepRows.def, in StepRowId order.
inline constexpr auto StepRowTable = std::to_array<StepRow>({
#define ISOLINE_ARM64_STEP_ROW(name, ...) stepRows::name##Row,
#include <isoline/compiler/arm64/StepRows.def>
#undef ISOLINE_ARM64_STEP_ROW
});

/// The row @p row.
[[nodiscard]] constexpr StepRow const& stepRow(StepRowId row) noexcept
{
    return StepRowTable[std::to_underlying(row)];
}

/// @return Whether @p step binds the result to a guarded address: a Bind step whose last operand is the
/// offset.
[[nodiscard]] constexpr bool bindsGuardedAddress(machine::Step const& step) noexcept
{
    return step.kind == machine::StepKind::Bind && step.count == 4
           && step.operands[3].slot == machine::Slot::InstructionImmediate;
}

/// @return Whether the Trap step @p step takes its code from its second operand, an immediate the instruction
/// carries (stepRows::trapCodeOf()), rather than from its `trap`.
[[nodiscard]] constexpr bool carriesItsTrapCode(machine::Step const& step) noexcept
{
    // A trap of no condition (Pseudo::Trap) carries its code alone, as its first operand.
    auto const at = step.count == 1 ? 0 : 1;
    return step.kind == machine::StepKind::Trap && step.count >= 1
           && step.operands[at].slot == machine::Slot::InstructionImmediate
           && step.operands[at].b == std::to_underlying(ImmediateTransform::TrapCode);
}

/// @return Whether the row @p row binds its result to a guarded address (a Bind step) rather than a register.
[[nodiscard]] constexpr bool bindsAddress(StepRowId row) noexcept
{
    return std::ranges::any_of(stepRow(row).used(), bindsGuardedAddress);
}

/// @return Whether @p step is a comparison's cset (stepRows::cset()): csinc of the zero register into the
/// result.
[[nodiscard]] constexpr bool isComparisonResult(machine::Step const& step) noexcept
{
    return step.kind == machine::StepKind::Instruction && step.form == std::to_underlying(Mnemonic::CsincW)
           && step.count == 4 && step.operands[0].slot == machine::Slot::Result
           && step.operands[1].slot == ZeroSlot && step.operands[2].slot == ZeroSlot && step.when.empty()
           && step.unless.empty();
}

/// @return Whether a step of @p steps names a vector temporary: a vector sequence's.
[[nodiscard]] constexpr bool namesAVector(std::span<machine::Step const> steps) noexcept
{
    return std::ranges::any_of(steps, [](machine::Step const& step) {
        return std::ranges::any_of(std::span { step.operands }.first(step.count),
                                   [](machine::StepOperand const& operand) {
                                       return machine::slotKindOf(operand.slot) == machine::SlotKind::Vector;
                                   });
    });
}

/// The condition under which the comparison row @p row's result is 1, the inverse of its last step's (a
/// cset); none for a row that is no comparison. A branch, a trap or a select folding the comparison emits the
/// row's steps but that last one (comparisonFlagSteps()), then reads the flags under this condition. A vector
/// sequence that ends in a cset (any_true, all_true) is no comparison: its flags come of a vector's lanes,
/// and nothing folds it, as nothing folded the sequence it was before #537.
[[nodiscard]] constexpr std::optional<ConditionCode> comparisonConditionOf(StepRowId row) noexcept
{
    auto const steps = stepRow(row).used();
    if (steps.empty() || !isComparisonResult(steps.back()) || namesAVector(steps))
        return std::nullopt;
    return inverse(static_cast<ConditionCode>(steps.back().operands[3].value));
}

/// The steps of the comparison row @p row that set its flags: all but its cset (Require: a comparison).
[[nodiscard]] constexpr std::span<machine::Step const> comparisonFlagSteps(StepRowId row) noexcept
{
    auto const steps = stepRow(row).used();
    return steps.first(steps.size() - 1);
}

/// @param step A step of a row.
/// @return Whether @p step is an instruction of a form of its own that reads a scalar float register first
/// (fcmp).
[[nodiscard]] constexpr bool readsFloatFirst(machine::Step const& step) noexcept
{
    if (step.kind != machine::StepKind::Instruction || step.form >= MnemonicCount)
        return false;
    auto const slots = encodingRow(static_cast<Mnemonic>(step.form)).slots;
    return !slots.empty() && (slots[0].view == RegisterView::Single || slots[0].view == RegisterView::Double);
}

/// Whether the comparison row @p row compares floats: a step that sets its flags reads Float registers
/// (fcmp), which a float branch folds (FloatCompareIntoBranch) and an integer one does not.
[[nodiscard]] constexpr bool comparesFloats(StepRowId row) noexcept
{
    return std::ranges::any_of(comparisonFlagSteps(row), readsFloatFirst);
}

/// Whether arm64's interpreter applies every step of @p steps: none is a Copy, a ForEach or an EndForEach,
/// which machine::isWellFormed() accepts but StepInterpreter.cpp does not apply yet (it refuses them).
/// @param steps A row's steps.
/// @return Whether it has none of them.
[[nodiscard]] constexpr bool appliesEveryStepOf(std::span<machine::Step const> steps) noexcept
{
    return std::ranges::none_of(steps, [](machine::Step const& step) {
        return step.kind == machine::StepKind::Copy
               || (step.kind == machine::StepKind::ForEach && !machine::iteratesOverSpread(step));
    });
}

/// Whether @p steps bind the result to no register only under a condition (resultInNoRegister()): a Bind of
/// Slot::Result alone under no fact would say a row has no result, which ResultlessStepRows says instead.
/// @param steps A row's steps.
/// @return Whether every such Bind is conditioned on a fact.
[[nodiscard]] constexpr bool bindsNoRegisterOnlyUnderFacts(std::span<machine::Step const> steps) noexcept
{
    return std::ranges::none_of(steps, [](machine::Step const& step) {
        return step.kind == machine::StepKind::Bind && step.count == 1 && step.when.empty()
               && step.unless.empty();
    });
}

/// The well-formedness of a row of @p steps whose instruction's result is @p result: machine::isWellFormed()
/// with Derivation::Reserved as its reserving provider, whose register a later step must define.
/// @param steps A row's steps.
/// @param result Whether its instruction has a result.
/// @return What isWellFormed() finds.
[[nodiscard]] constexpr machine::WellFormedness stepRowWellFormednessOf(
    std::span<machine::Step const> steps, machine::RowResult result = machine::RowResult::Defined) noexcept
{
    return machine::isWellFormed(steps, result, std::to_underlying(Derivation::Reserved));
}

/// Whether StepRowTable's rows from index @p first, below @p last, are well formed under every combination of
/// their facts (with their RowResult and the Reserve steps' provider, as x86-64's are), of no more steps than
/// a row holds, name only facts the selector computes, bind no register only under a fact, and have only
/// steps the interpreter applies (appliesEveryStepOf()).
/// @param first The first row's index.
/// @param last The index past the last row's (clamped to the table's size).
/// @return Whether every row checked is.
[[nodiscard]] consteval bool stepRowsAreWellFormed(std::size_t first, std::size_t last) noexcept
{
    return std::ranges::all_of(
        std::views::iota(first, std::min(last, StepRowTable.size())), [](std::size_t index) {
            auto const& row = StepRowTable[index];
            return row.count <= MaxRowSteps
                   && ComputedFacts.unitedWith(machine::IterationFacts).containsAll(row.named)
                   && appliesEveryStepOf(row.used()) && bindsNoRegisterOnlyUnderFacts(row.used())
                   && stepRowWellFormednessOf(row.used(), row.result) == machine::WellFormedness::Ok;
        });
}

/// About the work stepRowsAreWellFormed() takes on @p row, in units of a step checked under one combination
/// of facts: its steps under each combination of the facts it names (2^k of k facts), its steps' operands and
/// loops checked once (about 40 units a step), and the row's own (about 100).
[[nodiscard]] consteval std::size_t checkWorkOf(StepRow const& row) noexcept
{
    auto facts = 0;
    for (auto const word: row.named.bits())
        facts += std::popcount(word);
    return (std::size_t { row.count } * ((std::size_t { 1 } << facts) + 40U)) + 100U;
}

/// The most work (checkWorkOf()) one part of the well-formedness check takes, within half the build's
/// constexpr budget (Clang's -fconstexpr-steps=1048576) under libstdc++: the dearest row (checkMemory's,
/// eight facts over 29 steps, about 8'700) and the rows beside it fit one part. 16'384 took a part to about
/// 478'000 steps once the rows were checked with their RowResult (#535) and the calls' rows came (#541's L4).
inline constexpr auto StepRowCheckWork = std::size_t { 12288 };

/// How many parts the well-formedness check runs in (StepRowCheckBounds).
inline constexpr auto StepRowCheckParts = std::size_t { 16 };

/// The bounds StepRowCheckBounds holds. A consteval function, not a lambda: MSVC calls no immediate function
/// of a lambda's own values (C7595).
[[nodiscard]] consteval std::array<std::size_t, StepRowCheckParts + 1> stepRowCheckBounds() noexcept
{
    auto bounds = std::array<std::size_t, StepRowCheckParts + 1> {};
    auto part = std::size_t { 0 };
    auto work = std::size_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, StepRowTable.size()))
    {
        auto const row = checkWorkOf(StepRowTable[index]);
        if (work > 0 && work + row > StepRowCheckWork && part + 1 < StepRowCheckParts)
        {
            bounds[++part] = index;
            work = 0;
        }
        work += row;
    }
    for (auto const rest: std::views::iota(part + 1, StepRowCheckParts + 1))
        bounds[rest] = StepRowTable.size();
    return bounds;
}

/// Where each part of the well-formedness check begins, the table's size after the last: StepRowTable cut
/// into runs of rows of at most StepRowCheckWork together (a dearer row alone), so that a row's facts and
/// steps, not its place, decide what a part holds (#528's split; #541's L9 put the table views' steps and
/// facts beside checkMemory's).
inline constexpr auto StepRowCheckBounds = stepRowCheckBounds();

/// @return Whether each part of the well-formedness check stays within StepRowCheckWork, or holds one row.
[[nodiscard]] consteval bool stepRowCheckPartsFit() noexcept
{
    for (auto const part: std::views::iota(std::size_t { 0 }, StepRowCheckParts))
    {
        auto const first = StepRowCheckBounds[part];
        auto const last = StepRowCheckBounds[part + 1];
        auto work = std::size_t { 0 };
        for (auto const index: std::views::iota(first, last))
            work += checkWorkOf(StepRowTable[index]);
        if (work > StepRowCheckWork && last - first != 1)
            return false;
    }
    return true;
}

static_assert(stepRowCheckPartsFit(),
              "every part of the well-formedness check must stay within StepRowCheckWork (or hold one row): "
              "raise StepRowCheckParts");

static_assert(stepRowsAreWellFormed(StepRowCheckBounds[0], StepRowCheckBounds[1]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 1)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[1], StepRowCheckBounds[2]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 2)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[2], StepRowCheckBounds[3]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 3)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[3], StepRowCheckBounds[4]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 4)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[4], StepRowCheckBounds[5]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 5)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[5], StepRowCheckBounds[6]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 6)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[6], StepRowCheckBounds[7]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 7)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[7], StepRowCheckBounds[8]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 8)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[8], StepRowCheckBounds[9]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 9)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[9], StepRowCheckBounds[10]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 10)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[10], StepRowCheckBounds[11]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 11)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[11], StepRowCheckBounds[12]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 12)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[12], StepRowCheckBounds[13]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 13)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[13], StepRowCheckBounds[14]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 14)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[14], StepRowCheckBounds[15]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 15)");
static_assert(stepRowsAreWellFormed(StepRowCheckBounds[15], StepRowCheckBounds[16]),
              "every row of StepRows.def must be well formed under every combination of its facts (part 16)");
static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, StepRowTable.size()),
                                  [](std::size_t index) {
                                      return std::to_underlying(StepRowTable[index].row) == index;
                                  }),
              "StepRowTable must be in StepRowId order");

} // namespace isoline::compiler::arm64
