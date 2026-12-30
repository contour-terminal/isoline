// SPDX-License-Identifier: Apache-2.0
#pragma once

// One step form for every lowering (#528): a row of a target's selection table says what it emits as a list
// of steps, each a target instruction, pseudo, trap, constant, copy, derived operand or binding over named
// slots, and each applying only under the facts of the selected instruction it names. A target's interpreter
// maps the steps onto its Writer; isWellFormed() checks a row at build time, under every combination of the
// facts the row names: every slot is defined before it is read and at most once, every step applies under
// some combination, and the result is defined under each. What a step's form means is the target's (its
// Meanings.def); this header holds only what every target shares. See docs/design/528-lowering-as-data.md.

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>

#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::machine
{

/// What a target knows of a selected instruction before its row's first step runs: each fact is computed once
/// per instruction, and a step applies only when its facts hold. CPU features are not facts: they are the
/// row's requirement, decided when the row is chosen.
enum class Fact : uint8_t
{
    OffsetIsZero, ///< The instruction's static offset is 0.
    /// The offset fits the target's displacement form: what one access's address takes as it is (x86-64's
    /// signed 32-bit displacement; arm64's ldur unscaled or ldr scaled offset of the access's size).
    OffsetFitsDisplacement,
    ImmediateEncodes,   ///< The instruction's immediate encodes in the form's immediate field.
    SpectreGuard,       ///< The function compiles with SpectreGuard::Enabled: a guard clamps its result.
    SpeculationBarrier, ///< A barrier follows the clamp (arm64's csdb).
    IndexClamp,         ///< The memory's index is clamped by its layout (memoryClampOf()).
    HighHalfZero,       ///< The index register's high half is known to be zero.
    AddressFolded,      ///< The guarded address folds into its access: the guard emits nothing.
    SharedLimit,        ///< The memory's bound is read from its shared limit.
    /// The offset plus the access's span, saturated at 2^64 - 1 (intermediate::staticEndOverflows()), fits
    /// the target's address displacement (x86-64's checkMemory end).
    EndFitsDisplacement,
    /// A division by a constant divides by a power of two: a shift (machine::UnsignedDivisionKind::Shift).
    DivisionByShift,
    /// A division by a constant adds the dividend back to its product's high half: its multiplier has 33 bits
    /// (machine::UnsignedDivisionKind::MultiplyAdd).
    DivisionAddsBack,
    DivisorIsOne,            ///< A division by a constant divides by 1 (its plan's final shift is 0).
    MultiplierFitsImmediate, ///< A division by a constant's multiplier fits a signed 32-bit immediate.
    ResultIsFloat,           ///< The instruction's result is a scalar float (f32 or f64).
    ResultIsVector,          ///< The instruction's result is a v128.
    VexEncoding,             ///< The function's vector forms are VEX's, not the legacy SSE ones.
    Index64,                 ///< The guard's index is an i64: read whole, never zero-extended.
    /// The guard's trap code names its index as the trap's subject (runtime::Trap::subject: UndefinedElement,
    /// UninitializedElement).
    TrapNamesSubject,
    /// The guarded reference's type proves it not null (its immediate intermediate::Nullness::NonNull).
    ReferenceTypedNonNull,
    /// The guarded reference is known not to be null by a test: a trapIf or branch on its ref.is_null before
    /// it (arm64's isKnownNonNull()).
    ReferenceTestedNonNull,
    WideElement, ///< The array's element is 16 bytes wide, which no scale addresses: the index is shifted.
    SpanIsOne,   ///< An alignment check's span is 1 byte: every address is aligned.
    /// The static offset is a multiple of the alignment check's span: the index alone decides alignment.
    OffsetAlignedToSpan,
    /// The instruction a row folds is its first operand, not its second (arm64's shifted-register and
    /// multiply-accumulate forms of a commuting root).
    FirstOperandFolded,
    ResultIsWide, ///< The instruction's result is 64 bits wide: an i64, an f64, a reference or a pointer.
    /// The instruction's static offset encodes as an add immediate as it is (arm64's 12-bit field, shifted or
    /// not).
    OffsetEncodes,
    /// A memory check's end is one 32-bit add of its index and its offset + size (arm64's endIsAWordAdd()).
    EndIsAWordAdd,
    SpanEncodes,  ///< A memory check's offset + size encodes as an add immediate as it is.
    IndexWidened, ///< A memory check's index is zero-extended already: a W write's, or its checks' shared
                  ///< one.
    // Facts of one iteration of a ForEach (IterationFacts): of the word of a shuffle's lanes the iteration
    // makes (x86-64's SSE2 fallback of i8x16.shuffle), its low byte the lane at twice its index.
    /// The word is the start operand's word at its own position: the result keeps it, and nothing is made.
    WordInPlace,
    WordWhole,      ///< The word's two bytes are one word of an operand, in order: one pextrw makes it.
    WordLowOdd,     ///< The word's low byte is an odd byte of its operand: the high byte of its word.
    WordHighOdd,    ///< The word's high byte is an odd byte of its operand.
    WordLowSecond,  ///< The word's low byte (and a whole word) is the second operand's.
    WordHighSecond, ///< The word's high byte is the second operand's.
    /// The shuffle's start, the operand the SSE2 fallback copies and inserts the other words into, is its
    /// second: it holds more of the result's words in place than the first does.
    ShuffleStartsSecond,
    /// A vector shift's constant count, modulo its lane's bits, is 0: no shift (arm64's sshr and ushr encode
    /// 1 … the lane's bits alone, so its row takes shl #0).
    CountIsZero,
    LaneIsByte,     ///< The instruction's lane or access (its Size immediate) is 1 byte wide.
    LaneIsHalfword, ///< It is 2 bytes wide.
    LaneIsWord,     ///< It is 4 bytes wide.
    SignExtends,    ///< The instruction's Extension immediate is Sign: a lane extracted sign-extended.
    /// replaceLane's scalar (its second operand) is a float, in a Float register: its lane 0 is inserted, not
    /// a General register.
    ScalarIsFloat,
    /// The instruction's immediate 0, masked to its type's width, is 0: a float constant's bits are +0.0's,
    /// which a register's xor with itself (x86-64) or an fmov of the zero register (arm64) makes.
    ImmediateIsZero,
    /// The folded shuffle's low doubleword is its second operand's high doubleword, not its first's (arm64's
    /// HighHalfOperand).
    HighHalfSecond,
    /// The instruction's lanes are two f64s, not four f32s: canonicalizeNanVector's Type immediate is F64.
    LanesAreDoubles,
    // Facts of an atomic read-modify-write (#539), of its operation and width immediates.
    /// The read-modify-write lowers to a compare-exchange loop (x86-64's AtomicLowering::CompareExchangeLoop:
    /// and, or, xor).
    AtomicLoops,
    /// Its operand is negated first: a sub, made an exchange-add of the negation (x86-64's
    /// AtomicLowering::NegatedExchangeAdd).
    OperandNegated,
    /// The access is narrower than a 32-bit register write, 1 or 2 bytes: what it leaves in a register is
    /// wrapped to its width after.
    AccessIsNarrow,
    /// The value the instruction moves is a Ref, two words of a RawValue cell (global.get and global.set of a
    /// reference: the global's type, or the stored operand's).
    ReferenceValue,
    // Facts of a GC heap access (#540), of the block's checks of objects so far (the selector's CheckedObject
    // memo).
    /// The object was checked against the heap's bound before in the block, under the same heapBase: its
    /// offsets are the block's, and no new check is made. An array element's access has it too.
    ObjectChecked,
    /// A struct field's access reaches past the bytes the block's check of its object covered, or the block
    /// has no check of its object: the check is made or extended. Never an array element's (ElementAccess). A
    /// row that extends a check tests it with ObjectChecked (x86-64's), one that also makes the first tests
    /// it alone (arm64's): both read the same bit.
    ReachGrows,
    /// The access is an array element's, whose checkArrayIndex checked it: only the object's offset is
    /// needed.
    ElementAccess,
    // Facts of the module's type section (#540), of the type an immediate of the instruction names.
    /// The type is an array's, not a struct's: an allocation's Ref word is RefKind::Array's.
    TypeIsArray,
    // Facts of a cast's test (#540), of its immediates and of the type section.
    CastToConcreteType, ///< The cast is to a defined type, not to an abstract heap.
    CastToFunction,     ///< The defined type is a function's: its referent's TypeId is a dispatch row's.
    CastAcceptsNull,    ///< The cast's reference type is nullable: a null passes.
    /// The instruction's address (its operand 0) is a guard-page address an earlier guard bound, its base,
    /// index and offset, rather than a register: each access of it may fault (arm64's atomics, #539).
    OperandGuarded,
    /// The pointer the instruction accesses starts where it points: its bias, which its check added, is 0 (an
    /// InBoundsAddress's).
    PointerBiasIsZero,
    GuardedOffsetIsZero,  ///< The guard-page address's offset is 0.
    GuardedOffsetEncodes, ///< The guard-page address's offset encodes as an add immediate as it is.
    /// The instruction's operand is transformed before its form takes it (arm64's LSE sub and and: the
    /// operand negated, complemented).
    OperandTransformed,
    /// The guard-page address's offset is past 0 and within an unscaled access's displacement (arm64's ldur:
    /// up to 255 bytes).
    GuardedOffsetUnscaled,
    /// The guard-page address's offset is past an unscaled access's reach, and a scaled access's displacement
    /// (arm64's ldr: a multiple of the access's size, up to 4095 of them).
    GuardedOffsetScaled,
    /// The pointer's bias is within an unscaled access's negative displacement (arm64's ldur: down to -256).
    PointerBiasUnscaled,
    /// The value the instruction stores is the constant 0: the zero register is stored.
    StoredValueIsZero,
    /// The entry the instruction's immediate 0 indexes, of an array the instance context points at, is within
    /// a scaled load's reach (arm64's ldr: at most 4095 entries of its width), so one load reads it.
    ContextEntryInScaledReach,
    // A fact of a GC heap access (#540), of its field's immediates (with ObjectChecked, ReachGrows and
    // ElementAccess above).
    /// A field access's reach, its offset + size, encodes as an add immediate as it is (arm64's 12-bit field,
    /// shifted or not).
    ReachEncodes,
    // Facts of control and calls (#541's F3).
    /// A switch's index is at most its count of targets by its own computation (its upper bound): no guard
    /// keeps it within its jump table (x86-64's SwitchGuard::Bounded).
    SwitchIndexBounded,
    /// The array's element is 1 byte wide: a count of them is their bytes, unshifted (array.copy's).
    ElementIsByte,
    // Facts of one iteration of a ForEach over a spread (#541's E15, IterationFacts): of the element the
    // iteration takes, an argument's or a result's, by the convention's assignment of it.
    InRegister,  ///< The element is passed in a register.
    OnStack,     ///< The element is passed on the stack.
    IsFloat,     ///< The element is a scalar float (f32 or f64).
    IsVector,    ///< The element is a v128.
    IsReference, ///< The element is a reference.
    // Facts of the block's memos that a provider names a register of (#541's L9): where one holds, the
    // provider names the register the memo keeps, and nothing is emitted; where it does not, the row's steps
    // make the value and the provider keeps it.
    /// The table the instruction's immediate 0 names is table 0, whose view the instance context holds
    /// itself.
    TableIsZero,
    /// The instruction's operand 0 needs no zero-extension made: its high half is known zero, or the block
    /// holds a zero-extending copy of it (x86-64's ZeroExtended).
    ZeroExtensionKnown,
    /// An index-clamped memory check's limit, bound - size, is made already: by its bound's definition, or
    /// by the block's check of the same bound and size (BoundLess).
    LimitKnown,
    /// The array an ArrayCheck row checks (the instruction's operand 1; x86-64's SourceArrayCheck: its
    /// operand 3) was checked against its heap under the same heapBase before in the block (the selector's
    /// CheckedObject memo): its offsets are the block's.
    ArrayChecked,
    /// That check read the array's length too, its header's reach checked: the block's length is the array's.
    /// Never without ArrayChecked.
    ArrayLengthRead,
    /// The block has no check of the array that reaches past its header: none, or one an access of its first
    /// bytes made; the check is made or extended to the header. Never with ArrayLengthRead.
    ArrayReachGrows,
    /// The comparison folded into the instruction compares a register with an immediate (x86-64's
    /// FoldedComparison).
    FoldedImmediate,
    /// It compares a register with a word in memory: a dispatch row's TypeId (x86-64's FoldedComparison).
    FoldedMemory,
    /// A memory check's 32-bit index is zero-extended in a register already: a W write's, or the widening its
    /// block's checks of it share, made by an earlier one (arm64's MemoryCheckShares makes it where not).
    /// Never without IndexWidened.
    WideningKnown,
    // A context value's (#541's L2): which field load_context names, and the block's memo of memory 0's view.
    ContextCountdown,   ///< The field is the step countdown (ContextValue::StepCountdown).
    ContextMemoryBound, ///< The field is memory 0's bound (ContextValue::Memory0Bound), not its base.
    MemoryViewKnown, ///< The block loaded memory 0's view already, which a load of its base or bound reuses.
    /// The comparison folded into the instruction is a float ordering, ucomiss or ucomisd of Float registers
    /// (x86-64's FoldedComparison): a branch on it is Pseudo::FloatCompareBranch (#541's L1).
    FoldedFloat,
    /// A context value's register is bound already, so that its load emits nothing (arm64's: the entry
    /// block's load of the countdown the FunctionEntry poll left in its register, or the second of two view
    /// loads one ldp read; #541's L2).
    ContextValueBound,
    /// A load of a word of memory 0's view reads the next instruction's word, right above its own, by the
    /// same ldp (arm64's viewLoadPairedWith()).
    ContextViewPaired,
    /// The function's frame is charged (intermediate::FrameAccounting::Charged), its counts stored, rather
    /// than only checked (#541's L3).
    FrameCharged,
    // A call (#541's L4).
    HasResult,        ///< The instruction has a result.
    PassesResultArea, ///< Its call passes the address of an area its results in memory lie in.
    /// That area's offset from the stack pointer is past one immediate: its address takes two parts.
    ResultAreaPastReach,
    ResultAreaPastAddress, ///< It is past what two parts reach too: the offset is a constant.
    // Facts of one iteration of a ForEach over a spread (IterationFacts), of an element on the stack.
    LocationPastReach,   ///< Its offset is past an access's reach: its address is made in a register first.
    LocationPastAddress, ///< It is past what that address' two parts reach too: the offset is a constant.
    // A frame's enter_frame or leave_frame cost (#541's L3, x86-64's).
    FrameCostFitsByte, ///< The frame's cost (its immediate 0) fits a signed 8-bit immediate.
    FrameCostFitsWord, ///< It fits a signed 32-bit immediate.
    // x86-64's calls (#541's L4).
    /// The element of one iteration of a ForEach over a spread (IterationFacts) is a 32-bit value, an i32 or
    /// an f32, which a load reads at its own width.
    IsNarrow,
    /// The module reloads its instance context after every call (machine::ContextReload::AfterEveryCall): a
    /// dispatched call keeps no copy of the caller's across it.
    ContextReloaded,
    /// The live step countdown a tail call hands its callee's tail entry, with the release it leaves to it,
    /// is in the execution state alone: it is loaded first (#541's L5).
    CountdownStored,
    // An exception's payload (#541's L6).
    HasPayload, ///< The instruction throws values: they go through the host scratch's cells.
};

/// The last Fact: a Facts holds one bit per Fact.
inline constexpr auto LastFact = Fact::HasPayload;

/// The most Facts a Facts holds: one bit of its 128 each (#528's E1, widened from 32 for stages 3 and 4, and
/// from 64 for stages 5 to 7 by #541's E12).
inline constexpr auto FactCapacity = 128U;

static_assert(std::to_underlying(LastFact) < FactCapacity, "Facts holds a bit per Fact in 128 bits");

/// The bits of a Facts, in words of 64: bit k of word w for the Fact of value 64 × w + k.
using FactBits = std::array<uint64_t, 2>;

static_assert(std::tuple_size_v<FactBits> * 64 == FactCapacity, "FactBits holds FactCapacity bits");

/// A set of Facts: one bit per Fact, in two words.
class Facts
{
  public:
    constexpr Facts() noexcept = default;

    /// The set of exactly @p facts.
    /// @param facts The facts it holds.
    template <std::same_as<Fact>... Members>
    constexpr explicit Facts(Members... facts) noexcept:
        _low { (uint64_t { 0 } | ... | lowBitOf(facts)) }, _high { (uint64_t { 0 } | ... | highBitOf(facts)) }
    {
    }

    /// @return This set and @p fact.
    [[nodiscard]] constexpr Facts with(Fact fact) const noexcept
    {
        return fromWords(_low | lowBitOf(fact), _high | highBitOf(fact));
    }

    /// @return Whether the set holds @p fact.
    [[nodiscard]] constexpr bool contains(Fact fact) const noexcept
    {
        return ((_low & lowBitOf(fact)) | (_high & highBitOf(fact))) != 0;
    }

    /// @return Whether the set holds every fact of @p facts.
    [[nodiscard]] constexpr bool containsAll(Facts facts) const noexcept
    {
        return (_low & facts._low) == facts._low && (_high & facts._high) == facts._high;
    }

    /// @return Whether the set holds some fact of @p facts.
    [[nodiscard]] constexpr bool intersects(Facts facts) const noexcept
    {
        return ((_low & facts._low) | (_high & facts._high)) != 0;
    }

    /// @return Whether the set holds no fact.
    [[nodiscard]] constexpr bool empty() const noexcept { return (_low | _high) == 0; }

    /// @return This set and every fact of @p facts.
    [[nodiscard]] constexpr Facts unitedWith(Facts facts) const noexcept
    {
        return fromWords(_low | facts._low, _high | facts._high);
    }

    /// @return The set's bits, bit k of word w for the Fact of value 64 × w + k.
    [[nodiscard]] constexpr FactBits bits() const noexcept { return { _low, _high }; }

    /// @return The set whose bits are @p bits.
    [[nodiscard]] static constexpr Facts fromBits(FactBits bits) noexcept
    {
        return fromWords(bits[0], bits[1]);
    }

    [[nodiscard]] constexpr bool operator==(Facts const&) const noexcept = default;

  private:
    /// @return The set of the words @p low (Facts 0 to 63) and @p high (64 to 127).
    [[nodiscard]] static constexpr Facts fromWords(uint64_t low, uint64_t high) noexcept
    {
        auto facts = Facts {};
        facts._low = low;
        facts._high = high;
        return facts;
    }

    /// @return @p fact's bit in the low word, 0 for a fact of the high one.
    [[nodiscard]] static constexpr uint64_t lowBitOf(Fact fact) noexcept
    {
        auto const value = std::to_underlying(fact);
        return value < 64U ? uint64_t { 1 } << value : 0;
    }

    /// @return @p fact's bit in the high word, 0 for a fact of the low one.
    [[nodiscard]] static constexpr uint64_t highBitOf(Fact fact) noexcept
    {
        auto const value = std::to_underlying(fact);
        return value < 64U ? 0 : uint64_t { 1 } << (value - 64U);
    }

    uint64_t _low = 0;  ///< Facts 0 to 63.
    uint64_t _high = 0; ///< Facts 64 to 127.
};

/// One fact that implies another: whatever computes the first finds the second true too, so no instruction
/// has the first without the second.
struct FactImplication
{
    Fact fact;    ///< The fact.
    Fact implied; ///< What it implies.
};

/// Every fact that implies another. isWellFormed() checks a row under the combinations of its facts that can
/// hold: none that has a fact without what it implies.
inline constexpr auto FactImplications = std::to_array<FactImplication>({
    /// 0 fits any displacement.
    { .fact = Fact::OffsetIsZero, .implied = Fact::OffsetFitsDisplacement },
    /// Every offset is a multiple of 1.
    { .fact = Fact::SpanIsOne, .implied = Fact::OffsetAlignedToSpan },
    /// 1 is a power of two: its division is a shift (machine::unsignedDivision32()).
    { .fact = Fact::DivisorIsOne, .implied = Fact::DivisionByShift },
    /// A word in place is a whole word of its operand.
    { .fact = Fact::WordInPlace, .implied = Fact::WordWhole },
    /// An operand whose high half is known zero needs no zero-extension made (#541's L9).
    { .fact = Fact::HighHalfZero, .implied = Fact::ZeroExtensionKnown },
    /// A widening made already is a widened index's.
    { .fact = Fact::WideningKnown, .implied = Fact::IndexWidened },
    /// An array's length is read with its check.
    { .fact = Fact::ArrayLengthRead, .implied = Fact::ArrayChecked },
    /// An offset past two parts' reach is past one's, and only an area passed or an element on the stack has
    /// one
    /// (#541's L4).
    { .fact = Fact::ResultAreaPastAddress, .implied = Fact::ResultAreaPastReach },
    { .fact = Fact::ResultAreaPastReach, .implied = Fact::PassesResultArea },
    { .fact = Fact::LocationPastAddress, .implied = Fact::LocationPastReach },
    { .fact = Fact::LocationPastReach, .implied = Fact::OnStack },
    /// A cost of an 8-bit immediate fits a 32-bit one (#541's L3).
    { .fact = Fact::FrameCostFitsByte, .implied = Fact::FrameCostFitsWord },
});

/// The facts that hold of one iteration of a ForEach, not of the instruction: its target computes them anew
/// for each iteration, from what the iteration's source gives it, and only a step of a ForEach's body may
/// test them.
inline constexpr auto IterationFacts = Facts { Fact::WordInPlace,
                                               Fact::WordWhole,
                                               Fact::WordLowOdd,
                                               Fact::WordHighOdd,
                                               Fact::WordLowSecond,
                                               Fact::WordHighSecond,
                                               Fact::InRegister,
                                               Fact::OnStack,
                                               Fact::IsFloat,
                                               Fact::IsVector,
                                               Fact::IsReference,
                                               Fact::LocationPastReach,
                                               Fact::LocationPastAddress,
                                               Fact::IsNarrow };

/// @return Whether some instruction of which a row tests @p named can have exactly @p facts of them: none
///         holds without what it implies, where the row tests that too (@p implications). A fact the row
///         does not test is not in @p facts whether or not it holds.
/// @param facts The facts that hold.
/// @param named The facts the row tests.
/// @param implications The facts that imply others: FactImplications, but in a test of the check itself.
[[nodiscard]] constexpr bool isPossible(
    Facts facts, Facts named, std::span<FactImplication const> implications = FactImplications) noexcept
{
    // A loop, not std::ranges::none_of(): isWellFormed() asks once a combination, at build time, where each
    // call through a standard algorithm costs constexpr steps (libstdc++'s more than libc++'s).
    for (auto const& implication: implications)
        if (facts.contains(implication.fact) && named.contains(implication.implied)
            && !facts.contains(implication.implied))
            return false;
    return true;
}

/// What a Derive step's provider does to the code. A provider is C++ a step calls, not data: each target's
/// table of them (its StepProviders.def) marks each, and scripts/lowering-data-lists.txt's [provider] lists
/// those that emit code, which #528 makes steps.
enum class ProviderEffect : uint8_t
{
    EmitsNothing, ///< It names a register that already holds the value, or creates one: no instruction.
    EmitsCode,    ///< It may emit instructions (the first time, where it keeps a memo).
};

/// @return Whether @p table holds one row per enumerator of its provider enum, at the enumerator's index,
///         @p provider the member that names it.
template <typename Row, typename Provider>
[[nodiscard]] constexpr bool isProviderTable(std::span<Row const> table, Provider Row::* provider) noexcept
{
    for (auto const index: std::views::iota(std::size_t { 0 }, table.size()))
        if (static_cast<std::size_t>(std::to_underlying(table[index].*provider)) != index)
            return false;
    return true;
}

/// @return Whether @p table holds one row per enumerator of its provider enum, at the enumerator's index.
template <typename Row, std::size_t N, typename Provider>
[[nodiscard]] constexpr bool isProviderTable(std::array<Row, N> const& table,
                                             Provider Row::* provider) noexcept
{
    return isProviderTable(std::span<Row const>(table), provider);
}

/// What a step does.
enum class StepKind : uint8_t
{
    Instruction, ///< A target instruction: `form` is the target's Mnemonic.
    Pseudo,      ///< A target pseudo-instruction: `form` is the target's Pseudo.
    Trap,        ///< A conditional branch to the trap `trap`, emitted as a trap site.
    Constant,    ///< Materializes a constant into a register.
    Copy,        ///< Copies one register into another.
    Derive,      ///< Defines a register by a derived-operand provider: `derive` names it.
    /// Binds the result to its operands (a guarded address of slots), or a register slot to the register
    /// another slot names, and emits nothing.
    Bind,
    /// Opens a bounded loop: the steps up to its EndForEach, its body, applied once per iteration of the
    /// source `form` names (the target's), at most its first operand's Immediate times. Each iteration has
    /// facts of its own (IterationFacts) and reads its index (Slot::Iteration) and immediates strided by it
    /// (Slot::IterationImmediate). A register the body defines is the iteration's own: it is defined
    /// anew by the next iteration and is undefined after the loop. Its optional second and third operands
    /// carry a value through the iterations: the second, a register defined before the loop (UseDef), is
    /// the register the third, a register of the body's (Value), holds at the end of an iteration that
    /// defines it; one the body only rewrites in place (UseDef) needs no carry. It emits nothing itself.
    ForEach,
    EndForEach, ///< Closes the body its ForEach opened.
    /// Sets the successors of the block the row ends: the edges its operands name (Slot::Edge, EdgeList), or
    /// none for a block that has none (a trap's). Emits nothing (#541's E14).
    SetEdges,
    /// Calls the runtime stub `form` (a RuntimeStub) under the target's host convention, as its callStub()
    /// does: its operands the words it passes after the execution state and the instance context, in order,
    /// each a register it reads, then, if its last operand defines a register (Role::Def), that register the
    /// stub's value. It defines nothing else (#541's E16).
    StubCall,
    /// Writes its one operand, an immediate, into operand `form` of the function's Entry pseudo-instruction,
    /// which the prologue reads (the FunctionEntry poll, the frame's charge). Emits nothing (#541's E17).
    EntryOperand,
};

/// A value a step names: a register of the instruction (its operands and result), a temporary of each
/// register class, or a value that is no register.
enum class Slot : uint8_t
{
    Result,               ///< The instruction's result.
    Operand0,             ///< The instruction's first operand.
    Operand1,             ///< Its second operand.
    Operand2,             ///< Its third operand.
    Operand3,             ///< Its fourth operand.
    General0,             ///< A general-purpose temporary.
    General1,             ///< A general-purpose temporary.
    General2,             ///< A general-purpose temporary.
    General3,             ///< A general-purpose temporary.
    General4,             ///< A general-purpose temporary.
    General5,             ///< A general-purpose temporary.
    General6,             ///< A general-purpose temporary.
    General7,             ///< A general-purpose temporary.
    Float0,               ///< A floating-point temporary.
    Float1,               ///< A floating-point temporary.
    Float2,               ///< A floating-point temporary.
    Float3,               ///< A floating-point temporary.
    Vector0,              ///< A vector temporary.
    Vector1,              ///< A vector temporary.
    Vector2,              ///< A vector temporary.
    Vector3,              ///< A vector temporary.
    Vector4,              ///< A vector temporary.
    Vector5,              ///< A vector temporary.
    Vector6,              ///< A vector temporary.
    Vector7,              ///< A vector temporary.
    Immediate,            ///< The constant `value`.
    InstructionImmediate, ///< An immediate of the IR instruction: `a` which, `b` its transform.
    Condition,            ///< The condition code `value`.
    Memory,     ///< An address: `a` its base slot, `b` its index slot (None for none), `value` the rest.
    ClampZero,  ///< The function's zero constant, which a clamp selects.
    Pool,       ///< The constant pool's entry `value`.
    General8,   ///< A general-purpose temporary.
    General9,   ///< A general-purpose temporary.
    General10,  ///< A general-purpose temporary.
    General11,  ///< A general-purpose temporary.
    Result1,    ///< The instruction's second result, of an instruction of two.
    FoldedLoad, ///< The memory operand of the load folded into the instruction's operand `a`.
    /// The guarded address the instruction's operand `a` is, folded into its accesses (Fact::AddressFolded),
    /// moved on by the displacement `value` names as a Memory operand's does.
    OperandAddress,
    Folded0,   ///< The first operand of the instruction the row folds, a register defined on entry.
    Folded1,   ///< Its second operand.
    Iteration, ///< The index of the ForEach iteration that runs the step, from 0, as an immediate.
    /// An immediate of the IR instruction strided by the ForEach iteration that runs the step: the immediate
    /// `a` + `value` × the iteration's index, `b` its transform (an InstructionImmediate's).
    IterationImmediate,
    /// A physical register of the target's, its number `value`, in the step's role: one the step names by
    /// itself, outside the allocator's virtual registers (x86-64's rax of a compare-exchange). Not tracked by
    /// isWellFormed().
    Physical,
    General12, ///< A general-purpose temporary (#540: an allocation's inline fast path).
    General13, ///< A general-purpose temporary.
    General14, ///< A general-purpose temporary (#540: a cast to a defined type).
    General15, ///< A general-purpose temporary.
    General16, ///< A general-purpose temporary.
    General17, ///< A general-purpose temporary.
    General18, ///< A general-purpose temporary.
    General19, ///< A general-purpose temporary.
    General20, ///< A general-purpose temporary.
    General21, ///< A general-purpose temporary.
    General22, ///< A general-purpose temporary.
    General23, ///< A general-purpose temporary.
    General24, ///< A general-purpose temporary.
    General25, ///< A general-purpose temporary.
    General26, ///< A general-purpose temporary.
    // Edges and spreads (#541's E14, E15).
    Edge,     ///< The label of the instruction's successor `a`, its edge's (a LabelOperand).
    EdgeList, ///< The labels of every successor from `a` on, spread into one operand each, in order.
    /// A list of the instruction's, spread into one operand each, in order: `b` its SpreadRule, `a` its
    /// first element.
    Spread,
    /// How many elements the spread of SpreadRule `b` from element `a` on has, as an immediate (a switch's
    /// count of targets).
    SpreadCount,
    /// The element the ForEach iteration over a spread that runs the step takes (its register, or its
    /// label), in the step operand's role.
    IterationOperand,
    /// Where the convention passes that element: its stack offset, as an immediate.
    IterationLocation,
    General27, ///< A general-purpose temporary (#541: array.copy's inline path).
    General28, ///< A general-purpose temporary.
    General29, ///< A general-purpose temporary.
    General30, ///< A general-purpose temporary.
    General31, ///< A general-purpose temporary.
    General32, ///< A general-purpose temporary.
    General33, ///< A general-purpose temporary.
    General34, ///< A general-purpose temporary.
    General35, ///< A general-purpose temporary.
    General36, ///< A general-purpose temporary.
    General37, ///< A general-purpose temporary.
    General38, ///< A general-purpose temporary (#541's L0: arm64's array.copy).
    /// The registers a call of the convention `value` (a machine::Convention) clobbers, as one operand: what
    /// a poll's slow path keeps (#541's L2).
    Clobber,
    // A return's (#541's L3).
    /// The value a return passes in result register `a` of the internal convention (its integer results, then
    /// its float ones, by position), read; the immediate 0 where it passes none there.
    ResultRegister,
    /// The bytes of the function's stack parameters, which its ret pops (a callee-cleanup convention's), as
    /// an immediate.
    PoppedBytes,
    None, ///< No value: an unused operand, or a Memory operand without an index.
};

/// The number of Slot enumerators.
inline constexpr auto SlotCount = std::size_t { std::to_underlying(Slot::None) + 1U };

/// What a Slot names: a register of a class, or a value that is no register. A target classifies a slot by
/// its kind, never by its position among the enumerators, which every target's additions move.
enum class SlotKind : uint8_t
{
    Value,   ///< No register: an immediate, a condition, an address, a pool entry, a folded load, or None.
    Result,  ///< The instruction's result, a register of its type.
    Operand, ///< A register of the instruction's operands, defined before the first step.
    /// A register defined before the first step that isWellFormed() does not track (arm64's folded operands).
    Entry,
    General, ///< A general-purpose register a step defines: a temporary, or an instruction's second result.
    Float,   ///< A floating-point temporary.
    Vector,  ///< A vector temporary.
};

/// One row of SlotKinds.
struct SlotKindRow
{
    Slot slot;     ///< The slot; equal to the row's index.
    SlotKind kind; ///< What it names.
};

/// The kind of every Slot, at the index of its enumerator.
inline constexpr auto SlotKinds = std::to_array<SlotKindRow>({
    { .slot = Slot::Result, .kind = SlotKind::Result },
    { .slot = Slot::Operand0, .kind = SlotKind::Operand },
    { .slot = Slot::Operand1, .kind = SlotKind::Operand },
    { .slot = Slot::Operand2, .kind = SlotKind::Operand },
    { .slot = Slot::Operand3, .kind = SlotKind::Operand },
    { .slot = Slot::General0, .kind = SlotKind::General },
    { .slot = Slot::General1, .kind = SlotKind::General },
    { .slot = Slot::General2, .kind = SlotKind::General },
    { .slot = Slot::General3, .kind = SlotKind::General },
    { .slot = Slot::General4, .kind = SlotKind::General },
    { .slot = Slot::General5, .kind = SlotKind::General },
    { .slot = Slot::General6, .kind = SlotKind::General },
    { .slot = Slot::General7, .kind = SlotKind::General },
    { .slot = Slot::Float0, .kind = SlotKind::Float },
    { .slot = Slot::Float1, .kind = SlotKind::Float },
    { .slot = Slot::Float2, .kind = SlotKind::Float },
    { .slot = Slot::Float3, .kind = SlotKind::Float },
    { .slot = Slot::Vector0, .kind = SlotKind::Vector },
    { .slot = Slot::Vector1, .kind = SlotKind::Vector },
    { .slot = Slot::Vector2, .kind = SlotKind::Vector },
    { .slot = Slot::Vector3, .kind = SlotKind::Vector },
    { .slot = Slot::Vector4, .kind = SlotKind::Vector },
    { .slot = Slot::Vector5, .kind = SlotKind::Vector },
    { .slot = Slot::Vector6, .kind = SlotKind::Vector },
    { .slot = Slot::Vector7, .kind = SlotKind::Vector },
    { .slot = Slot::Immediate, .kind = SlotKind::Value },
    { .slot = Slot::InstructionImmediate, .kind = SlotKind::Value },
    { .slot = Slot::Condition, .kind = SlotKind::Value },
    { .slot = Slot::Memory, .kind = SlotKind::Value },
    { .slot = Slot::ClampZero, .kind = SlotKind::Value },
    { .slot = Slot::Pool, .kind = SlotKind::Value },
    { .slot = Slot::General8, .kind = SlotKind::General },
    { .slot = Slot::General9, .kind = SlotKind::General },
    { .slot = Slot::General10, .kind = SlotKind::General },
    { .slot = Slot::General11, .kind = SlotKind::General },
    { .slot = Slot::Result1, .kind = SlotKind::General },
    { .slot = Slot::FoldedLoad, .kind = SlotKind::Value },
    { .slot = Slot::OperandAddress, .kind = SlotKind::Value },
    { .slot = Slot::Folded0, .kind = SlotKind::Entry },
    { .slot = Slot::Folded1, .kind = SlotKind::Entry },
    { .slot = Slot::Iteration, .kind = SlotKind::Value },
    { .slot = Slot::IterationImmediate, .kind = SlotKind::Value },
    { .slot = Slot::Physical, .kind = SlotKind::Value },
    { .slot = Slot::General12, .kind = SlotKind::General },
    { .slot = Slot::General13, .kind = SlotKind::General },
    { .slot = Slot::General14, .kind = SlotKind::General },
    { .slot = Slot::General15, .kind = SlotKind::General },
    { .slot = Slot::General16, .kind = SlotKind::General },
    { .slot = Slot::General17, .kind = SlotKind::General },
    { .slot = Slot::General18, .kind = SlotKind::General },
    { .slot = Slot::General19, .kind = SlotKind::General },
    { .slot = Slot::General20, .kind = SlotKind::General },
    { .slot = Slot::General21, .kind = SlotKind::General },
    { .slot = Slot::General22, .kind = SlotKind::General },
    { .slot = Slot::General23, .kind = SlotKind::General },
    { .slot = Slot::General24, .kind = SlotKind::General },
    { .slot = Slot::General25, .kind = SlotKind::General },
    { .slot = Slot::General26, .kind = SlotKind::General },
    { .slot = Slot::Edge, .kind = SlotKind::Value },
    { .slot = Slot::EdgeList, .kind = SlotKind::Value },
    { .slot = Slot::Spread, .kind = SlotKind::Value },
    { .slot = Slot::SpreadCount, .kind = SlotKind::Value },
    { .slot = Slot::IterationOperand, .kind = SlotKind::Value },
    { .slot = Slot::IterationLocation, .kind = SlotKind::Value },
    { .slot = Slot::General27, .kind = SlotKind::General },
    { .slot = Slot::General28, .kind = SlotKind::General },
    { .slot = Slot::General29, .kind = SlotKind::General },
    { .slot = Slot::General30, .kind = SlotKind::General },
    { .slot = Slot::General31, .kind = SlotKind::General },
    { .slot = Slot::General32, .kind = SlotKind::General },
    { .slot = Slot::General33, .kind = SlotKind::General },
    { .slot = Slot::General34, .kind = SlotKind::General },
    { .slot = Slot::General35, .kind = SlotKind::General },
    { .slot = Slot::General36, .kind = SlotKind::General },
    { .slot = Slot::General37, .kind = SlotKind::General },
    { .slot = Slot::General38, .kind = SlotKind::General },
    { .slot = Slot::Clobber, .kind = SlotKind::Value },
    { .slot = Slot::ResultRegister, .kind = SlotKind::Value },
    { .slot = Slot::PoppedBytes, .kind = SlotKind::Value },
    { .slot = Slot::None, .kind = SlotKind::Value },
});

static_assert(
    [] {
        if (SlotKinds.size() != SlotCount)
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, SlotKinds.size()))
            if (std::to_underlying(SlotKinds[index].slot) != index)
                return false;
        return true;
    }(),
    "SlotKinds must hold one row per Slot, at the index of its enumerator");

/// @return What @p slot names.
[[nodiscard]] constexpr SlotKind slotKindOf(Slot slot) noexcept
{
    return SlotKinds[std::to_underlying(slot)].kind;
}

/// @return Whether @p slot names a register, whose definition isWellFormed() tracks.
[[nodiscard]] constexpr bool isRegisterSlot(Slot slot) noexcept
{
    auto const kind = slotKindOf(slot);
    return kind != SlotKind::Value && kind != SlotKind::Entry;
}

/// A list of an instruction's that one operand of a step spreads into one operand per element, in order
/// (Slot::Spread, SpreadCount), or that a ForEach iterates over (forEachOperand(); #541's E15). The target's
/// interpreter expands it from the instruction, its CallLayout and its ConventionRow's assignment: a ForEach
/// visits a call's arguments or results themselves, in order; spread into the operands of a call's
/// pseudo-instruction they are one operand per register position of its CallLayout (the arguments' with the
/// result area's pointer after them, where the layout has one), an immediate 0 where nothing is passed there.
/// Where the convention passes that pointer in an argument register instead (x86-64's), it takes that
/// register's position; a stub call's words spread so take the positions of its two pointers too.
enum class SpreadRule : uint8_t
{
    WasmArguments, ///< A call's arguments, as the internal convention passes them.
    HostArguments, ///< A host call's arguments, as the host convention passes them.
    StubArguments, ///< A stub call's words, as the host convention passes them after its two pointers.
    Results,       ///< The instruction's results.
    TrailingTypes, ///< The types its trailing immediates name (a call's results' types).
    Edges,         ///< Its successors' labels (Slot::EdgeList's).
    /// The bytes of a call's stack arguments: one element where it passes any, none where it passes none
    /// (#541's L4).
    StackBytes,
    /// A return's values the internal convention returns past its result registers, in the caller's area, in
    /// order (#541's L3).
    ReturnedInArea,
    /// The release of its frame a tail call leaves to its callee's tail entry (#541's L5): the frame's cost
    /// or that it leaves none, the callee's cost where the call names its callee, and the live step
    /// countdown, 0 where it leaves none.
    TailRelease,
    /// The values an exception carries, each at its cell of the host scratch (#541's L6): what a throw stores
    /// there, or the one a handler reads.
    Payload,
    /// A tail call's two stack-argument areas (#541's L5, x86-64's): the bytes of its function's own, which
    /// its jump leaves, and of its callee's, which it moves into their place.
    TailAreas,
};

/// The last SpreadRule.
inline constexpr auto LastSpreadRule = SpreadRule::TailAreas;

/// The most Slots a SlotSet holds: one bit of its 128 each (#541's E13, widened from 64).
inline constexpr auto SlotSetCapacity = std::size_t { 128 };

static_assert(SlotCount <= SlotSetCapacity, "a SlotSet holds one bit per Slot in 128 bits");

/// A set of Slots, one bit per Slot in two words: the registers isWellFormed() finds defined, read or
/// reserved. Its checks run at build time only.
class SlotSet
{
  public:
    constexpr SlotSet() noexcept = default;

    /// The set of exactly @p slots.
    /// @param slots The slots it holds.
    template <std::same_as<Slot>... Members>
    constexpr explicit SlotSet(Members... slots) noexcept:
        _low { (uint64_t { 0 } | ... | lowBitOf(slots)) }, _high { (uint64_t { 0 } | ... | highBitOf(slots)) }
    {
    }

    /// @return This set and @p slot.
    [[nodiscard]] constexpr SlotSet with(Slot slot) const noexcept
    {
        return fromWords(_low | lowBitOf(slot), _high | highBitOf(slot));
    }

    /// @return Whether the set holds @p slot.
    [[nodiscard]] constexpr bool contains(Slot slot) const noexcept
    {
        return ((_low & lowBitOf(slot)) | (_high & highBitOf(slot))) != 0;
    }

    /// @return Whether the set holds some slot of @p slots.
    [[nodiscard]] constexpr bool intersects(SlotSet slots) const noexcept
    {
        return ((_low & slots._low) | (_high & slots._high)) != 0;
    }

    /// @return Whether the set holds no slot.
    [[nodiscard]] constexpr bool empty() const noexcept { return (_low | _high) == 0; }

    /// @return This set and every slot of @p slots.
    [[nodiscard]] constexpr SlotSet unitedWith(SlotSet slots) const noexcept
    {
        return fromWords(_low | slots._low, _high | slots._high);
    }

    /// @return This set without any slot of @p slots.
    [[nodiscard]] constexpr SlotSet minus(SlotSet slots) const noexcept
    {
        return fromWords(_low & ~slots._low, _high & ~slots._high);
    }

    [[nodiscard]] constexpr bool operator==(SlotSet const&) const noexcept = default;

  private:
    /// @return The set of the words @p low (Slots 0 to 63) and @p high (64 to 127).
    [[nodiscard]] static constexpr SlotSet fromWords(uint64_t low, uint64_t high) noexcept
    {
        auto slots = SlotSet {};
        slots._low = low;
        slots._high = high;
        return slots;
    }

    /// @return @p slot's bit in the low word, 0 for a slot of the high one.
    [[nodiscard]] static constexpr uint64_t lowBitOf(Slot slot) noexcept
    {
        auto const value = std::to_underlying(slot);
        return value < 64U ? uint64_t { 1 } << value : 0;
    }

    /// @return @p slot's bit in the high word, 0 for a slot of the low one.
    [[nodiscard]] static constexpr uint64_t highBitOf(Slot slot) noexcept
    {
        auto const value = std::to_underlying(slot);
        return value < 64U ? 0 : uint64_t { 1 } << (value - 64U);
    }

    uint64_t _low = 0;  ///< Slots 0 to 63.
    uint64_t _high = 0; ///< Slots 64 to 127.
};

/// The register each slot of a row's steps is bound to, by the slot's index, and the set of those bound: what
/// a target's interpreter keeps of a row per instruction. A slot is unbound until bound, and a new one has
/// none bound; a slot's word is read only while it is bound, and unbinding a slot clears its bit in the set
/// alone, its word left as it was (#541: a std::optional per slot is twice the bytes to clear and copy).
/// @tparam Register The target's register (machine::VirtualRegister).
template <typename Register>
class SlotRegisters
{
  public:
    /// @return The register the slot of index @p slot is bound to, none where it is unbound.
    [[nodiscard]] constexpr std::optional<Register> operator[](std::size_t slot) const noexcept
    {
        if (!contains(static_cast<Slot>(slot)))
            return std::nullopt;
        return _registers[slot];
    }

    /// @return Whether @p slot is bound.
    [[nodiscard]] constexpr bool contains(Slot slot) const noexcept { return _bound.contains(slot); }

    /// Binds @p slot to @p reg.
    constexpr void bind(Slot slot, Register reg) noexcept
    {
        _registers[std::to_underlying(slot)] = reg;
        _bound = _bound.with(slot);
    }

    /// Binds @p slot to @p reg where it holds one, else unbinds it.
    constexpr void bind(Slot slot, std::optional<Register> reg) noexcept
    {
        if (reg)
            bind(slot, *reg);
        else
            unbind(slot);
    }

    /// Unbinds @p slot.
    constexpr void unbind(Slot slot) noexcept { _bound = _bound.minus(SlotSet { slot }); }

  private:
    std::array<Register, SlotCount> _registers {}; ///< Each bound slot's register, by the slot's index.
    SlotSet _bound {};                             ///< The slots bound.
};

/// How a step's operand takes its slot: the Writer's operand kinds, and a value that is no register.
enum class Role : uint8_t
{
    Def,    ///< The step defines the register.
    Use,    ///< The step reads the register.
    UseDef, ///< The step reads the register, then writes it.
    Early,  ///< The step defines the register before it reads its uses (an early clobber).
    Value,  ///< A value that is no register: an immediate, a condition, a memory operand.
};

/// One operand of a step.
struct StepOperand
{
    Slot slot = Slot::None;  ///< The value it names.
    Role role = Role::Value; ///< How the step takes it.
    uint8_t a = 0;           ///< Memory: its base Slot; InstructionImmediate: which immediate.
    uint8_t b = 0; ///< Memory: its index Slot (Slot::None for none); InstructionImmediate: its transform.
    /// Immediate: the constant; Condition: the code; Memory: scale and displacement source;
    /// IterationImmediate: its stride.
    int32_t value = 0;
};

/// The most operands a step takes: six, arm64's exclusive loops' pseudo-instructions' (#539).
inline constexpr auto MaxStepOperands = std::size_t { 6 };

/// One step of a row: what it emits, over which slots, under which facts.
struct Step
{
    StepKind kind = StepKind::Instruction;                ///< What the step does.
    uint16_t form = 0;                                    ///< The target's Mnemonic or Pseudo.
    std::array<StepOperand, MaxStepOperands> operands {}; ///< Its operands; the first `count` are used.
    uint8_t count = 0;                                    ///< How many operands it takes.
    Facts when {};   ///< The facts that must all hold for the step to apply.
    Facts unless {}; ///< The facts none of which may hold for the step to apply.
    runtime::TrapCode trap = runtime::TrapCode::Unreachable; ///< A Trap step's code.
    uint16_t derive = 0;                                     ///< A Derive step's provider, the target's.
};

/// @return Whether @p step applies to an instruction of which @p facts hold.
[[nodiscard]] constexpr bool appliesUnder(Step const& step, Facts facts) noexcept
{
    return facts.containsAll(step.when) && !facts.intersects(step.unless);
}

/// @return Every fact a step of @p steps names, in its `when` or its `unless`: the facts a target computes
/// for
///         the row, and no others.
[[nodiscard]] constexpr Facts namedFactsOf(std::span<Step const> steps) noexcept
{
    auto named = Facts {};
    for (auto const& step: steps)
        named = named.unitedWith(step.when).unitedWith(step.unless);
    return named;
}

/// How a row's steps are emitted (#528's E3): a row of one plain instruction skips the step loop, making the
/// same Writer calls, so that the most common rows cost what the handwritten code did.
enum class StepRowShape : uint8_t
{
    Steps,  ///< Any row: each step that applies, in order, through the step loop.
    Single, ///< One Instruction step under no facts, each operand a register slot or an Immediate.
};

/// @return Whether @p operand is plain: a register slot in a register role, or an Immediate.
[[nodiscard]] constexpr bool isPlainOperand(StepOperand const& operand) noexcept
{
    if (operand.slot == Slot::Immediate)
        return operand.role == Role::Value;
    return isRegisterSlot(operand.slot) && operand.role != Role::Value;
}

/// @return The shape of a row of @p steps: Single for one plain Instruction step under no facts.
[[nodiscard]] constexpr StepRowShape shapeOf(std::span<Step const> steps) noexcept
{
    if (steps.size() != 1)
        return StepRowShape::Steps;
    auto const& step = steps.front();
    auto const isPlain = step.kind == StepKind::Instruction && step.when.empty() && step.unless.empty()
                         && step.count <= MaxStepOperands
                         && std::ranges::all_of(std::span(step.operands).first(step.count), isPlainOperand);
    return isPlain ? StepRowShape::Single : StepRowShape::Steps;
}

// --- Row forms (#528's E2) ---------------------------------------------------------------------------------
//
// One row of steps may serve every selection row of its shape: a step's form, or a Condition operand's code,
// may name the selection row's own rather than one of its own, which the target's interpreter resolves when
// it emits the row for a selection row (resolveRowForm(), resolveRowCondition()).

/// A step's form that names its selection row's main form rather than a form of its own.
inline constexpr auto RowFormValue = uint16_t { 0xFFFF };

/// A step's form that names its selection row's alternate form (an imm8 variant, a count of 0's copy).
inline constexpr auto RowAlternateValue = uint16_t { 0xFFFE };

/// The value of a Condition operand that names its selection row's condition.
inline constexpr auto RowConditionValue = int32_t { -1 };

/// The forms below RowAlternateValue a target's forms (its Mnemonics or Pseudos) may take: a form at or above
/// it would read as a row form.
inline constexpr auto RowFormFirstValue = RowAlternateValue;

/// A step of @p kind and @p form of @p operands, applying under @p when and none of @p unless.
/// @param kind What the step does.
/// @param form Its form: the target's Mnemonic or Pseudo, or a row form.
/// @param operands Its operands, at most MaxStepOperands.
/// @param when The facts that must all hold.
/// @param unless The facts none of which may hold.
/// @return The step.
[[nodiscard]] constexpr Step makeStep(StepKind kind,
                                      uint16_t form,
                                      std::initializer_list<StepOperand> operands,
                                      Facts when = {},
                                      Facts unless = {}) noexcept
{
    auto step = Step { .kind = kind, .form = form, .when = when, .unless = unless };
    for (auto const position: std::views::iota(std::size_t { 0 }, std::min(operands.size(), MaxStepOperands)))
        step.operands[position] = operands.begin()[position];
    step.count = static_cast<uint8_t>(operands.size());
    return step;
}

/// The selection row's main form of @p operands.
/// @param operands Its operands, in the form's encoding row's order.
/// @param when The facts that must all hold.
/// @param unless The facts none of which may hold.
/// @return The step.
[[nodiscard]] consteval Step rowForm(std::initializer_list<StepOperand> operands,
                                     Facts when = {},
                                     Facts unless = {}) noexcept
{
    return makeStep(StepKind::Instruction, RowFormValue, operands, when, unless);
}

/// The selection row's alternate form of @p operands.
/// @param operands Its operands, in the form's encoding row's order.
/// @param when The facts that must all hold.
/// @param unless The facts none of which may hold.
/// @return The step.
[[nodiscard]] consteval Step rowAlternate(std::initializer_list<StepOperand> operands,
                                          Facts when = {},
                                          Facts unless = {}) noexcept
{
    return makeStep(StepKind::Instruction, RowAlternateValue, operands, when, unless);
}

/// The selection row's condition, as a Condition operand.
/// @return The operand.
[[nodiscard]] constexpr StepOperand rowCondition() noexcept
{
    return { .slot = Slot::Condition, .role = Role::Value, .value = RowConditionValue };
}

/// @return Whether @p form names a selection row's form (RowFormValue, RowAlternateValue), not one of its
/// own.
[[nodiscard]] constexpr bool isRowForm(uint16_t form) noexcept
{
    return form >= RowFormFirstValue;
}

/// The target form a step's @p form names.
/// @tparam Form The target's form type: its Mnemonic.
/// @param form The step's form.
/// @param main The selection row's main form, which RowFormValue names.
/// @param alternate The selection row's alternate form, which RowAlternateValue names.
/// @return @p main, @p alternate, or the form @p form is.
template <typename Form>
[[nodiscard]] constexpr Form resolveRowForm(uint16_t form, Form main, Form alternate) noexcept
{
    if (form == RowFormValue)
        return main;
    if (form == RowAlternateValue)
        return alternate;
    return static_cast<Form>(form);
}

/// The condition a Condition operand's @p value names.
/// @tparam Condition The target's condition code type.
/// @param value The operand's value.
/// @param row The selection row's condition, which RowConditionValue names.
/// @return @p row, or the condition @p value is.
template <typename Condition>
[[nodiscard]] constexpr Condition resolveRowCondition(int32_t value, Condition row) noexcept
{
    return value == RowConditionValue ? row : static_cast<Condition>(value);
}

/// Whether a row's steps are well formed, and if not, the first fault found.
enum class WellFormedness : uint8_t
{
    Ok,                ///< Well formed under every combination of the facts it names.
    ReadBeforeDefined, ///< A register is read under some combination before a step defines it.
    DefinedTwice,      ///< A register is defined twice under some combination, or an operand defined at all.
    NeverApplies,      ///< A step applies under no combination of the facts.
    ResultUndefined,   ///< The result is undefined at the end under some combination.
    TooManyFacts,      ///< The steps name more than MaxStepFacts facts.
    TooManyOperands,   ///< A step's count is above MaxStepOperands.
    TooManySteps,      ///< The row has more than MaxSteps steps.
    ResultDefined,     ///< A row of no result (RowResult::None) defines the result under some combination.
    /// A ForEach without its EndForEach or nested in another, an EndForEach without its ForEach, either under
    /// facts, a bound of no iteration or above MaxForEachIterations, or a carry that is no register of the
    /// row's (an operand, a Value) or the same register twice.
    MalformedForEach,
    /// A step outside a ForEach's body tests an iteration's fact (IterationFacts) or reads its index or a
    /// strided immediate.
    IterationOutsideForEach,
    /// A register a Reserve step created (the target's reserving provider) that no later step defines under
    /// some combination: before the end of the ForEach body the Reserve is in, or of the row. It would carry
    /// into the next iteration's definition, or past the row.
    ReserveUnconsumed,
    /// A StubCall step that defines a register in an operand but its last, or rewrites one (#541's E16).
    MalformedStubCall,
    /// An edge, a spread or a spread's count in a role other than Value, a SetEdges step naming anything but
    /// edges, an EntryOperand step of anything but one immediate (#541's E14, E15, E17), or a Reserve step
    /// of anything but a register slot.
    MalformedOperand,
};

/// Whether a row's instruction has a result, which its steps must then define.
enum class RowResult : uint8_t
{
    Defined, ///< It has one: the steps define Slot::Result under every combination of their facts.
    None,    ///< It has none (a check that only traps): no step defines Slot::Result.
};

/// The most steps one row may have: isWellFormed() keeps a bit per step, in one word.
inline constexpr auto MaxSteps = std::size_t { 64 };

/// The most facts one row's steps may name: isWellFormed() checks 2^k combinations, which bounds its work.
inline constexpr auto MaxStepFacts = 8U;

/// The most iterations a ForEach's bound may name.
inline constexpr auto MaxForEachIterations = 64;

/// The ForEach over @p source's iterations, at most @p bound of them, its body the steps up to the next
/// endForEach(); carrying, where @p carry is not Slot::None, the register @p next holds at the end of an
/// iteration that defines it into @p carry, a register defined before the loop.
/// @param source The target's iteration source.
/// @param bound The most iterations, 1 to MaxForEachIterations.
/// @param carry The carried register, or Slot::None for none.
/// @param next The body's register it takes at the end of an iteration that defines it.
/// @return The step.
[[nodiscard]] constexpr Step forEach(uint16_t source,
                                     int32_t bound,
                                     Slot carry = Slot::None,
                                     Slot next = Slot::None) noexcept
{
    auto step = Step { .kind = StepKind::ForEach, .form = source };
    step.operands[0] = { .slot = Slot::Immediate, .role = Role::Value, .value = bound };
    step.count = 1;
    if (carry == Slot::None)
        return step;
    step.operands[1] = { .slot = carry, .role = Role::UseDef };
    step.operands[2] = { .slot = next, .role = Role::Value };
    step.count = 3;
    return step;
}

/// The end of the body of the ForEach before it.
/// @return The step.
[[nodiscard]] constexpr Step endForEach() noexcept
{
    return Step { .kind = StepKind::EndForEach };
}

/// The `a` of a ForEach's bound operand that makes it a ForEach over a spread (forEachOperand()): as many
/// iterations as the instruction's list has, unbounded by MaxForEachIterations.
inline constexpr auto SpreadBound = uint8_t { 1 };

/// The ForEach over the elements of @p rule's list from element @p first on, as many as the instruction has
/// (#541's E15), its body the steps up to the next endForEach(); carrying @p carry as forEach() does. Each
/// iteration takes its element (Slot::IterationOperand), where the convention passes it
/// (Slot::IterationLocation), and its facts (InRegister, OnStack, IsFloat, IsVector, IsReference). Its body
/// is checked once, as every iteration begins as the first.
/// @param rule The list.
/// @param first Its first element.
/// @param carry The carried register, or Slot::None for none.
/// @param next The body's register it takes at the end of an iteration that defines it.
/// @return The step.
[[nodiscard]] constexpr Step forEachOperand(SpreadRule rule,
                                            uint8_t first = 0,
                                            Slot carry = Slot::None,
                                            Slot next = Slot::None) noexcept
{
    auto step = forEach(0, 1, carry, next);
    step.operands[0] = {
        .slot = Slot::Spread, .role = Role::Value, .a = first, .b = std::to_underlying(rule)
    };
    return step;
}

/// @return Whether @p step, a ForEach, iterates over a spread (forEachOperand()) rather than a bounded
/// source.
[[nodiscard]] constexpr bool iteratesOverSpread(Step const& step) noexcept
{
    return step.kind == StepKind::ForEach && step.count >= 1 && step.operands[0].slot == Slot::Spread;
}

/// The value a return passes in result register @p position of the internal convention, or the immediate 0
/// (Slot::ResultRegister).
/// @return The operand.
[[nodiscard]] consteval StepOperand resultRegister(uint8_t position) noexcept
{
    return { .slot = Slot::ResultRegister, .role = Role::Value, .a = position };
}

/// The bytes of the function's stack parameters its ret pops, as an immediate (Slot::PoppedBytes).
/// @return The operand.
[[nodiscard]] consteval StepOperand poppedBytes() noexcept
{
    return { .slot = Slot::PoppedBytes, .role = Role::Value };
}

/// The element of the ForEach iteration over a spread that runs the step, in @p role.
/// @return The operand.
[[nodiscard]] consteval StepOperand iterationOperand(Role role = Role::Use) noexcept
{
    return { .slot = Slot::IterationOperand, .role = role };
}

/// Where the convention passes the element of the ForEach iteration over a spread, as an immediate.
/// @return The operand.
[[nodiscard]] consteval StepOperand iterationLocation() noexcept
{
    return { .slot = Slot::IterationLocation, .role = Role::Value };
}

/// The label of the instruction's successor @p successor (#541's E14).
/// @return The operand.
[[nodiscard]] consteval StepOperand edge(uint8_t successor) noexcept
{
    return { .slot = Slot::Edge, .role = Role::Value, .a = successor };
}

/// The labels of every successor of the instruction from @p first on, one operand each, in order.
/// @return The operand.
[[nodiscard]] consteval StepOperand edgeList(uint8_t first = 0) noexcept
{
    return { .slot = Slot::EdgeList, .role = Role::Value, .a = first };
}

/// @p rule's list of the instruction from element @p first on, one operand each, in order (#541's E15).
/// @return The operand.
[[nodiscard]] consteval StepOperand spread(SpreadRule rule, uint8_t first = 0) noexcept
{
    return { .slot = Slot::Spread, .role = Role::Value, .a = first, .b = std::to_underlying(rule) };
}

/// How many elements @p rule's list of the instruction has from element @p first on, as an immediate.
/// @return The operand.
[[nodiscard]] consteval StepOperand spreadCount(SpreadRule rule, uint8_t first = 0) noexcept
{
    return { .slot = Slot::SpreadCount, .role = Role::Value, .a = first, .b = std::to_underlying(rule) };
}

/// The rule of a spread @p operand (Slot::Spread, SpreadCount; Slot::EdgeList's is SpreadRule::Edges).
[[nodiscard]] constexpr SpreadRule spreadRuleOf(StepOperand const& operand) noexcept
{
    return operand.slot == Slot::EdgeList ? SpreadRule::Edges : static_cast<SpreadRule>(operand.b);
}

/// @return Whether @p operand spreads into as many operands as its list has elements (Slot::EdgeList,
///         Spread).
[[nodiscard]] constexpr bool isSpread(StepOperand const& operand) noexcept
{
    return operand.slot == Slot::EdgeList || operand.slot == Slot::Spread;
}

/// @return Whether @p step, a constant of a compiled row, passes its operands to the Writer as they are: an
///         instruction or a pseudo-instruction without a spread.
[[nodiscard]] consteval bool emitsItsOperands(Step const& step) noexcept
{
    return (step.kind == StepKind::Instruction || step.kind == StepKind::Pseudo)
           && std::ranges::none_of(std::span(step.operands).first(step.count), isSpread);
}

/// Visits @p operands in order, each spread (isSpread()) as its elements from its first on, in order: what
/// an interpreter passes its Writer, operand for operand.
/// @param operands A step's operands.
/// @param sizeOf From a SpreadRule to how many elements the instruction's list of it has.
/// @param visit Called with each operand and, for a spread's element, its index in the list (std::nullopt for
///        an operand that is no spread).
template <typename SizeOf, typename Visit>
constexpr void forEachExpandedOperand(std::span<StepOperand const> operands, SizeOf sizeOf, Visit visit)
{
    for (auto const& operand: operands)
    {
        if (!isSpread(operand))
        {
            visit(operand, std::optional<std::size_t> {});
            continue;
        }
        auto const size = static_cast<std::size_t>(sizeOf(spreadRuleOf(operand)));
        for (auto const element: std::views::iota(std::min(std::size_t { operand.a }, size), size))
            visit(operand, std::optional<std::size_t> { element });
    }
}

/// @return Whether @p steps name the instruction's edges (an edge, a list of them, their count, or a
///         SetEdges step of edges): the selector makes the edges of those only (StepInputs::edges, #541's
///         E14). A SetEdges step of none (a trap's block) names none: the block has no successor to make.
[[nodiscard]] consteval bool namesEdges(std::span<Step const> steps) noexcept
{
    // Loops, not std::ranges::any_of(): the targets' step-row tables ask this of every row in one constant
    // evaluation, where each call through a standard algorithm costs steps (libstdc++'s more than libc++'s).
    for (auto const& step: steps)
    {
        if (step.kind == StepKind::SetEdges && step.count != 0)
            return true;
        for (auto const& operand: std::span(step.operands).first(step.count))
            if (operand.slot == Slot::Edge
                || ((isSpread(operand) || operand.slot == Slot::SpreadCount)
                    && spreadRuleOf(operand) == SpreadRule::Edges))
                return true;
    }
    return false;
}

/// The step that sets the block's successors to the edges @p operands name (Slot::Edge, EdgeList), none for
/// none (#541's E14).
/// @return The step.
[[nodiscard]] consteval Step setEdges(std::initializer_list<StepOperand> operands = {}) noexcept
{
    return makeStep(StepKind::SetEdges, 0, operands);
}

/// The step that writes @p value, an immediate, into operand @p position of the function's Entry
/// pseudo-instruction (#541's E17).
/// @param position The Entry pseudo-instruction's operand.
/// @param value An Immediate (or InstructionImmediate) operand.
/// @param when The facts that must all hold.
/// @param unless The facts none of which may hold.
/// @return The step.
[[nodiscard]] consteval Step entryOperand(uint8_t position,
                                          StepOperand value,
                                          Facts when = {},
                                          Facts unless = {}) noexcept
{
    return makeStep(StepKind::EntryOperand, position, { value }, when, unless);
}

/// The index of the iteration of the ForEach whose body the step is in, as an immediate operand.
/// @return The operand.
[[nodiscard]] consteval StepOperand iterationIndex() noexcept
{
    return { .slot = Slot::Iteration, .role = Role::Value };
}

namespace detail
{
    /// The registers defined before a row's first step: the instruction's operands.
    inline constexpr auto OperandSlots =
        SlotSet { Slot::Operand0, Slot::Operand1, Slot::Operand2, Slot::Operand3 };

    /// @return The registers @p operand reads: its own for a reading role, a Memory operand's base and index.
    [[nodiscard]] constexpr SlotSet readsOf(StepOperand const& operand) noexcept
    {
        if (operand.slot == Slot::Memory)
        {
            auto reads = SlotSet {};
            for (auto const part: { operand.a, operand.b })
                if (part < SlotCount && isRegisterSlot(static_cast<Slot>(part)))
                    reads = reads.with(static_cast<Slot>(part));
            return reads;
        }
        if (!isRegisterSlot(operand.slot))
            return {};
        auto const reads =
            operand.role == Role::Use || operand.role == Role::UseDef || operand.role == Role::Value;
        return reads ? SlotSet { operand.slot } : SlotSet {};
    }

    /// @return The registers @p operand defines anew: its own for Def and Early. A UseDef rewrites a register
    ///         already defined, so it defines nothing new.
    [[nodiscard]] constexpr SlotSet definitionsOf(StepOperand const& operand) noexcept
    {
        auto const defines = operand.role == Role::Def || operand.role == Role::Early;
        return defines && isRegisterSlot(operand.slot) ? SlotSet { operand.slot } : SlotSet {};
    }

    /// What isWellFormed() reads of one step under each combination of facts, found once a step, not once a
    /// combination: the step and its bit, the registers its operands read and define anew (readsOf(),
    /// definitionsOf()), and its facts as bits of the combination (bit k for the row's k-th named fact).
    struct StepShape
    {
        Step const* step = nullptr; ///< The step.
        uint64_t bit = 0;           ///< Its bit among the row's steps (bit k for step k).
        SlotSet reads;              ///< The registers its operands read.
        SlotSet definitions;        ///< The registers its operands define anew.
        uint32_t when = 0;          ///< The combination's bits that must all be set for it to apply.
        uint32_t unless = 0;        ///< The combination's bits none of which may be set for it to apply.
    };

    /// @return The shape of @p step, the row's step @p index, of a row whose named facts are @p namedFacts,
    ///         one fact each, in order.
    [[nodiscard]] constexpr StepShape shapeOf(Step const& step,
                                              std::size_t index,
                                              std::span<Facts const> namedFacts) noexcept
    {
        auto shape = StepShape {};
        shape.step = &step;
        shape.bit = uint64_t { 1 } << index;
        for (auto const& operand: std::span(step.operands).first(step.count))
        {
            shape.reads = shape.reads.unitedWith(readsOf(operand));
            shape.definitions = shape.definitions.unitedWith(definitionsOf(operand));
        }
        for (auto const position: std::views::iota(std::size_t { 0 }, namedFacts.size()))
        {
            if (step.when.containsAll(namedFacts[position]))
                shape.when |= 1U << position;
            if (step.unless.containsAll(namedFacts[position]))
                shape.unless |= 1U << position;
        }
        return shape;
    }

    /// @return The fault of a row's steps, their shapeOf() in order @p shapes, of a row whose result is
    ///         @p result, under the combination @p mask of its named facts, Ok if none; records in @p applied
    ///         (bit k for step k) the steps that apply.
    [[nodiscard]] constexpr WellFormedness faultUnder(std::span<StepShape const> shapes,
                                                      RowResult result,
                                                      uint32_t mask,
                                                      uint64_t& applied,
                                                      std::optional<uint16_t> reserveProvider) noexcept
    {
        auto defined = OperandSlots;
        // The registers a Reserve created that no step has defined yet: each is defined in the same body.
        auto reserved = SlotSet {};
        // The registers defined when the ForEach the steps are in, if any, began its body: each iteration
        // begins with them, and its own are undefined at its end.
        auto beforeBody = SlotSet {};
        for (auto const& shape: shapes)
        {
            if ((mask & shape.when) != shape.when || (mask & shape.unless) != 0)
                continue;
            auto const& step = *shape.step;
            applied |= shape.bit;
            if (step.kind == StepKind::ForEach)
            {
                // The carry is read at the first iteration and is the next register's at the end of each:
                // defined before the loop; the next register is the body's own, undefined before it.
                if (step.count == 3)
                {
                    if (!defined.contains(step.operands[1].slot))
                        return WellFormedness::ReadBeforeDefined;
                    if (defined.contains(step.operands[2].slot))
                        return WellFormedness::DefinedTwice;
                }
                beforeBody = defined;
                continue;
            }
            if (step.kind == StepKind::EndForEach)
            {
                // Every iteration begins as the first did, under the facts of its own, which the caller
                // enumerates: one walk of the body under each combination checks every iteration.
                if (!reserved.empty())
                    return WellFormedness::ReserveUnconsumed;
                defined = beforeBody;
                continue;
            }
            if (step.kind == StepKind::Derive && reserveProvider == step.derive && step.count == 1
                && step.operands[0].slot == Slot::Immediate)
            {
                // The slot it reserves: a register slot, which a later step defines.
                auto const value = step.operands[0].value;
                if (value < 0 || std::cmp_greater_equal(value, SlotCount)
                    || !isRegisterSlot(static_cast<Slot>(value)))
                    return WellFormedness::MalformedOperand;
                reserved = reserved.with(static_cast<Slot>(value));
                continue;
            }
            if (!shape.reads.minus(defined).empty())
                return WellFormedness::ReadBeforeDefined;
            if (shape.definitions.intersects(defined))
                return WellFormedness::DefinedTwice;
            defined = defined.unitedWith(shape.definitions);
            reserved = reserved.minus(shape.definitions);
        }
        if (!reserved.empty())
            return WellFormedness::ReserveUnconsumed;
        auto const isDefined = defined.contains(Slot::Result);
        if (result == RowResult::None)
            return isDefined ? WellFormedness::ResultDefined : WellFormedness::Ok;
        return isDefined ? WellFormedness::Ok : WellFormedness::ResultUndefined;
    }
} // namespace detail

namespace detail
{
    /// @return Whether @p operand reads an iteration's value: its index, or an immediate strided by it.
    [[nodiscard]] constexpr bool readsIteration(StepOperand const& operand) noexcept
    {
        return operand.slot == Slot::Iteration || operand.slot == Slot::IterationImmediate
               || operand.slot == Slot::IterationOperand || operand.slot == Slot::IterationLocation;
    }

    /// @return Whether @p slot may carry a ForEach's value: a register a step defines, not an operand's.
    [[nodiscard]] constexpr bool isCarrySlot(Slot slot) noexcept
    {
        return std::to_underlying(slot) < SlotCount && isRegisterSlot(slot)
               && slotKindOf(slot) != SlotKind::Operand;
    }

    /// @return Whether @p step is a ForEach of a bound and carry it may have (forEach()).
    [[nodiscard]] constexpr bool isWellFormedForEach(Step const& step) noexcept
    {
        auto const& bound = step.operands[0];
        // A ForEach over a spread is as long as the instruction's list: no bound but the list's (#541's E15).
        auto const isBounded =
            bound.slot == Slot::Immediate && bound.value >= 1 && bound.value <= MaxForEachIterations;
        auto const isOverSpread = bound.slot == Slot::Spread && bound.role == Role::Value
                                  && bound.b <= std::to_underlying(LastSpreadRule);
        if (step.count == 0 || !(isBounded || isOverSpread))
            return false;
        if (step.count == 1)
            return true;
        auto const& carry = step.operands[1];
        auto const& next = step.operands[2];
        return step.count == 3 && carry.role == Role::UseDef && next.role == Role::Value
               && isCarrySlot(carry.slot) && isCarrySlot(next.slot) && carry.slot != next.slot;
    }

    /// @return The fault of @p steps' ForEach loops, Ok if none: each ForEach closed by an EndForEach before
    ///         the next one opens, neither under facts, each of a bound and carry it may have; and no step
    ///         outside a body reading what only an iteration has (an iteration fact, its index, a stride).
    [[nodiscard]] constexpr WellFormedness forEachFaultOf(std::span<Step const> steps) noexcept
    {
        auto inBody = false;
        for (auto const& step: steps)
        {
            auto const isLoop = step.kind == StepKind::ForEach || step.kind == StepKind::EndForEach;
            if (isLoop && (!step.when.empty() || !step.unless.empty()))
                return WellFormedness::MalformedForEach;
            if (step.kind == StepKind::ForEach)
            {
                if (inBody || !isWellFormedForEach(step))
                    return WellFormedness::MalformedForEach;
                inBody = true;
                continue;
            }
            if (step.kind == StepKind::EndForEach)
            {
                if (!inBody || step.count != 0)
                    return WellFormedness::MalformedForEach;
                inBody = false;
                continue;
            }
            if (inBody)
                continue;
            if (step.when.intersects(IterationFacts) || step.unless.intersects(IterationFacts)
                || std::ranges::any_of(std::span(step.operands).first(step.count), readsIteration))
                return WellFormedness::IterationOutsideForEach;
        }
        return inBody ? WellFormedness::MalformedForEach : WellFormedness::Ok;
    }

    /// @return Whether @p operand names an edge, a spread or a spread's count (#541's E14, E15).
    [[nodiscard]] constexpr bool isListOperand(StepOperand const& operand) noexcept
    {
        return operand.slot == Slot::Edge || operand.slot == Slot::EdgeList || operand.slot == Slot::Spread
               || operand.slot == Slot::SpreadCount;
    }

    /// @return The fault of @p step's operands and form, Ok if none: an edge, spread or count in role Value
    ///         of a known rule; a SetEdges step of edges alone; an EntryOperand step of one immediate; a
    ///         StubCall step that defines its last operand at most (#541's E14 to E17).
    [[nodiscard]] constexpr WellFormedness operandFaultOf(Step const& step) noexcept
    {
        auto const operands =
            std::span(step.operands).first(std::min(std::size_t { step.count }, MaxStepOperands));
        for (auto const& operand: operands)
            if (isListOperand(operand)
                && (operand.role != Role::Value
                    || (operand.slot != Slot::Edge && operand.slot != Slot::EdgeList
                        && operand.b > std::to_underlying(LastSpreadRule))))
                return WellFormedness::MalformedOperand;
        switch (step.kind)
        {
            case StepKind::SetEdges:
                if (!std::ranges::all_of(operands, [](StepOperand const& operand) {
                        return operand.slot == Slot::Edge || operand.slot == Slot::EdgeList;
                    }))
                    return WellFormedness::MalformedOperand;
                return WellFormedness::Ok;
            case StepKind::EntryOperand:
                if (operands.size() != 1 || operands[0].role != Role::Value
                    || (operands[0].slot != Slot::Immediate
                        && operands[0].slot != Slot::InstructionImmediate))
                    return WellFormedness::MalformedOperand;
                return WellFormedness::Ok;
            case StepKind::StubCall: {
                // Only the last operand may define a register: the stub's value, the step's one result.
                for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()))
                {
                    auto const defines =
                        !definitionsOf(operands[position]).empty() || operands[position].role == Role::UseDef;
                    if (defines && (position + 1 != operands.size() || operands[position].role != Role::Def))
                        return WellFormedness::MalformedStubCall;
                }
                return WellFormedness::Ok;
            }
            default: return WellFormedness::Ok;
        }
    }
} // namespace detail

/// Checks a row's steps under every combination of the facts they name that can hold (isPossible()): each
/// register defined before it is read and at most once (the instruction's operands are defined on entry and
/// never again), each step applying under some combination, and the result defined at the end under each
/// (never, of a row of no result). A ForEach's body is checked under every combination of the iteration's
/// facts and the instruction's: each iteration begins with the registers defined before the loop, defines
/// its own (which no step after the loop reads), and defines none of those again but in place (UseDef) or
/// through its carry. A register a Reserve step creates (a Derive of @p reserveProvider, its immediate
/// operand the slot) is defined by a later step under each combination, in the same ForEach body if it is in
/// one.
/// @param steps The row's steps, in order.
/// @param result Whether the row's instruction has a result.
/// @param reserveProvider The target's Derive provider that reserves a register, if it has one.
/// @param implications The facts that imply others (isPossible()): FactImplications, but in a test of the
///        check itself.
/// @return Ok, or the first fault found.
[[nodiscard]] constexpr WellFormedness isWellFormed(
    std::span<Step const> steps,
    RowResult result = RowResult::Defined,
    std::optional<uint16_t> reserveProvider = std::nullopt,
    std::span<FactImplication const> implications = FactImplications) noexcept
{
    auto named = Facts {};
    for (auto const& step: steps)
    {
        if (step.count > MaxStepOperands)
            return WellFormedness::TooManyOperands;
        if (auto const fault = detail::operandFaultOf(step); fault != WellFormedness::Ok)
            return fault;
        named = named.unitedWith(step.when).unitedWith(step.unless);
    }
    if (steps.size() <= MaxSteps)
        if (auto const fault = detail::forEachFaultOf(steps); fault != WellFormedness::Ok)
            return fault;
    // Each named fact by itself, found word by word, lowest bit first: as many iterations as facts are named.
    auto namedFacts = std::array<Facts, MaxStepFacts> {};
    auto factCount = 0U;
    auto const words = named.bits();
    for (auto const word: std::views::iota(std::size_t { 0 }, words.size()))
    {
        auto rest = words[word];
        for ([[maybe_unused]] auto const ordinal: std::views::iota(0, std::popcount(rest)))
        {
            if (factCount == MaxStepFacts)
                return WellFormedness::TooManyFacts;
            auto const bit = static_cast<unsigned>(std::countr_zero(rest));
            rest &= rest - 1U;
            namedFacts[factCount] = Facts { static_cast<Fact>((word * 64U) + bit) };
            ++factCount;
        }
    }

    if (steps.size() > MaxSteps)
        return WellFormedness::TooManySteps;
    auto const facts = std::span(namedFacts).first(factCount);
    auto shapes = std::array<detail::StepShape, MaxSteps> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, steps.size()))
        shapes[index] = detail::shapeOf(steps[index], index, facts);
    // One bit per step: whether it applied under some combination.
    auto applied = uint64_t { 0 };
    for (auto const mask: std::views::iota(0U, 1U << factCount))
    {
        auto combination = Facts {};
        for (auto const position: std::views::iota(0U, factCount))
            if ((mask & (1U << position)) != 0)
                combination = combination.unitedWith(namedFacts[position]);
        if (!isPossible(combination, named, implications))
            continue;
        if (auto const fault = detail::faultUnder(
                std::span(shapes).first(steps.size()), result, mask, applied, reserveProvider);
            fault != WellFormedness::Ok)
            return fault;
    }
    // Every step applied: the low steps.size() bits all set.
    auto const every = steps.size() == MaxSteps ? ~uint64_t { 0 } : (uint64_t { 1 } << steps.size()) - 1U;
    if (applied != every)
        return WellFormedness::NeverApplies;
    return WellFormedness::Ok;
}

} // namespace isoline::compiler::machine
