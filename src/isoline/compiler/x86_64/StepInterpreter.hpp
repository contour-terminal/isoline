// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's rows as steps (#528): StepRows.def's rows, each a list of machine::Steps over x86-64's Mnemonics,
// and emitSteps(), which maps them onto a Writer. A row's steps make the Writer calls the C++ emitter they
// replace made, in its order: a register is created at the step that defines it, a Derive step names what a
// provider's memo keeps (Writer::zeroExtensionOf(), Writer::boundLessOf()) or keeps what the row made there,
// and a Trap step is a trap site (Writer::emitTrap()).
// The facts a row's steps test are computed once per instruction, before its first step, by the selector.

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/StubCalls.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/GcHeapView.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::x86_64
{

/// The providers of x86-64's Derive steps: each defines its step's first operand from the rest, through the
/// C++ that keeps its memo. One enumerator per row of StepProviders.def, in its order.
enum class StepProvider : uint8_t
{
#define ISOLINE_X86_64_STEP_PROVIDER(Name, ...) Name,
#include <isoline/compiler/x86_64/StepProviders.def>
#undef ISOLINE_X86_64_STEP_PROVIDER
};

/// One row of StepProviderTable.
struct StepProviderRow
{
    StepProvider provider;          ///< The provider; equal to the row's index.
    std::string_view name;          ///< Its name in StepProviders.def.
    machine::ProviderEffect effect; ///< Whether it may emit code.
    std::string_view meaning;       ///< What it defines, and from what.
};

/// Every provider of x86-64's Derive steps, at its enumerator's index (StepProviders.def).
inline constexpr auto StepProviderTable = std::to_array<StepProviderRow>({
#define ISOLINE_X86_64_STEP_PROVIDER(Name, Effect, Meaning) \
    { .provider = StepProvider::Name,                       \
      .name = #Name,                                        \
      .effect = machine::ProviderEffect::Effect,            \
      .meaning = (Meaning) },
#include <isoline/compiler/x86_64/StepProviders.def>
#undef ISOLINE_X86_64_STEP_PROVIDER
});

static_assert(machine::isProviderTable(StepProviderTable, &StepProviderRow::provider),
              "StepProviderTable must hold one row per StepProvider, at the index of its enumerator");

/// @return What @p provider does to the code.
[[nodiscard]] constexpr machine::ProviderEffect effectOf(StepProvider provider) noexcept
{
    return StepProviderTable[std::to_underlying(provider)].effect;
}

/// What IStepSelection::checkedArrayOf() gives of a block's check of an array: its registers.
struct CheckedArrayRegisters
{
    machine::VirtualRegister offset {};   ///< The array's offset in the heap (its word shifted down).
    machine::VirtualRegister relative {}; ///< The array's offset less the active half's start (D12).
    /// Its length, read from its header, where the check read it (Fact::ArrayLengthRead).
    std::optional<machine::VirtualRegister> length {};
};

/// What IStepSelection::foldedComparisonAt() gives of a comparison folded into its user: its registers and
/// its condition, its form and any immediate being the instruction's (FormChoice::FoldedComparison).
struct FoldedComparisonRegisters
{
    machine::VirtualRegister left {}; ///< The register it compares.
    /// The register it compares with, or the base of the word it reads (Fact::FoldedMemory); none for an
    /// immediate (Fact::FoldedImmediate).
    std::optional<machine::VirtualRegister> right {};
    ConditionCode condition {}; ///< True exactly when the comparison is.
};

/// The fixed displacements a row's Memory operand names that no instruction immediate holds: fields of the
/// runtime's records.
enum class FixedOffset : uint8_t
{
    None,             ///< None: the displacement is an immediate's, or none.
    TableData,        ///< runtime::TableView::data.
    TableSize,        ///< runtime::TableView::size.
    DispatchCapacity, ///< ExecutionState::dispatchCapacity.
    // The instance context's tables of the runtime's records (#540), and the records' fields.
    ContextMemories,  ///< InstanceContext::memories: the memories' views.
    MemoryViewBase,   ///< runtime::MemoryView::base.
    MemoryViewBytes,  ///< runtime::MemoryView::bytes.
    ContextTypeIds,   ///< InstanceContext::typeIds: the module's types' TypeIds.
    ContextFunctions, ///< InstanceContext::functions: the functions' addresses.
    DispatchTypeId,   ///< runtime::FunctionDispatch::typeId.
    ContextGlobals,   ///< InstanceContext::globals: the globals' cells.
    CellSecondWord,   ///< A runtime::RawValue cell's second word: a Ref's address.
    GcHeap,           ///< ExecutionState::gcHeap: the GC heap's view.
    GcHeapBase,       ///< runtime::GcHeapView::base.
    GcHeapStart,      ///< runtime::GcHeapView::activeHalfStart.
    GcHeapBound,      ///< runtime::GcHeapView::bound.
    GcHeapBump,       ///< runtime::GcHeapView::bump: where the next inline allocation starts.
    GcHeapLimit,      ///< runtime::GcHeapView::limit: where inline allocations end.
    StepsLeft,        ///< ExecutionState::stepsLeft: the stored step countdown.
    InterruptFlag,    ///< ExecutionState::interruptFlag: the step word's address.
    InterruptByte,    ///< The step word's interrupt byte (runtime::Interrupter::InterruptByteOffset).
    GcHeapZero,       ///< runtime::GcHeapView::zero: a word of 0, where no referent keeps a TypeId.
    GcHeapDisplays,   ///< runtime::GcHeapView::displays: the supertype displays, by TypeId.
    DisplayDepth,     ///< runtime::DisplayEntry::depth.
    DisplayAncestors, ///< runtime::DisplayEntry::ancestors.
    /// Less runtime::RefKind::Struct: a Ref's kind byte moved so that an object's kinds are 0 and 1.
    LessStructKind,
    ObjectHeaderEnd, ///< garbagecollection::ObjectHeaderBytes: the end of an object's header.
    ArrayHeaderEnd,  ///< garbagecollection::ArrayHeaderBytes: where an array's elements start (#541).
    LessOne,         ///< -1: the element before a count's (#541: array.copy's one-granule test).
    // The loads the code-emitting providers made, now steps (#541's L9).
    ContextTable0,  ///< InstanceContext::table0: table 0's view.
    ContextTables,  ///< InstanceContext::tables: the tables' views.
    DispatchRows,   ///< ExecutionState::dispatchRows: the store's dispatch rows.
    ArrayLength,    ///< garbagecollection::ArrayLengthOffset: an array's length in its header.
    ContextMemory0, ///< InstanceContext::memory0: memory 0's view (#541's L2).
    // A frame's accounting and a return's stores (#541's L3).
    CallDepthLeft,   ///< ExecutionState::callDepthLeft: the calls the stack has room for.
    StackValuesLeft, ///< ExecutionState::stackValuesLeft: the stack values it has room for.
    /// Where the convention passes the element the ForEach iteration over a spread takes
    /// (Slot::IterationLocation): its stack offset, which the interpreter reads.
    IterationLocation,
    /// The offset of the area a call's results in memory lie in, past its stack arguments (#541's L4): the
    /// selector's CallSpreads::resultAreaOffset, which the interpreter reads.
    CallResultArea,
    /// ExecutionState::hostScratch: the cells an exception's payload goes through (#541's L6).
    HostScratch,
    /// A word past IterationLocation: the high word of the host-scratch cell a payload's element takes
    /// (SpreadRule::Payload, #541's L6), which the interpreter reads.
    IterationLocationHigh,
};

/// Each FixedOffset's displacement, at its enumerator's index.
inline constexpr auto FixedOffsetValues = std::to_array<int64_t>({
    0,
    static_cast<int64_t>(layoutOf(TableViewField::Data).offset),
    static_cast<int64_t>(layoutOf(TableViewField::Size).offset),
    static_cast<int64_t>(layoutOf(ExecutionStateField::DispatchCapacity).offset),
    static_cast<int64_t>(layoutOf(InstanceContextField::Memories).offset),
    static_cast<int64_t>(layoutOf(MemoryViewField::Base).offset),
    static_cast<int64_t>(layoutOf(MemoryViewField::Bytes).offset),
    static_cast<int64_t>(layoutOf(InstanceContextField::TypeIds).offset),
    static_cast<int64_t>(layoutOf(InstanceContextField::Functions).offset),
    static_cast<int64_t>(layoutOf(FunctionDispatchField::TypeId).offset),
    static_cast<int64_t>(layoutOf(InstanceContextField::Globals).offset),
    static_cast<int64_t>(sizeof(runtime::RawValue) / 2),
    static_cast<int64_t>(layoutOf(ExecutionStateField::GcHeap).offset),
    static_cast<int64_t>(layoutOf(GcHeapViewField::Base).offset),
    static_cast<int64_t>(layoutOf(GcHeapViewField::ActiveHalfStart).offset),
    static_cast<int64_t>(layoutOf(GcHeapViewField::Bound).offset),
    static_cast<int64_t>(layoutOf(GcHeapViewField::Bump).offset),
    static_cast<int64_t>(layoutOf(GcHeapViewField::Limit).offset),
    static_cast<int64_t>(layoutOf(ExecutionStateField::StepsLeft).offset),
    static_cast<int64_t>(layoutOf(ExecutionStateField::InterruptFlag).offset),
    int64_t { runtime::Interrupter::InterruptByteOffset },
    static_cast<int64_t>(layoutOf(GcHeapViewField::Zero).offset),
    static_cast<int64_t>(layoutOf(GcHeapViewField::Displays).offset),
    static_cast<int64_t>(layoutOf(DisplayEntryField::Depth).offset),
    static_cast<int64_t>(layoutOf(DisplayEntryField::Ancestors).offset),
    -static_cast<int64_t>(std::to_underlying(runtime::RefKind::Struct)),
    static_cast<int64_t>(garbagecollection::ObjectHeaderBytes),
    static_cast<int64_t>(garbagecollection::ArrayHeaderBytes),
    int64_t { -1 },
    static_cast<int64_t>(layoutOf(InstanceContextField::Table0).offset),
    static_cast<int64_t>(layoutOf(InstanceContextField::Tables).offset),
    static_cast<int64_t>(layoutOf(ExecutionStateField::DispatchRows).offset),
    static_cast<int64_t>(garbagecollection::ArrayLengthOffset),
    static_cast<int64_t>(layoutOf(InstanceContextField::Memory0).offset),
    static_cast<int64_t>(layoutOf(ExecutionStateField::CallDepthLeft).offset),
    static_cast<int64_t>(layoutOf(ExecutionStateField::StackValuesLeft).offset),
    0,
    0,
    static_cast<int64_t>(layoutOf(ExecutionStateField::HostScratch).offset),
    0,
});

static_assert(FixedOffsetValues.size() == std::to_underlying(FixedOffset::IterationLocationHigh) + 1U,
              "FixedOffsetValues must hold one displacement per FixedOffset, at its enumerator's index");

static_assert(std::has_single_bit(RefSlotBytes), "a table slot is addressed by a shift");
static_assert(layoutOf(TableViewField::Size).size == 8, "checkTable's cmp reads the size as a word");

/// The base of a Memory operand that names the execution state's register (r15), not a slot's.
inline constexpr auto ExecutionStateBase = uint8_t { 0xFD };

/// The base of a Memory operand that names the instance context's register (r14), not a slot's.
inline constexpr auto InstanceContextBase = uint8_t { 0xFC };

/// The base of a Memory operand that names the stack pointer (rsp), not a slot's: a call's outgoing area
/// (#541's L4).
inline constexpr auto StackPointerBase = uint8_t { 0xFB };

/// The `b` of an OperandAddress operand that names the access through the guarded address, not the address
/// itself: the memory operand IStepSelection::accessAt() makes of it, which may fault where its guard relies
/// on the guard pages.
inline constexpr auto AccessThroughAddress = uint8_t { 1 };

/// How an InstructionImmediate operand's value is made from the instruction's immediates.
enum class ImmediateTransform : uint8_t
{
    Itself,   ///< The immediate.
    PlusNext, ///< The immediate plus the one after it (a check's offset plus its span).
    /// The immediate plus the one after it, saturated at 2^64 - 1 where the sum wraps
    /// (intermediate::staticEndOverflows()): a 64-bit memory check's end.
    SaturatedEnd,
    /// The immediate masked to a shift count of the instruction's width (StepInputs::width): & 31 or & 63.
    ShiftCount,
    /// A left rotate's count, masked to the width, as the right rotate by width - count that equals it.
    RotateLeftAsRight,
    /// Of an unsigned 32-bit division by the immediate (machine::unsignedDivision32()): the divisor less one,
    /// as a 32-bit immediate field holds it, sign-extended (a power of two's remainder mask).
    DivisorLessOne,
    DivisionShift,          ///< The division's final shift.
    DivisionMultiplier,     ///< Its multiplier, as a 32-bit immediate field holds it, sign-extended.
    DivisionMultiplierBits, ///< Its multiplier, zero-extended: a register's constant.
    Divisor,                ///< The divisor, as a 32-bit immediate field holds it, sign-extended.
    /// The immediate plus an array's header (garbagecollection::ArrayHeaderBytes): an element's end past the
    /// array's offset, of an element index 0.
    PlusArrayHeader,
    /// The immediate's bits below the next immediate, a power of two of at most 8: an offset modulo the
    /// access's span.
    LowBits,
    /// The immediate less one, a power of two of at most 8: the mask of its low bits.
    LessOne,
    /// A shuffle lane's word in its operand, (lane % 16) / 2: pextrw's immediate of the byte it names.
    WordOfLane,
    /// The immediate times a pointer's bytes: the offset of entry k of a table of pointers (the instance
    /// context's memories, tables, globals).
    TimesPointer,
    /// Not one immediate but two, spread into two operands of the step's form: the immediate, then the one
    /// the operand's `value` names (immediatePair(); a pseudo-instruction of more operands than a step
    /// holds).
    Pair,
    TimesTypeId,          ///< The immediate times a runtime::TypeId's bytes: a module type's TypeId.
    TimesFunctionAddress, ///< The immediate times a runtime::FuncAddr's bytes: a function's address.
    /// A null Ref's word of the heap kind the immediate names: RefKind::Null, the kind above it
    /// (intermediate::RefWordHeapKindShift).
    NullReference,
    HeapKindBits, ///< The heap kind the immediate names, at its place in a Ref's word.
    /// The bottom of the heap hierarchy whose top the immediate names (validate::HeapTable), at its place in
    /// a Ref's word: a converted null's view.
    BottomHeapKindBits,
    /// The steps an allocation of the immediate's bytes charges (runtime::stepsCharged() of
    /// StepCharge::PerAllocationUnit, D5).
    AllocationSteps,
    /// The reference kinds a cast to the abstract heap the immediate names passes, a null's where the
    /// immediate two after it is Nullable::Yes (kindsAcceptedBy()): bit k for RefKind k.
    KindsAccepted,
    /// What the module's type section says of the type the immediate names (StepInputs::typeValue): a cast's
    /// target's supertype depth.
    TypeValue,
    /// The shift of the type value, an array's element bytes, a power of two (#541: array.copy's count as
    /// bytes).
    ElementShift,
    /// How many elements of the type value's bytes one granule of a bulk operation's poll holds, less one
    /// (runtime::BulkPollBytes / bytes - 1, #541: array.copy's one-granule test).
    GranuleElementsLessOne,
    /// The immediate negated: a displacement below a register (#541's L9: an index-clamped check's bound -
    /// size, at most a signed 32-bit displacement's reach).
    Negated,
    // Of the function a call names by its immediate (#541's L4), as the selector's CallSpreads hold it.
    CallCodeIndex,       ///< Its code index: the function index less the module's imports.
    CallPoppedBytes,     ///< The bytes of its stack arguments its ret pops (poppedBytesOf()).
    CallContextOnReturn, ///< Whether it returns with the caller's instance context
                         ///< (machine::ContextOnReturn).
    /// How a direct tail call reaches its callee (TailJump, #541's L5): through r11 to the function's own
    /// entry, else by a jmp rel32.
    TailCallJump,
    /// The runtime stub a stub call calls (CallSpreads::stub, #541's L6): the instruction's immediate for
    /// call_stub, a throw's stub, or the stub a row's StubCall step or a stub row names; the immediate is not
    /// read.
    CallStub,
    /// The offset in the execution state of the component thread's context slot the immediate names
    /// (contextSlotOffsetOf(), #576).
    ContextSlotOffset,
};

/// What a ForEach step of x86-64's iterates over (machine::StepKind::ForEach's source), one per row of
/// IterationSourceTable.
enum class IterationSource : uint8_t
{
    /// The words of an i8x16.shuffle's result (ShuffleWordCount), word w of its lane immediates 2w and 2w +
    /// 1: each iteration's facts are shuffleWordFactsOf() of the start operand Fact::ShuffleStartsSecond
    /// names.
    ShuffleWords,
};

/// One row of IterationSourceTable.
struct IterationSourceRow
{
    IterationSource source; ///< The source; equal to the row's index.
    int32_t count;          ///< How many iterations it has: a ForEach of it names this bound.
};

/// Every iteration source, at its enumerator's index.
inline constexpr auto IterationSourceTable = std::to_array<IterationSourceRow>({
    { .source = IterationSource::ShuffleWords, .count = static_cast<int32_t>(ShuffleWordCount) },
});

static_assert(machine::isProviderTable(IterationSourceTable, &IterationSourceRow::source),
              "IterationSourceTable must hold one row per IterationSource, at the index of its enumerator");

/// @return How many iterations @p source has.
[[nodiscard]] constexpr int32_t iterationCountOf(IterationSource source) noexcept
{
    return IterationSourceTable[std::to_underlying(source)].count;
}

/// The facts of iteration @p iteration of @p source (machine::IterationFacts), of the instruction whose
/// immediates are @p immediates and of which @p facts hold.
/// @return The iteration's facts.
[[nodiscard]] constexpr machine::Facts iterationFactsOf(IterationSource source,
                                                        std::span<uint64_t const> immediates,
                                                        machine::Facts facts,
                                                        std::size_t iteration) noexcept
{
    switch (source)
    {
        case IterationSource::ShuffleWords: {
            auto const start =
                facts.contains(machine::Fact::ShuffleStartsSecond) ? uint8_t { 1 } : uint8_t { 0 };
            return shuffleWordFactsOf(shuffleLanesOf(immediates), start, iteration);
        } // uncovered(case-return-brace)
    }
    return {}; // uncovered(exhaustive-switch)
}

/// The constants a row's steps name that a step operand's 32-bit value cannot hold as the immediate the
/// handwritten code passed: an Immediate operand names one by its `a` 1 and its `value` the enumerator.
enum class WideConstant : uint8_t
{
    Bit31,               ///< 0x8000'0000, positive: i32's minimum as a xor's imm32.
    Bit63,               ///< 1 << 63: i64's minimum.
    Pairs,               ///< 0x5555'5555'5555'5555: popcnt's every other bit.
    Nibbles,             ///< 0x3333'3333'3333'3333: popcnt's every other pair of bits.
    Bytes,               ///< 0x0F0F'0F0F'0F0F'0F0F: popcnt's every other nibble.
    Ones,                ///< 0x0101'0101'0101'0101: popcnt's byte-summing multiplier.
    CanonicalNan64,      ///< 0x7FF8'0000'0000'0000: f64's canonical NaN (canonicalizeNan).
    I32TruncF32SLower,   ///< I32TruncF32S's lower bound (intermediate::TruncationBoundTable): a float's bits.
    I32TruncF32SUpper,   ///< Its upper bound.
    I32TruncF32ULower,   ///< I32TruncF32U's lower bound (intermediate::TruncationBoundTable): a float's bits.
    I32TruncF32UUpper,   ///< Its upper bound.
    I32TruncF64SLower,   ///< I32TruncF64S's lower bound (intermediate::TruncationBoundTable): a float's bits.
    I32TruncF64SUpper,   ///< Its upper bound.
    I32TruncF64ULower,   ///< I32TruncF64U's lower bound (intermediate::TruncationBoundTable): a float's bits.
    I32TruncF64UUpper,   ///< Its upper bound.
    I64TruncF32SLower,   ///< I64TruncF32S's lower bound (intermediate::TruncationBoundTable): a float's bits.
    I64TruncF32SUpper,   ///< Its upper bound.
    I64TruncF32ULower,   ///< I64TruncF32U's lower bound (intermediate::TruncationBoundTable): a float's bits.
    I64TruncF32UUpper,   ///< Its upper bound.
    I64TruncF64SLower,   ///< I64TruncF64S's lower bound (intermediate::TruncationBoundTable): a float's bits.
    I64TruncF64SUpper,   ///< Its upper bound.
    I64TruncF64ULower,   ///< I64TruncF64U's lower bound (intermediate::TruncationBoundTable): a float's bits.
    I64TruncF64UUpper,   ///< Its upper bound.
    TwoTo63F32,          ///< 2^63 as an f32's bits: an unsigned i64 truncation's split.
    TwoTo63F64,          ///< 2^63 as an f64's bits.
    Int64Maximum,        ///< 0x7FFF'FFFF'FFFF'FFFF: a saturating truncation's largest i64.
    CanonicalNanSingles, ///< 0x7FC0'0000'7FC0'0000: f32's canonical NaN in both doublewords of a quadword.
};

/// Each WideConstant's value, at its enumerator's index.
inline constexpr auto WideConstantValues = std::to_array<uint64_t>({
    uint64_t { 0x8000'0000 },
    uint64_t { 1 } << 63U,
    uint64_t { 0x5555'5555'5555'5555 },
    uint64_t { 0x3333'3333'3333'3333 },
    uint64_t { 0x0F0F'0F0F'0F0F'0F0F },
    uint64_t { 0x0101'0101'0101'0101 },
    uint64_t { 0x7FF8'0000'0000'0000 },
    intermediate::truncationBoundsOf(intermediate::Operation::I32TruncF32S).value().lower,
    intermediate::truncationBoundsOf(intermediate::Operation::I32TruncF32S).value().upper,
    intermediate::truncationBoundsOf(intermediate::Operation::I32TruncF32U).value().lower,
    intermediate::truncationBoundsOf(intermediate::Operation::I32TruncF32U).value().upper,
    intermediate::truncationBoundsOf(intermediate::Operation::I32TruncF64S).value().lower,
    intermediate::truncationBoundsOf(intermediate::Operation::I32TruncF64S).value().upper,
    intermediate::truncationBoundsOf(intermediate::Operation::I32TruncF64U).value().lower,
    intermediate::truncationBoundsOf(intermediate::Operation::I32TruncF64U).value().upper,
    intermediate::truncationBoundsOf(intermediate::Operation::I64TruncF32S).value().lower,
    intermediate::truncationBoundsOf(intermediate::Operation::I64TruncF32S).value().upper,
    intermediate::truncationBoundsOf(intermediate::Operation::I64TruncF32U).value().lower,
    intermediate::truncationBoundsOf(intermediate::Operation::I64TruncF32U).value().upper,
    intermediate::truncationBoundsOf(intermediate::Operation::I64TruncF64S).value().lower,
    intermediate::truncationBoundsOf(intermediate::Operation::I64TruncF64S).value().upper,
    intermediate::truncationBoundsOf(intermediate::Operation::I64TruncF64U).value().lower,
    intermediate::truncationBoundsOf(intermediate::Operation::I64TruncF64U).value().upper,
    uint64_t { 0x5F00'0000 },
    uint64_t { 0x43E0'0000'0000'0000 },
    uint64_t { 0x7FFF'FFFF'FFFF'FFFF },
    uint64_t { 0x7FC0'0000'7FC0'0000 },
});

/// The `a` of an Immediate operand whose `value` is a WideConstant.
inline constexpr auto WideImmediate = uint8_t { 1 };

/// The `a` of an Immediate operand whose value is the Mnemonic of the instruction's chosen form `value`
/// (StepInputs::chosen): a compare branch's form operand (#541's L1).
inline constexpr auto ChosenFormImmediate = uint8_t { 2 };

/// The `a` of an Immediate operand that names a bulk memory operation's head (bulkHead(), #541's L7): not one
/// immediate but its memories' constants (`value` & 0xFF of the instruction's operands from 0,
/// IStepSelection::operandConstantOf()), the zero its clamps read (the function's ClampZero where `value` has
/// BulkClampedZero, else an immediate 0) and the row's constant operand (its offset span), spread into one
/// operand each.
inline constexpr auto BulkHeadImmediate = uint8_t { 3 };

/// The bit of a bulkHead()'s `value` that names the function's ClampZero as its zero.
inline constexpr auto BulkClampedZero = int32_t { 0x100 };

/// The zero a bulk memory operation's clamps read (bulkHead()).
enum class BulkZero : uint8_t
{
    Immediate, ///< An immediate 0: no clamp reads it (the Spectre guard off).
    ClampZero, ///< The function's zero constant (Writer::clampZero()).
};

/// The `a` of a Clobber operand that names the host convention's clobbers, whatever its `value`, then `b`
/// Defs of fresh General registers (a shared memory.copy's rdi and rsi, which Windows x64 keeps; #541's L7):
/// a stub call's and a bulk memory operation's (#541's L4, L7).
inline constexpr auto HostClobber = uint8_t { 1 };

/// The `b` of a Pool operand that names the pool entry of an instruction's immediate (immediatePool()), not
/// of a float constant operand's bits (floatConstantOperand()).
inline constexpr auto ImmediatePoolEntry = uint8_t { 1 };

/// The `b` of a Pool operand that names the function's V128 pool entry of a WideConstant (its `value`) in
/// both quadwords (vectorSplatPool()).
inline constexpr auto VectorPoolEntry = uint8_t { 2 };

/// The immediate an InstructionImmediate operand names by its index ConstantOperandIndex: the row's constant
/// operand (StepInputs::constant), not one of the instruction's immediates.
inline constexpr auto ConstantOperandIndex = uint8_t { 0xFE };

// A step's form that names its selection row's main form (Emission::form) or its alternate
// (Emission::alternate, an imm8 variant) rather than a Mnemonic of its own, and a Condition operand that
// names the row's condition (Emission::condition): the shared row forms of machine/Steps.hpp (#528's E2).
using machine::RowAlternateValue;
using machine::RowConditionValue;
using machine::RowFormValue;

/// The scale of a Memory operand that names the scale its selection row's pattern folds (StepInputs::scale).
inline constexpr auto PatternScale = uint8_t { 0 };

/// The scale of a Memory operand that names the instruction's immediate 0 as its scale: an array element's
/// width of 1, 2, 4 or 8 bytes.
inline constexpr auto ImmediateScale = uint8_t { 0xFF };

/// The scale of a Memory operand that names the instruction's type value (StepInputs::typeValue) as its
/// scale: an array's element bytes, 1, 2, 4 or 8 (#541: array.copy's).
inline constexpr auto TypeValueScale = uint8_t { 0xFE };

/// The value of a Condition operand that names the condition of the comparison a FoldedComparison step
/// emitted.
inline constexpr auto FoldedConditionValue = int32_t { -2 };

static_assert(MnemonicCount < machine::RowFormFirstValue,
              "a Mnemonic must not take the values that name a selection row's forms");

/// The forms beyond the selection row's two that the instruction chooses (StepInputs::chosen, the selector's
/// FormChoice): a step's form ChosenFormFirst + k names the chosen form k.
inline constexpr auto ChosenFormFirst = uint16_t { 0xFFF0 };

/// How many forms an instruction may choose beyond the selection row's two.
inline constexpr auto ChosenFormCount = std::size_t { 2 };

static_assert(MnemonicCount < ChosenFormFirst, "a Mnemonic must not take the values that name a chosen form");

/// The rows that are steps, one per row of StepRows.def.
enum class StepRowId : uint8_t
{
#define ISOLINE_X86_64_STEP_ROW(Name, ...) Name,
#include <isoline/compiler/x86_64/StepRows.def>
#undef ISOLINE_X86_64_STEP_ROW
};

/// The builders StepRows.def's rows are spelled with.
namespace rowSteps
{
    using machine::Fact;
    using machine::Facts;
    using machine::Role;
    using machine::Slot;
    using machine::Step;
    using machine::StepKind;
    using machine::StepOperand;
    // The shared builders (machine/Steps.hpp): the selection row's main form (Emission::form),
    // its alternate (Emission::alternate) and its condition (Emission::condition).
    using machine::endForEach;
    using machine::iterationIndex;
    using machine::rowAlternate;
    using machine::rowCondition;
    using machine::rowForm;
    // Edges, spreads and entry operands (#541's E14, E15, E17).
    using machine::edge;
    using machine::edgeList;
    using machine::entryOperand;
    using machine::spreadCount;
    using machine::SpreadRule;
    // A return's (#541's L3).
    using machine::forEachOperand;
    using machine::iterationOperand;
    using machine::poppedBytes;
    using machine::resultRegister;
    // A call's (#541's L4).
    using machine::spread;

    /// A step of @p kind with @p operands, applying under @p when and none of @p unless
    /// (machine::makeStep()).
    [[nodiscard]] constexpr Step stepOf(StepKind kind,
                                        uint16_t form,
                                        std::initializer_list<StepOperand> operands,
                                        Facts when,
                                        Facts unless) noexcept
    {
        return machine::makeStep(kind, form, operands, when, unless);
    }

    /// A Memory operand's displacement: none, or an InstructionImmediate of the instruction, transformed.
    struct Displacement
    {
        /// The immediate's index plus one; 0 for no displacement.
        uint8_t source = 0;
        ImmediateTransform transform = ImmediateTransform::Itself; ///< How the immediate becomes it.
        FixedOffset fixed = FixedOffset::None; ///< A fixed displacement, in place of an immediate's.
    };

    /// No displacement.
    inline constexpr auto NoDisplacement = Displacement {};

    /// The displacement of immediate @p which, through @p transform.
    [[nodiscard]] consteval Displacement displacementOf(
        uint8_t which, ImmediateTransform transform = ImmediateTransform::Itself) noexcept
    {
        return Displacement { .source = static_cast<uint8_t>(which + 1U), .transform = transform };
    }

    /// The fixed displacement @p fixed.
    [[nodiscard]] consteval Displacement fixedDisplacement(FixedOffset fixed) noexcept
    {
        return Displacement { .fixed = fixed };
    }

    /// The `value` of a Memory operand of @p scale and @p displacement: the scale in bits 0 to 7, the
    /// displacement's source in bits 8 to 15, its transform in bits 16 to 23, its FixedOffset in bits 24 to
    /// 30.
    [[nodiscard]] consteval int32_t memoryValueOf(uint8_t scale, Displacement displacement) noexcept
    {
        return static_cast<int32_t>(scale | (uint32_t { displacement.source } << 8U)
                                    | (uint32_t { std::to_underlying(displacement.transform) } << 16U)
                                    | (uint32_t { std::to_underlying(displacement.fixed) } << 24U));
    }

    /// The scale of a Memory operand's @p value (memoryValueOf()).
    [[nodiscard]] constexpr uint8_t scaleOf(int32_t value) noexcept
    {
        return static_cast<uint8_t>(static_cast<uint32_t>(value) & 0xFFU);
    }

    /// The displacement of a Memory operand's @p value (memoryValueOf()).
    [[nodiscard]] constexpr Displacement displacementOfValue(int32_t value) noexcept
    {
        auto const bits = static_cast<uint32_t>(value);
        return Displacement { .source = static_cast<uint8_t>((bits >> 8U) & 0xFFU),
                              .transform = static_cast<ImmediateTransform>((bits >> 16U) & 0xFFU),
                              .fixed = static_cast<FixedOffset>((bits >> 24U) & 0x7FU) };
    }

    /// @p slot, defined.
    [[nodiscard]] constexpr StepOperand def(Slot slot) noexcept
    {
        return { .slot = slot, .role = Role::Def };
    }

    /// @p slot, read.
    [[nodiscard]] constexpr StepOperand use(Slot slot) noexcept
    {
        return { .slot = slot, .role = Role::Use };
    }

    /// @p slot, defined before the step reads its uses (an early clobber).
    [[nodiscard]] consteval StepOperand early(Slot slot) noexcept
    {
        return { .slot = slot, .role = Role::Early };
    }

    /// The physical register @p reg, in @p role: one the step names itself, outside the allocator's.
    [[nodiscard]] consteval StepOperand physicalRegister(Gpr reg, Role role) noexcept
    {
        return { .slot = Slot::Physical,
                 .role = role,
                 .value = static_cast<int32_t>(std::to_underlying(reg)) };
    }

    /// @p slot, read and written (a two-address form's).
    [[nodiscard]] consteval StepOperand useDef(Slot slot) noexcept
    {
        return { .slot = slot, .role = Role::UseDef };
    }

    /// The memory operand [@p base + @p index × @p scale + @p displacement]; @p index Slot::None for none.
    [[nodiscard]] consteval StepOperand memory(Slot base,
                                               Slot index,
                                               uint8_t scale,
                                               Displacement displacement) noexcept
    {
        return { .slot = Slot::Memory,
                 .role = Role::Value,
                 .a = std::to_underlying(base),
                 .b = std::to_underlying(index),
                 .value = memoryValueOf(scale, displacement) };
    }

    /// The memory operand [r14 + @p displacement]: a field of the instance context.
    [[nodiscard]] consteval StepOperand instanceContextAt(Displacement displacement) noexcept
    {
        return { .slot = Slot::Memory,
                 .role = Role::Value,
                 .a = InstanceContextBase,
                 .b = std::to_underlying(Slot::None),
                 .value = memoryValueOf(1, displacement) };
    }

    /// The memory operand [r15 + @p displacement]: a field of the execution state.
    [[nodiscard]] consteval StepOperand executionStateAt(Displacement displacement) noexcept
    {
        return { .slot = Slot::Memory,
                 .role = Role::Value,
                 .a = ExecutionStateBase,
                 .b = std::to_underlying(Slot::None),
                 .value = memoryValueOf(1, displacement) };
    }

    /// The memory operand of the execution state's context slot immediate @p which names (#576).
    [[nodiscard]] consteval StepOperand contextSlotAt(uint8_t which) noexcept
    {
        return executionStateAt(displacementOf(which, ImmediateTransform::ContextSlotOffset));
    }

    /// The memory operand [rsp + @p displacement]: a slot of a call's outgoing area (#541's L4).
    [[nodiscard]] consteval StepOperand stackAt(Displacement displacement) noexcept
    {
        return { .slot = Slot::Memory,
                 .role = Role::Value,
                 .a = StackPointerBase,
                 .b = std::to_underlying(Slot::None),
                 .value = memoryValueOf(1, displacement) };
    }

    /// The condition code @p condition.
    [[nodiscard]] consteval StepOperand condition(ConditionCode condition) noexcept
    {
        return { .slot = Slot::Condition, .role = Role::Value, .value = std::to_underlying(condition) };
    }

    /// The constant @p value, an immediate of the row's own.
    [[nodiscard]] constexpr StepOperand immediateValue(int32_t value) noexcept
    {
        return { .slot = Slot::Immediate, .role = Role::Value, .value = value };
    }

    /// The constant @p constant, which no 32-bit value holds (WideConstant).
    [[nodiscard]] consteval StepOperand wideConstant(WideConstant constant) noexcept
    {
        return { .slot = Slot::Immediate,
                 .role = Role::Value,
                 .a = WideImmediate,
                 .value = std::to_underlying(constant) };
    }

    /// The condition of the comparison the row's FoldedComparison step emitted.
    [[nodiscard]] consteval StepOperand foldedCondition() noexcept
    {
        return { .slot = Slot::Condition, .role = Role::Value, .value = FoldedConditionValue };
    }

    /// The Mnemonic of the instruction's chosen form @p which (StepInputs::chosen), as an immediate.
    [[nodiscard]] consteval StepOperand chosenFormValue(uint8_t which) noexcept
    {
        return { .slot = Slot::Immediate, .role = Role::Value, .a = ChosenFormImmediate, .value = which };
    }

    /// The memory operand of the load folded into the instruction's operand @p position.
    [[nodiscard]] consteval StepOperand foldedLoad(uint8_t position) noexcept
    {
        return { .slot = Slot::FoldedLoad, .role = Role::Value, .a = position };
    }

    /// The function's pool entry of the bits of the float constant the instruction's operand @p position is
    /// (a RhsFloatConst or LhsFloatConst row's), as a memory operand (IStepSelection::floatConstantAt()).
    [[nodiscard]] consteval StepOperand floatConstantOperand(uint8_t position) noexcept
    {
        return { .slot = Slot::Pool, .role = Role::Value, .a = position };
    }

    /// The function's pool entry of the instruction's immediate @p which, its bits (a float constant's), as a
    /// memory operand.
    [[nodiscard]] consteval StepOperand immediatePool(uint8_t which) noexcept
    {
        return { .slot = Slot::Pool, .role = Role::Value, .a = which, .b = ImmediatePoolEntry };
    }

    /// The function's V128 pool entry of @p constant in both quadwords, as a memory operand.
    [[nodiscard]] consteval StepOperand vectorSplatPool(WideConstant constant) noexcept
    {
        return { .slot = Slot::Pool,
                 .role = Role::Value,
                 .b = VectorPoolEntry,
                 .value = std::to_underlying(constant) };
    }

    /// The function's zero constant, a Spectre clamp's (Writer::clampZero()).
    [[nodiscard]] consteval StepOperand clampZero() noexcept
    {
        return { .slot = Slot::ClampZero, .role = Role::Value };
    }

    /// The instruction's immediate @p which, through @p transform.
    [[nodiscard]] consteval StepOperand immediateOf(
        uint8_t which, ImmediateTransform transform = ImmediateTransform::Itself) noexcept
    {
        return { .slot = Slot::InstructionImmediate,
                 .role = Role::Value,
                 .a = which,
                 .b = std::to_underlying(transform) };
    }

    /// The instruction's immediate @p which + @p stride × the index of the ForEach iteration that reads it,
    /// through @p transform.
    [[nodiscard]] consteval StepOperand iterationImmediateOf(
        uint8_t which, int32_t stride, ImmediateTransform transform = ImmediateTransform::Itself) noexcept
    {
        return { .slot = Slot::IterationImmediate,
                 .role = Role::Value,
                 .a = which,
                 .b = std::to_underlying(transform),
                 .value = stride };
    }

    /// A ForEach over @p source's iterations (its IterationSourceTable count), carrying, where @p carry is
    /// not Slot::None, the register @p next holds at the end of an iteration that defines it into @p carry.
    [[nodiscard]] consteval Step forEachOf(IterationSource source,
                                           Slot carry = Slot::None,
                                           Slot next = Slot::None) noexcept
    {
        return machine::forEach(std::to_underlying(source), iterationCountOf(source), carry, next);
    }

    /// @p slot bound to the register @p from names, emitting nothing.
    [[nodiscard]] consteval Step alias(Slot slot, Slot from, Facts when = {}, Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Bind, 0, { def(slot), use(from) }, when, unless);
    }

    /// The instruction's immediates @p first and @p second, spread into two operands of the step's form
    /// (ImmediateTransform::Pair).
    [[nodiscard]] consteval StepOperand immediatePair(uint8_t first, uint8_t second) noexcept
    {
        return { .slot = Slot::InstructionImmediate,
                 .role = Role::Value,
                 .a = first,
                 .b = std::to_underlying(ImmediateTransform::Pair),
                 .value = second };
    }

    /// The instruction's chosen form @p which (StepInputs::chosen) of @p operands, in its encoding row's
    /// order.
    [[nodiscard]] consteval Step chosenForm(uint8_t which,
                                            std::initializer_list<StepOperand> operands,
                                            Facts when = {},
                                            Facts unless = {}) noexcept
    {
        return stepOf(
            StepKind::Instruction, static_cast<uint16_t>(ChosenFormFirst + which), operands, when, unless);
    }

    /// The instruction @p form of @p operands, in its encoding row's order.
    [[nodiscard]] consteval Step instruction(Mnemonic form,
                                             std::initializer_list<StepOperand> operands,
                                             Facts when = {},
                                             Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Instruction, std::to_underlying(form), operands, when, unless);
    }

    /// The row's constant operand (StepInputs::constant), through @p transform.
    [[nodiscard]] consteval StepOperand constantOperand(
        ImmediateTransform transform = ImmediateTransform::Itself) noexcept
    {
        return immediateOf(ConstantOperandIndex, transform);
    }

    /// A branch to a trap site of @p code on @p cc (Pseudo::TrapIf).
    [[nodiscard]] consteval Step trapIf(ConditionCode cc,
                                        runtime::TrapCode code,
                                        Facts when = {},
                                        Facts unless = {}) noexcept
    {
        auto step = stepOf(StepKind::Trap, 0, { condition(cc) }, when, unless);
        step.trap = code;
        return step;
    }

    /// A branch to a trap site on @p cc (Pseudo::TrapIf), its code the instruction's immediate @p which.
    [[nodiscard]] consteval Step trapIfCode(ConditionCode cc,
                                            uint8_t which,
                                            Facts when = {},
                                            Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Trap, 0, { condition(cc), immediateOf(which) }, when, unless);
    }

    /// A branch to a trap site on the condition of the comparison the row's FoldedComparison step emitted
    /// (Pseudo::TrapIf), its code the instruction's immediate @p which (#541's L1).
    [[nodiscard]] consteval Step trapIfFoldedCode(uint8_t which) noexcept
    {
        return stepOf(StepKind::Trap, 0, { foldedCondition(), immediateOf(which) }, {}, {});
    }

    /// An unconditional trap site of the code the instruction's immediate @p which names (Pseudo::Trap): a
    /// Trap step of no condition (#541's L1).
    [[nodiscard]] consteval Step trapAlways(uint8_t which) noexcept
    {
        return stepOf(StepKind::Trap, 0, { immediateOf(which) }, {}, {});
    }

    /// The registers a call of @p convention clobbers, as one operand (Slot::Clobber, #541's L2).
    [[nodiscard]] consteval StepOperand clobber(machine::Convention convention) noexcept
    {
        return { .slot = Slot::Clobber, .role = Role::Value, .value = std::to_underlying(convention) };
    }

    /// @p slot bound to the register of the iteration's element, which a later step of the iteration then
    /// replaces (#541's L4).
    [[nodiscard]] consteval Step elementInto(Slot slot, Facts when = {}, Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Bind, 0, { def(slot), iterationOperand() }, when, unless);
    }

    /// The block's successors set to none (StepKind::SetEdges of no edges): a trap's.
    [[nodiscard]] consteval Step setEdges() noexcept
    {
        return machine::setEdges();
    }

    /// The pseudo-instruction @p form of @p operands, emitted as an instruction (Writer::emit()), not a trap
    /// site.
    [[nodiscard]] consteval Step pseudo(Pseudo form,
                                        std::initializer_list<StepOperand> operands,
                                        Facts when = {},
                                        Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Pseudo, std::to_underlying(form), operands, when, unless);
    }

    /// @p slot, a new General register holding the instruction's immediate @p which through @p transform, at
    /// 64 bits (materializeInteger()).
    [[nodiscard]] consteval Step constant(
        Slot slot, uint8_t which, ImmediateTransform transform, Facts when = {}, Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Constant,
                      std::to_underlying(IntegerWidth::Bits64),
                      { def(slot), immediateOf(which, transform) },
                      when,
                      unless);
    }

    /// @p slot, a new General register holding the instruction's immediate @p which at @p width
    /// (materializeInteger()): a 32-bit one zero-extended.
    [[nodiscard]] consteval Step constantOfWidth(IntegerWidth width,
                                                 Slot slot,
                                                 uint8_t which,
                                                 ImmediateTransform transform = ImmediateTransform::Itself,
                                                 Facts when = {},
                                                 Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Constant,
                      std::to_underlying(width),
                      { def(slot), immediateOf(which, transform) },
                      when,
                      unless);
    }

    /// @p slot, a new General register holding @p value, an Immediate operand, at @p width
    /// (materializeInteger()).
    [[nodiscard]] consteval Step constantValue(
        IntegerWidth width, Slot slot, StepOperand value, Facts when = {}, Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Constant, std::to_underlying(width), { def(slot), value }, when, unless);
    }

    /// The first of @p operands, defined by @p provider from the rest.
    [[nodiscard]] constexpr Step derive(StepProvider provider,
                                        std::initializer_list<StepOperand> operands,
                                        Facts when = {},
                                        Facts unless = {}) noexcept
    {
        auto step = stepOf(StepKind::Derive, 0, operands, when, unless);
        step.derive = std::to_underlying(provider);
        return step;
    }

    /// Creates the register of @p slot, which a later step defines, here (StepProvider::Reserve).
    [[nodiscard]] constexpr Step reserve(Slot slot, Facts when = {}, Facts unless = {}) noexcept
    {
        auto step = stepOf(StepKind::Derive, 0, { immediateValue(std::to_underlying(slot)) }, when, unless);
        step.derive = std::to_underlying(StepProvider::Reserve);
        return step;
    }

    /// Names the registers of the comparison folded into the instruction's operand @p position, @p left and
    /// @p right (None for an immediate's), and its condition (StepProvider::FoldedComparison).
    [[nodiscard]] constexpr Step foldedComparison(
        uint8_t position, Slot left, Slot right, Facts when = {}, Facts unless = {}) noexcept
    {
        auto step =
            right == Slot::None
                ? stepOf(StepKind::Derive, 0, { def(left), immediateValue(position) }, when, unless)
                : stepOf(
                      StepKind::Derive, 0, { def(left), def(right), immediateValue(position) }, when, unless);
        step.derive = std::to_underlying(StepProvider::FoldedComparison);
        return step;
    }

    /// The guarded address the instruction's operand @p position is (StepInputs::addresses), moved on by
    /// @p displacement.
    [[nodiscard]] consteval StepOperand operandAddress(uint8_t position, Displacement displacement) noexcept
    {
        return { .slot = Slot::OperandAddress,
                 .role = Role::Value,
                 .a = position,
                 .value = memoryValueOf(1, displacement) };
    }

    /// The access through the guarded address the instruction's operand @p position is, of the memory its
    /// immediate 0 names (IStepSelection::accessAt()): a fault site where its guard relies on the guard
    /// pages.
    [[nodiscard]] consteval StepOperand operandAccess(uint8_t position) noexcept
    {
        return {
            .slot = Slot::OperandAddress, .role = Role::Value, .a = position, .b = AccessThroughAddress
        };
    }

    /// @p slot, the index register of the guarded address the instruction's operand @p position is
    /// (StepProvider::AddressIndex).
    [[nodiscard]] constexpr Step addressIndex(Slot slot,
                                              uint8_t position,
                                              Facts when = {},
                                              Facts unless = {}) noexcept
    {
        auto step = stepOf(StepKind::Derive, 0, { def(slot), immediateValue(position) }, when, unless);
        step.derive = std::to_underlying(StepProvider::AddressIndex);
        return step;
    }

    /// The result, the guarded address @p address (a Memory operand, or an OperandAddress) folded into the
    /// accesses of it.
    [[nodiscard]] consteval Step bind(StepOperand address, Facts when = {}, Facts unless = {}) noexcept
    {
        return stepOf(StepKind::Bind, 0, { def(Slot::Result), address }, when, unless);
    }

    /// A Ref word less its heap kind byte: what two references compare equal by, and what a converted
    /// reference keeps of its word.
    inline constexpr auto RefWordWithoutView =
        static_cast<int32_t>(~(int64_t { 0xFF } << intermediate::RefWordHeapKindShift));

    /// The kind and heap kind of a function's Ref word: RefKind::Func, and AbstractHeapType::Func above it.
    inline constexpr auto FunctionReferenceBits = static_cast<int32_t>(
        std::to_underlying(runtime::RefKind::Func)
        | (std::to_underlying(binary::AbstractHeapType::Func) << intermediate::RefWordHeapKindShift));

    /// The kind and heap kind of an i31's Ref word: RefKind::I31, and AbstractHeapType::Any above it.
    inline constexpr auto I31ReferenceBits = static_cast<int32_t>(
        std::to_underlying(runtime::RefKind::I31)
        | (std::to_underlying(binary::AbstractHeapType::Any) << intermediate::RefWordHeapKindShift));

    /// An i31's payload: the value's low 31 bits.
    inline constexpr auto I31PayloadMask = int32_t { 0x7FFF'FFFF };

    /// Where a Ref word's address starts (intermediate::RefWordAddressShift), as a shift's immediate.
    inline constexpr auto RefAddressShift = static_cast<int32_t>(intermediate::RefWordAddressShift);

    static_assert(std::to_underlying(runtime::RefKind::Null) == 0, "a null Ref's kind byte is 0");

    /// A function's Ref kind byte (runtime::RefKind::Func): what a table slot's dispatch row is kept for.
    inline constexpr auto FunctionKind = static_cast<int32_t>(std::to_underlying(runtime::RefKind::Func));

    /// The kind and heap kind of a new struct's Ref word: RefKind::Struct, and AbstractHeapType::Any above it
    /// (D2).
    inline constexpr auto StructReferenceBits = static_cast<int32_t>(
        std::to_underlying(runtime::RefKind::Struct)
        | (std::to_underlying(binary::AbstractHeapType::Any) << intermediate::RefWordHeapKindShift));

    /// The kind and heap kind of a new array's Ref word: RefKind::Array, and AbstractHeapType::Any above it.
    inline constexpr auto ArrayReferenceBits = static_cast<int32_t>(
        std::to_underlying(runtime::RefKind::Array)
        | (std::to_underlying(binary::AbstractHeapType::Any) << intermediate::RefWordHeapKindShift));

    /// An allocation step's bytes less one (runtime::AllocationStepBytes): what ⌈bytes / step⌉ adds first.
    inline constexpr auto AllocationStepRounding = static_cast<int32_t>(runtime::AllocationStepBytes - 1);

    /// The shift that divides by an allocation step's bytes, a power of two.
    inline constexpr auto AllocationStepShift =
        static_cast<int32_t>(std::countr_zero(runtime::AllocationStepBytes));

    static_assert(std::has_single_bit(runtime::AllocationStepBytes),
                  "an allocation step's bytes are a shift");

    /// The shift that makes a TypeId its display entry's offset: an entry's 16 bytes.
    inline constexpr auto DisplayEntryShift =
        static_cast<int32_t>(std::countr_zero(sizeof(runtime::DisplayEntry)));

    /// A TypeId's bytes, as a Memory operand's scale: an ancestor's index in a display.
    inline constexpr auto TypeIdBytes = static_cast<uint8_t>(sizeof(runtime::TypeId));

    static_assert(std::has_single_bit(sizeof(runtime::DisplayEntry)), "a display entry's bytes are a shift");

    using enum machine::Slot;
    using enum machine::Fact;
    using enum ConditionCode;
    using enum StepProvider;
    using enum ImmediateTransform;
    using enum IntegerWidth;
    using enum WideConstant;
    using enum IterationSource;
    using runtime::TrapCode;

    /// The call of runtime stub @p stub with @p words, its value into @p result unless Slot::None
    /// (machine::stubCallStep()).
    [[nodiscard]] consteval Step stubCall(RuntimeStub stub,
                                          std::initializer_list<StepOperand> words,
                                          Slot result = Slot::None) noexcept
    {
        return machine::stubCallStep(stub, words, result);
    }

    /// A bulk memory operation's head (BulkHeadImmediate): the constants of its @p memories leading operands,
    /// its zero (@p zero) and its offset span.
    [[nodiscard]] consteval StepOperand bulkHead(uint8_t memories, BulkZero zero) noexcept
    {
        return { .slot = Slot::Immediate,
                 .role = Role::Value,
                 .a = BulkHeadImmediate,
                 .value = memories | (zero == BulkZero::ClampZero ? BulkClampedZero : 0) };
    }

    /// The host convention's clobbers, then @p defs Defs of fresh General registers (HostClobber).
    [[nodiscard]] consteval StepOperand hostClobber(uint8_t defs = 0) noexcept
    {
        return { .slot = Slot::Clobber, .role = Role::Value, .a = HostClobber, .b = defs };
    }

    /// @p slot, the register the I32 of the instruction's operand @p position is narrowed from
    /// (StepProvider::NarrowedOperand).
    [[nodiscard]] constexpr Step narrowedOperand(Slot slot, uint8_t position) noexcept
    {
        auto step = stepOf(StepKind::Derive, 0, { def(slot), immediateValue(position) }, {}, {});
        step.derive = std::to_underlying(StepProvider::NarrowedOperand);
        return step;
    }

    /// @p slot, the register of the instruction's operand @p position, made where the selector has not made
    /// it yet (StepProvider::OperandRegister).
    [[nodiscard]] constexpr Step operandRegister(Slot slot, uint8_t position) noexcept
    {
        auto step = stepOf(StepKind::Derive, 0, { def(slot), immediateValue(position) }, {}, {});
        step.derive = std::to_underlying(StepProvider::OperandRegister);
        return step;
    }

#define ISOLINE_X86_64_STEP_ROW(Name, ...) \
    inline constexpr auto Name##Steps = std::to_array<machine::Step>({ __VA_ARGS__ });
#include <isoline/compiler/x86_64/StepRows.def>
#undef ISOLINE_X86_64_STEP_ROW
} // namespace rowSteps

/// @return The instruction operands @p steps read, bit k for Operand k: the selector makes a register of
///         those only, so that a constant operand an immediate reads is not materialized.
[[nodiscard]] consteval uint8_t operandsReadBy(std::span<machine::Step const> steps) noexcept
{
    auto read = uint8_t { 0 };
    auto const note = [&read](uint8_t slot) {
        auto const first = std::to_underlying(machine::Slot::Operand0);
        if (slot >= first && slot <= std::to_underlying(machine::Slot::Operand3))
            read = static_cast<uint8_t>(read | (1U << (slot - first)));
    };
    for (auto const& step: steps)
        for (auto const& operand: std::span(step.operands).first(step.count))
        {
            // A spread or a ForEach over one reads no operand slot (#541's E15).
            if (operand.slot == machine::Slot::Memory)
            {
                note(operand.a);
                note(operand.b);
            }
            else if (operand.role != machine::Role::Value)
                note(std::to_underlying(operand.slot));
        }
    return read;
}

/// @return Whether @p steps read an operand's guarded address (Slot::OperandAddress,
///         StepProvider::AddressIndex): the selector looks up the operands' guarded addresses only for those
///         (StepInputs::addresses, #541).
[[nodiscard]] consteval bool readsGuardedAddresses(std::span<machine::Step const> steps) noexcept
{
    // Loops, not std::ranges::any_of(): each row (stepRows) is made in a constant evaluation within the
    // build's constexpr budget, where each call through a standard algorithm costs steps (libstdc++'s more).
    for (auto const& step: steps)
    {
        if (step.kind == machine::StepKind::Derive
            && step.derive == std::to_underlying(StepProvider::AddressIndex))
            return true;
        for (auto const& operand: std::span(step.operands).first(step.count))
            if (operand.slot == machine::Slot::OperandAddress)
                return true;
    }
    return false;
}

/// The rows whose instruction has no result (machine::RowResult::None): checks that only trap.
inline constexpr auto ResultlessStepRows =
    std::to_array<StepRowId>({ StepRowId::CheckAlignment,
                               StepRowId::Store,
                               StepRowId::StoreImmediate,
                               StepRowId::AtomicStore,
                               StepRowId::AtomicUnusedReadModifyWrite,
                               StepRowId::AtomicUnusedReadModifyWriteImmediate,
                               StepRowId::StoredReadModifyWrite,
                               StepRowId::StoredReadModifyWriteImmediate,
                               StepRowId::Fence,
                               StepRowId::StoreTableElement,
                               StepRowId::StoreGlobal,
                               StepRowId::ContextSlotSet32,
                               StepRowId::ContextSlotSet64,
                               StepRowId::StoreField,
                               StepRowId::Jump,
                               StepRowId::Switch,
                               StepRowId::EntryPoll,
                               StepRowId::ArrayCheck,
                               StepRowId::SourceArrayCheck,
                               StepRowId::Branch,
                               StepRowId::Trap,
                               StepRowId::TrapIf,
                               StepRowId::BranchCompare,
                               StepRowId::TrapIfCompare,
                               StepRowId::StoreContext,
                               StepRowId::TrapCountdown,
                               StepRowId::PollStored,
                               StepRowId::CopyMemory,
                               StepRowId::SharedCopyMemory,
                               StepRowId::FillMemory,
                               StepRowId::SharedFillMemory,
                               StepRowId::EntryFrame,
                               StepRowId::EnterFrame,
                               StepRowId::LeaveFrame,
                               StepRowId::Return,
                               StepRowId::ImportRow,
                               StepRowId::SaveContext,
                               StepRowId::PassArguments,
                               StepRowId::PassResultArea,
                               StepRowId::Call,
                               StepRowId::CallImport,
                               StepRowId::CallThroughRow,
                               StepRowId::LoadResults,
                               StepRowId::RestoreContext,
                               StepRowId::StubWords,
                               StepRowId::CallStub,
                               StepRowId::StubStatus,
                               StepRowId::TailCall,
                               StepRowId::TailCallImport,
                               StepRowId::TailCallThroughRow,
                               StepRowId::PassPayload,
                               StepRowId::Throw,
                               StepRowId::ThrowReference,
                               StepRowId::ThrowStatus,
                               StepRowId::CaughtValue });

/// Which facts the selector computes for a row before its first step (#541's L3).
enum class FactSource : uint8_t
{
    None,        ///< None: its steps name no fact but an iteration's (machine::IterationFacts).
    Instruction, ///< The instruction's (the selector's factsOf()).
    Frame,       ///< Only a frame's accounting and cost (FrameFacts), which the selector computes alone.
    Call,        ///< Only a call's (CallFacts), which the selector computes alone (#541's L4).
};

/// The facts of a frame's accounting and cost: a row naming them names no other but an iteration's.
inline constexpr auto FrameFacts = machine::Facts { machine::Fact::FrameCharged,
                                                    machine::Fact::FrameCostFitsByte,
                                                    machine::Fact::FrameCostFitsWord };

/// The facts of a call: a row naming them names no other but an iteration's.
inline constexpr auto CallFacts = machine::Facts { machine::Fact::PassesResultArea,
                                                   machine::Fact::ContextReloaded,
                                                   machine::Fact::HasPayload };

/// @return The FactSource of a row whose steps name @p named.
[[nodiscard]] consteval FactSource factSourceOf(machine::Facts named) noexcept
{
    auto const [low, high] = named.bits();
    auto const [iterationLow, iterationHigh] = machine::IterationFacts.bits();
    auto const own = machine::Facts::fromBits({ low & ~iterationLow, high & ~iterationHigh });
    if (own.empty())
        return FactSource::None;
    auto const [frameLow, frameHigh] = FrameFacts.bits();
    auto const [ownLow, ownHigh] = own.bits();
    if ((ownLow & ~frameLow) == 0 && (ownHigh & ~frameHigh) == 0)
        return FactSource::Frame;
    auto const [callLow, callHigh] = CallFacts.bits();
    if ((ownLow & ~callLow) == 0 && (ownHigh & ~callHigh) == 0)
        return FactSource::Call;
    return own.intersects(FrameFacts) || own.intersects(CallFacts) ? FactSource::None
                                                                   : FactSource::Instruction;
}

/// One row of StepRowTable.
struct StepRow
{
    StepRowId row = StepRowId {};                            ///< The row.
    std::string_view name;                                   ///< Its name in StepRows.def.
    std::span<machine::Step const> steps;                    ///< Its steps.
    uint8_t operandsRead = 0;                                ///< operandsReadBy() its steps.
    machine::RowResult result = machine::RowResult::Defined; ///< Whether its instruction has a result.
    machine::Facts
        named {}; ///< Every fact its steps name: the selector computes facts only for a row naming one.
    bool namesEdges = false; ///< namesEdges() of its steps: the selector makes its instruction's edges.
    /// readsGuardedAddresses() of its steps: the selector looks up its operands' guarded addresses.
    bool readsAddresses = false;
    FactSource factSource = FactSource::None; ///< factSourceOf() its named facts.
};

/// @return The row @p row, named @p name, of @p steps.
[[nodiscard]] consteval StepRow stepRowOf(StepRowId row,
                                          std::string_view name,
                                          std::span<machine::Step const> steps) noexcept
{
    auto const named = machine::namedFactsOf(steps);
    return StepRow { .row = row,
                     .name = name,
                     .steps = steps,
                     .operandsRead = operandsReadBy(steps),
                     .result = std::ranges::contains(ResultlessStepRows, row) ? machine::RowResult::None
                                                                              : machine::RowResult::Defined,
                     .named = named,
                     .namesEdges = machine::namesEdges(steps),
                     .readsAddresses = readsGuardedAddresses(steps),
                     .factSource = factSourceOf(named) };
}

namespace stepRows
{
    // Each row its own constant, made in its own constant evaluation, as on arm64: one evaluation of every
    // row would outgrow the build's constexpr budget (Clang's -fconstexpr-steps) as rows are added,
    // libstdc++'s first.
#define ISOLINE_X86_64_STEP_ROW(Name, ...) \
    inline constexpr auto Name##Row = stepRowOf(StepRowId::Name, #Name, rowSteps::Name##Steps);
#include <isoline/compiler/x86_64/StepRows.def>
#undef ISOLINE_X86_64_STEP_ROW
} // namespace stepRows

/// Every row that is steps, at the index of its StepRowId.
inline constexpr auto StepRowTable = std::to_array<StepRow>({
#define ISOLINE_X86_64_STEP_ROW(Name, ...) stepRows::Name##Row,
#include <isoline/compiler/x86_64/StepRows.def>
#undef ISOLINE_X86_64_STEP_ROW
});

static_assert(std::ranges::none_of(StepRowTable,
                                   [](StepRow const& row) {
                                       return row.named.intersects(FrameFacts)
                                              && row.factSource != FactSource::Frame;
                                   }),
              "a row naming a frame's facts names no other fact but an iteration's");
static_assert(std::ranges::none_of(StepRowTable,
                                   [](StepRow const& row) {
                                       return row.named.intersects(CallFacts)
                                              && row.factSource != FactSource::Call;
                                   }),
              "a row naming a call's facts names no other fact but an iteration's");

/// The last StepRowId enumerator.
inline constexpr auto LastStepRowId = static_cast<StepRowId>(StepRowTable.size() - 1);

/// Whether the x86-64 row of @p steps is well formed (machine::isWellFormed()), each register a Reserve step
/// creates defined by a later step under the Reserve's facts.
/// @param steps The row's steps.
/// @param result Whether its instruction has a result.
/// @return Ok, or the first fault found.
[[nodiscard]] constexpr machine::WellFormedness stepRowWellFormednessOf(
    std::span<machine::Step const> steps, machine::RowResult result = machine::RowResult::Defined) noexcept
{
    return machine::isWellFormed(steps, result, std::to_underlying(StepProvider::Reserve));
}

/// The facts x86-64's selector computes of an instruction (Selector.cpp: factsOf() and its ImmediateFacts and
/// TypeFacts, divisionFactsOf(), chooseForms(), the block's memos, and ShufflePatterns.hpp's words of an
/// iteration); a row may name no other, as on arm64 (its ComputedFacts).
inline constexpr auto ComputedFacts = machine::Facts { machine::Fact::AccessIsNarrow,
                                                       machine::Fact::AddressFolded,
                                                       machine::Fact::ArrayChecked,
                                                       machine::Fact::ArrayLengthRead,
                                                       machine::Fact::ArrayReachGrows,
                                                       machine::Fact::AtomicLoops,
                                                       machine::Fact::CastAcceptsNull,
                                                       machine::Fact::CastToConcreteType,
                                                       machine::Fact::CastToFunction,
                                                       machine::Fact::ContextCountdown,
                                                       machine::Fact::ContextMemoryBound,
                                                       machine::Fact::ContextReloaded,
                                                       machine::Fact::DivisionAddsBack,
                                                       machine::Fact::DivisionByShift,
                                                       machine::Fact::DivisorIsOne,
                                                       machine::Fact::ElementAccess,
                                                       machine::Fact::ElementIsByte,
                                                       machine::Fact::EndFitsDisplacement,
                                                       machine::Fact::FoldedFloat,
                                                       machine::Fact::FoldedImmediate,
                                                       machine::Fact::FoldedMemory,
                                                       machine::Fact::FrameCharged,
                                                       machine::Fact::FrameCostFitsByte,
                                                       machine::Fact::FrameCostFitsWord,
                                                       machine::Fact::HasPayload,
                                                       machine::Fact::HighHalfZero,
                                                       machine::Fact::ImmediateEncodes,
                                                       machine::Fact::ImmediateIsZero,
                                                       machine::Fact::InRegister,
                                                       machine::Fact::Index64,
                                                       machine::Fact::IndexClamp,
                                                       machine::Fact::IsFloat,
                                                       machine::Fact::IsNarrow,
                                                       machine::Fact::IsReference,
                                                       machine::Fact::IsVector,
                                                       machine::Fact::LaneIsWord,
                                                       machine::Fact::LimitKnown,
                                                       machine::Fact::MemoryViewKnown,
                                                       machine::Fact::MultiplierFitsImmediate,
                                                       machine::Fact::ObjectChecked,
                                                       machine::Fact::OffsetAlignedToSpan,
                                                       machine::Fact::OffsetFitsDisplacement,
                                                       machine::Fact::OffsetIsZero,
                                                       machine::Fact::OnStack,
                                                       machine::Fact::OperandNegated,
                                                       machine::Fact::PassesResultArea,
                                                       machine::Fact::ReachGrows,
                                                       machine::Fact::ReferenceTypedNonNull,
                                                       machine::Fact::ReferenceValue,
                                                       machine::Fact::ResultIsFloat,
                                                       machine::Fact::ResultIsVector,
                                                       machine::Fact::ResultIsWide,
                                                       machine::Fact::ShuffleStartsSecond,
                                                       machine::Fact::SignExtends,
                                                       machine::Fact::SpanIsOne,
                                                       machine::Fact::SpectreGuard,
                                                       machine::Fact::SwitchIndexBounded,
                                                       machine::Fact::TableIsZero,
                                                       machine::Fact::TrapNamesSubject,
                                                       machine::Fact::TypeIsArray,
                                                       machine::Fact::VexEncoding,
                                                       machine::Fact::WideElement,
                                                       machine::Fact::WordHighOdd,
                                                       machine::Fact::WordHighSecond,
                                                       machine::Fact::WordInPlace,
                                                       machine::Fact::WordLowOdd,
                                                       machine::Fact::WordLowSecond,
                                                       machine::Fact::WordWhole,
                                                       machine::Fact::ZeroExtensionKnown };

/// @return Whether a row whose steps name @p named names only facts x86-64's selector computes
///         (ComputedFacts): a fact it never computes would never hold, and the steps it gates never apply.
[[nodiscard]] constexpr bool namesOnlyComputedFacts(machine::Facts named) noexcept
{
    return ComputedFacts.containsAll(named);
}

/// @param row A row of StepRowTable.
/// @param index Where the table has it.
/// @return Whether @p row sits at its StepRowId's index, names only facts x86-64 computes
///         (namesOnlyComputedFacts()) and is well formed.
[[nodiscard]] constexpr bool stepRowIsWellFormedAt(StepRow const& row, std::size_t index) noexcept
{
    return std::to_underlying(row.row) == index && namesOnlyComputedFacts(row.named)
           && stepRowWellFormednessOf(row.steps, row.result) == machine::WellFormedness::Ok;
}

/// Whether StepRowTable's rows from index @p first, below @p last, sit at their StepRowId's index, name
/// only facts x86-64 computes (namesOnlyComputedFacts()) and are well formed.
/// @param first The first row's index.
/// @param last The index past the last row's (clamped to the table's size).
/// @return Whether every row checked is.
[[nodiscard]] constexpr bool stepRowsAreWellFormed(std::size_t first, std::size_t last) noexcept
{
    return std::ranges::all_of(
        std::views::iota(first, std::min(last, StepRowTable.size())),
        [](std::size_t index) { return stepRowIsWellFormedAt(StepRowTable[index], index); });
}

/// @return Whether every row of StepRowTable sits at its StepRowId's index, names only facts x86-64 computes
///         and is well formed.
[[nodiscard]] constexpr bool stepRowsAreWellFormed() noexcept
{
    return stepRowsAreWellFormed(0, StepRowTable.size());
}

/// About the work stepRowsAreWellFormed() takes on @p row, in units of a step checked under one combination
/// of facts, as arm64's checkWorkOf() counts it: its steps under each combination of the facts it names (2^k
/// of k facts), its steps' operands and loops checked once (about 40 units a step), and the row's own (about
/// 100).
[[nodiscard]] consteval std::size_t checkWorkOf(StepRow const& row) noexcept
{
    auto facts = 0;
    for (auto const word: row.named.bits())
        facts += std::popcount(word);
    return (row.steps.size() * ((std::size_t { 1 } << facts) + 40U)) + 100U;
}

/// The most work (checkWorkOf()) one part of the well-formedness check takes: about half the default
/// constexpr budget of Clang (-fconstexpr-steps=1048576) under libstdc++, whose constexpr library code takes
/// more steps than libc++'s, so that the rows lanes add fit without a new split.
inline constexpr auto StepRowCheckWork = std::size_t { 16384 };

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
/// steps, not its place, decide what a part holds (#528's split, as arm64's StepRows.hpp does).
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

/// The steps of @p row.
/// @return Its StepRowTable row's steps.
[[nodiscard]] constexpr std::span<machine::Step const> stepsOf(StepRowId row) noexcept
{
    return StepRowTable[std::to_underlying(row)].steps;
}

/// Whether Fact::HighHalfZero holds of an instruction: its row reads its operand 0 as a register (bit 0 of
/// @p operandsRead, operandsReadBy()'s), whose high half @p writer knows to be zero. An operand the row does
/// not read has no register, so nothing is known of it.
/// @param writer The block's Writer, which knows each register's high half.
/// @param operandsRead The operands the row reads as registers, bit k for operand k.
/// @param registers The registers of the operands it reads, operand 0 first.
/// @return Whether the fact holds.
[[nodiscard]] bool operandHighHalfIsZero(Writer const& writer,
                                         uint8_t operandsRead,
                                         std::span<machine::VirtualRegister const> registers);

/// One element of an instruction's spread list (IStepSelection::spreadElementOf(), CallSpreads).
struct SpreadElement
{
    /// Its register: a value's; a call's result's once its pseudo-instruction or a step defines it.
    std::optional<machine::VirtualRegister> reg {};
    int64_t location = 0;    ///< Where the convention passes it: its stack offset, if on the stack.
    machine::Facts facts {}; ///< Its iteration facts (machine::IterationFacts).
    /// Its type: what a register a step defines for it is (#541's L4).
    intermediate::Type type = intermediate::Type::I64;
    /// The position of the register that passes it among its call's layout's argument or result positions;
    /// none on the stack (#541's L4).
    std::optional<std::size_t> position {};
};

/// The lists of a call a row's spreads and ForEach loops read (machine::SpreadRule, #541's L4), which the
/// selector makes once for the instruction's sequence of rows, and what one row of it keeps for a later one.
struct CallSpreads
{
    /// Its arguments (SpreadRule::WasmArguments), or a stub call's words (StubArguments), in order.
    std::pmr::vector<SpreadElement> arguments;
    /// Its results (SpreadRule::Results), in order: a stub call's status and value.
    std::pmr::vector<SpreadElement> results;
    /// A stub call's execution state and instance context, the pointers before its words, in registers
    /// (StepProvider::StubPointers); none of another call.
    std::array<SpreadElement, 2> pointers {};
    std::size_t argumentPositions = 0; ///< How many argument registers its layout has positions of.
    std::size_t resultPositions = 0;   ///< How many result registers its layout has positions of.
    std::size_t stackArguments = 0;    ///< How many of its arguments the convention passes on the stack.
    std::size_t stackResults = 0;      ///< How many of its results it returns in memory.
    /// The position of the result area's pointer among the argument positions, where it passes one.
    std::optional<std::size_t> pointerPosition {};
    /// The area its results in memory lie in, from the stack pointer, where it passes a pointer to one.
    std::optional<uint32_t> resultAreaOffset {};
    std::optional<machine::VirtualRegister> resultArea {}; ///< That pointer's register (PassResultArea's).
    std::optional<machine::VirtualRegister> row {};        ///< An import's dispatch row (ImportRow's).
    std::optional<machine::VirtualRegister> context {};    ///< The caller's instance context (SaveContext's).
    uint32_t outgoingBytes = 0;                            ///< The outgoing bytes it needs: its call site's.
    uint32_t codeIndex = 0;   ///< A direct call's callee's code index (ImmediateTransform::CallCodeIndex).
    uint32_t poppedBytes = 0; ///< The bytes of its stack arguments the callee pops (CallPoppedBytes).
    /// Whether a direct call's callee returns with the caller's instance context (CallContextOnReturn).
    machine::ContextOnReturn onReturn = machine::ContextOnReturn::MayDiffer;
    /// What it clobbers of its convention's: everything for a call with exception edges (P5b Decision D15).
    machine::ClobberScope clobbers = machine::ClobberScope::Unpreserved;
    /// The host's convention, which a stub call's clobbers name (HostClobber).
    machine::Convention host = machine::Convention::SystemV;
    /// How a direct tail call reaches its callee (ImmediateTransform::TailCallJump, #541's L5).
    TailJump tailJump = TailJump::Relative;
    /// A tail call's two stack-argument areas (SpreadRule::TailAreas): the bytes of its function's own,
    /// which its jump leaves, and of its callee's.
    std::array<uint32_t, 2> tailAreas {};
    /// The values a throw passes, or the one a landing pad reads, through the host scratch's cells
    /// (SpreadRule::Payload, #541's L6), each at its cell's offset (location).
    std::pmr::vector<SpreadElement> payload {};
    /// The runtime stub a stub call calls (ImmediateTransform::CallStub, #541's L6).
    RuntimeStub stub = RuntimeStub::PollSlow;
};

/// What a row's steps reach of the selection beyond the instruction's operands: the loads and comparisons
/// its pattern folds into it.
class IStepSelection
{
  public:
    virtual ~IStepSelection(); ///< Defined in StepInterpreter.cpp, which anchors the vtable.

    /// The memory operand of the load folded into the instruction's operand @p position.
    [[nodiscard]] virtual machine::MachineOperand foldedLoadAt(std::size_t position) = 0;

    /// The comparison folded into the instruction's operand @p position (StepProvider::FoldedComparison): its
    /// registers and the condition its result is; the row's steps emit it.
    [[nodiscard]] virtual FoldedComparisonRegisters foldedComparisonAt(std::size_t position) = 0;

    /// The block's check of the array of the instruction's operand @p position, under the heapBase of its
    /// operand 0 (StepProvider::CheckedArray), where Fact::ArrayChecked says the block made one or an
    /// ArrayCheck row before made it: its registers, its length where the check read it.
    [[nodiscard]] virtual CheckedArrayRegisters checkedArrayOf(std::size_t position) = 0;

    /// Keeps @p array, the registers of the row's own check of the array of the instruction's operand
    /// @p position, as the block's (StepProvider::CheckedArray of Use operands): its length read and its
    /// header's reach checked, a check the block had extended.
    virtual void keepCheckedArray(std::size_t position, CheckedArrayRegisters const& array) = 0;

    /// The register of the instruction's operand @p position, made where the selector has not made it yet
    /// (StepProvider::OperandRegister).
    [[nodiscard]] virtual machine::VirtualRegister operandRegisterOf(std::size_t position) = 0;

    /// Calls runtime stub @p stub with @p words under the host convention (a StubCall step, #541's E16), by
    /// L4's stub call rows (#541's L6).
    /// @return The stub's value.
    [[nodiscard]] virtual machine::VirtualRegister callStub(
        RuntimeStub stub, std::span<machine::VirtualRegister const> words) = 0;

    /// Writes @p operand into operand @p position of the function's Entry pseudo-instruction (an EntryOperand
    /// step, #541's E17).
    virtual void setEntryOperand(std::size_t position, machine::MachineOperand const& operand) = 0;

    /// The register of memory 0's view the block loaded already (Fact::MemoryViewKnown, #541's L2).
    [[nodiscard]] virtual machine::VirtualRegister memoryView() = 0;

    /// Names @p countdown to the block's trap sites after it, which store it on their trap paths
    /// (Writer::trapsStore(), #541's L2).
    virtual void trapsStore(machine::VirtualRegister countdown) = 0;

    /// Records the instruction just emitted, a poll or a bulk memory operation, as a call site of one stub
    /// word under the host convention: what its slow path's call needs below the stack pointer (#541's L2,
    /// L7).
    virtual void addPollCallSite() = 0;

    /// The register of the I32 the instruction's operand @p position holds below 2^32 (its narrowOf()): the
    /// operand, or what its zero-extension widened (StepProvider::NarrowedOperand, #541's L7).
    [[nodiscard]] virtual machine::VirtualRegister narrowedRegisterOf(std::size_t position) = 0;

    /// The constant the instruction's operand @p position is (a bulk memory operation's memory, #541's L7).
    [[nodiscard]] virtual int64_t operandConstantOf(std::size_t position) = 0;

    /// The host's calling convention, whose clobbers a host call names (HostClobber, #541's L7).
    [[nodiscard]] virtual machine::Convention hostConvention() = 0;

    /// Records the instruction just emitted, a call, as a call site of @p outgoingBytes
    /// (StepProvider::CallSite, #541's L4).
    virtual void addCallSite(uint32_t outgoingBytes) = 0;

    /// Records the instruction just emitted, a dispatched tail call, as a Discarded safepoint where the
    /// module's calls are sites: its host path's call of CallHost, a native frame only (StepProvider::
    /// DiscardedSite, #541's L5).
    virtual void addDiscardedSite() = 0;

    /// Makes the block's successors the landing pads of the throw it ends in, each an exceptional edge with
    /// the values it passes (StepProvider::ExceptionEdges, #541's L6).
    virtual void setExceptionEdges() = 0;

    /// How many elements the instruction's list of @p rule has (a ForEach over a spread, #541's E15).
    [[nodiscard]] virtual std::size_t spreadSizeOf(machine::SpreadRule rule) = 0;

    /// Element @p element of the instruction's list of @p rule: its register, where the convention passes it
    /// and its facts (machine::IterationFacts).
    [[nodiscard]] virtual SpreadElement spreadElementOf(machine::SpreadRule rule, std::size_t element) = 0;

    /// The operand of a return's result register @p position (Slot::ResultRegister, #541's L3): its value's
    /// register, read, or the immediate 0.
    [[nodiscard]] virtual machine::MachineOperand resultRegisterOperand(std::size_t position) = 0;

    /// The bytes of the function's stack parameters its ret pops (Slot::PoppedBytes).
    [[nodiscard]] virtual uint32_t poppedBytes() = 0;

    /// The register of the caller's result area, where the function's caller passes one
    /// (StepProvider::ResultArea).
    [[nodiscard]] virtual machine::VirtualRegister resultArea() = 0;

    /// The function's pool entry of the bits of the float constant the instruction's operand @p position is,
    /// as a memory operand (rowSteps::floatConstantOperand()).
    [[nodiscard]] virtual machine::MachineOperand floatConstantAt(std::size_t position) = 0;

    /// The GC heap of the heapBase the instruction's operand 0 is (StepProvider::HeapOf).
    [[nodiscard]] virtual HeapRegisters heapOf() = 0;

    /// The block's check of the instruction's object (StepProvider::CheckedObject): its registers, where
    /// Fact::ObjectChecked holds.
    [[nodiscard]] virtual CheckedObject checkedObjectOf() = 0;

    /// The memory operand of the access through the guarded address the instruction's operand @p position
    /// is, of the memory its immediate 0 names: a fault site where the address's guard relies on the guard
    /// pages (rowSteps::operandAccess()).
    [[nodiscard]] virtual machine::MachineOperand accessAt(std::size_t position) = 0;
};

/// The class of the register a row's Result is.
enum class ResultClass : uint8_t
{
    General, ///< A General register.
    Float,   ///< A scalar float's (Writer::vector()).
    Wide,    ///< A V128's (Writer::wide()).
};

/// What a row's steps read of the instruction they lower: its facts, operands and immediates, computed by the
/// selector once, before the first step.
struct StepInputs
{
    machine::Facts facts {};                               ///< What holds of the instruction.
    std::span<machine::VirtualRegister const> operands {}; ///< Its operands' registers: Operand0 on.
    std::span<uint64_t const> immediates {};               ///< Its immediates.
    /// Its operands' guarded addresses, Operand0 on, where an index-clamped guard defined them and folded
    /// them into their accesses (Slot::OperandAddress, StepProvider::AddressIndex); empty for the rows that
    /// read none.
    std::span<std::optional<GuardedAddress> const> addresses {};
    /// The bound - size register its bound's definition made for every check of it, if it made one
    /// (StepProvider::BoundLess).
    std::optional<machine::VirtualRegister> sharedLimit {};
    /// The selection row's forms and condition, which rowForm(), rowAlternate() and rowCondition() name.
    Mnemonic form = Mnemonic::Ud2;
    Mnemonic alternate = Mnemonic::Ud2;                ///< The row's alternate form.
    ConditionCode condition = ConditionCode::Overflow; ///< The row's condition.
    /// The forms beyond those two the instruction chose (the selector's FormChoice), which chosenForm()
    /// names.
    std::array<Mnemonic, ChosenFormCount> chosen { Mnemonic::Ud2, Mnemonic::Ud2 };
    /// The row's constant operand as the immediate field of an operation on its type takes it (32 bits
    /// sign-extended for an I32), where its pattern folds one (constantOperand()).
    std::optional<int64_t> constant {};
    /// What the module's type section says of the type the instruction's immediate names (the selector's
    /// TypeValues), which ImmediateTransform::TypeValue reads.
    std::optional<uint64_t> typeValue {};
    /// The labels of its successors, in order, where its row names them (StepRow::namesEdges): what an edge,
    /// a list of them and their count read (#541's E14).
    std::span<machine::BlockId const> edges {};
    IntegerWidth width = IntegerWidth::Bits64; ///< The instruction's integer width: a shift count's mask.
    uint8_t scale =
        1; ///< The scale the row's pattern folds (a shl's), which a Memory operand's PatternScale names.
    ResultClass result = ResultClass::General; ///< The class of the result's register.
    /// The selection's folded loads and comparisons, for the rows that name them (FoldedLoad,
    /// StepProvider::FoldedComparison); none for the others.
    IStepSelection* selection = nullptr;
    /// The lists of the call its row is one of (#541's L4), which its spreads and loops read and whose
    /// results they define; none for another row.
    CallSpreads* call = nullptr;
};

/// What a row's steps bound to their slots: a register per register slot, and the guarded address a Bind step
/// made the result.
struct StepBindings
{
    machine::SlotRegisters<machine::VirtualRegister> registers {}; ///< By Slot.
    std::optional<GuardedAddress> address {}; ///< The result, where a Bind step bound it.
};

/// Emits the steps of @p steps that apply under @p inputs' facts, in order, through @p writer.
/// @param writer Where the instructions go.
/// @param steps A well-formed row's steps.
/// @param inputs The instruction's facts, operands and immediates.
/// @return What the steps bound: the result's register, or its guarded address.
[[nodiscard]] StepBindings emitSteps(Writer const& writer,
                                     std::span<machine::Step const> steps,
                                     StepInputs const& inputs);

/// Emits the steps of @p row as emitSteps() does, by the row's own function compiled at build time (#541's
/// stage 7): its steps constants of it, rather than read by the interpreter (emitSteps()), which stays the
/// reference. The same emissions either way.
/// @param writer Where the instructions go.
/// @param row The row.
/// @param inputs The instruction's facts, operands and immediates.
/// @return What the steps bound.
[[nodiscard]] StepBindings emitStepRow(Writer const& writer, StepRowId row, StepInputs const& inputs);

} // namespace isoline::compiler::x86_64
