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
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::machine
{

/// What a target knows of a selected instruction before its row's first step runs: each fact is computed once
/// per instruction, and a step applies only when its facts hold. CPU features are not facts: they are the
/// row's requirement, decided when the row is chosen.
enum class Fact : uint8_t
{
    OffsetIsZero,           ///< The instruction's static offset is 0.
    OffsetFitsDisplacement, ///< The offset fits the target's address displacement.
    ImmediateEncodes,       ///< The instruction's immediate encodes in the form's immediate field.
    SpectreGuard,           ///< The function compiles with SpectreGuard::Enabled: a guard clamps its result.
    SpeculationBarrier,     ///< A barrier follows the clamp (arm64's csdb).
    IndexClamp,             ///< The memory's index is clamped by its layout (memoryClampOf()).
    HighHalfZero,           ///< The index register's high half is known to be zero.
    AddressFolded,          ///< The guarded address folds into its access: the guard emits nothing.
    SharedLimit,            ///< The memory's bound is read from its shared limit.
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
};

/// The last Fact: a Facts holds one bit per Fact.
inline constexpr auto LastFact = Fact::IndexWidened;

/// The most Facts a Facts holds: one bit of its 64 each (#528's E1, widened from 32 for stages 3 to 7).
inline constexpr auto FactCapacity = 64U;

static_assert(std::to_underlying(LastFact) < FactCapacity, "Facts holds a bit per Fact in 64 bits");

/// A set of Facts: one bit per Fact.
class Facts
{
  public:
    constexpr Facts() noexcept = default;

    /// The set of exactly @p facts.
    /// @param facts The facts it holds.
    template <std::same_as<Fact>... Members>
    constexpr explicit Facts(Members... facts) noexcept: _bits { (uint64_t { 0 } | ... | bitOf(facts)) }
    {
    }

    /// @return This set and @p fact.
    [[nodiscard]] constexpr Facts with(Fact fact) const noexcept { return fromBits(_bits | bitOf(fact)); }

    /// @return Whether the set holds @p fact.
    [[nodiscard]] constexpr bool contains(Fact fact) const noexcept { return (_bits & bitOf(fact)) != 0; }

    /// @return Whether the set holds every fact of @p facts.
    [[nodiscard]] constexpr bool containsAll(Facts facts) const noexcept
    {
        return (_bits & facts._bits) == facts._bits;
    }

    /// @return Whether the set holds some fact of @p facts.
    [[nodiscard]] constexpr bool intersects(Facts facts) const noexcept { return (_bits & facts._bits) != 0; }

    /// @return Whether the set holds no fact.
    [[nodiscard]] constexpr bool empty() const noexcept { return _bits == 0; }

    /// @return This set and every fact of @p facts.
    [[nodiscard]] constexpr Facts unitedWith(Facts facts) const noexcept
    {
        return fromBits(_bits | facts._bits);
    }

    /// @return The set's bits, bit k for the Fact of value k.
    [[nodiscard]] constexpr uint64_t bits() const noexcept { return _bits; }

    /// @return The set whose bits are @p bits.
    [[nodiscard]] static constexpr Facts fromBits(uint64_t bits) noexcept
    {
        auto facts = Facts {};
        facts._bits = bits;
        return facts;
    }

    [[nodiscard]] constexpr bool operator==(Facts const&) const noexcept = default;

  private:
    [[nodiscard]] static constexpr uint64_t bitOf(Fact fact) noexcept
    {
        return uint64_t { 1 } << std::to_underlying(fact);
    }

    uint64_t _bits = 0;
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
});

/// @return Whether some instruction of which a row tests @p named can have exactly @p facts of them: none
///         holds without what it implies, where the row tests that too (FactImplications). A fact the row
///         does not test is not in @p facts whether or not it holds.
[[nodiscard]] constexpr bool isPossible(Facts facts, Facts named) noexcept
{
    return std::ranges::none_of(FactImplications, [facts, named](FactImplication const& implication) {
        return facts.contains(implication.fact) && named.contains(implication.implied)
               && !facts.contains(implication.implied);
    });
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
    Bind,        ///< Binds the result to its operands (a guarded address of slots) and emits nothing.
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
    Folded0, ///< The first operand of the instruction the row folds, a register defined on entry.
    Folded1, ///< Its second operand.
    None,    ///< No value: an unused operand, or a Memory operand without an index.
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

static_assert(std::to_underlying(Slot::None) < 64, "a set of slots is one bit per Slot of a 64-bit word");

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
    int32_t value =
        0; ///< Immediate: the constant; Condition: the code; Memory: scale and displacement source.
};

/// The most operands a step takes.
inline constexpr auto MaxStepOperands = std::size_t { 5 };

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
[[nodiscard]] constexpr Step rowForm(std::initializer_list<StepOperand> operands,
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
[[nodiscard]] constexpr Step rowAlternate(std::initializer_list<StepOperand> operands,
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
};

/// Whether a row's instruction has a result, which its steps must then define.
enum class RowResult : uint8_t
{
    Defined, ///< It has one: the steps define Slot::Result under every combination of their facts.
    None,    ///< It has none (a check that only traps): no step defines Slot::Result.
};

/// The most steps one row may have: isWellFormed() keeps a flag per step.
inline constexpr auto MaxSteps = std::size_t { 64 };

/// The most facts one row's steps may name: isWellFormed() checks 2^k combinations, which bounds its work.
inline constexpr auto MaxStepFacts = 8U;

namespace detail
{
    /// @return The bit of @p slot in a set of slots.
    [[nodiscard]] constexpr uint64_t slotBit(Slot slot) noexcept
    {
        return uint64_t { 1 } << std::to_underlying(slot);
    }

    /// The registers defined before a row's first step: the instruction's operands.
    inline constexpr auto OperandSlots =
        slotBit(Slot::Operand0) | slotBit(Slot::Operand1) | slotBit(Slot::Operand2) | slotBit(Slot::Operand3);

    /// @return The registers @p operand reads: its own for a reading role, a Memory operand's base and index.
    [[nodiscard]] constexpr uint64_t readsOf(StepOperand const& operand) noexcept
    {
        if (operand.slot == Slot::Memory)
        {
            auto reads = uint64_t { 0 };
            for (auto const part: { operand.a, operand.b })
                if (part < SlotCount && isRegisterSlot(static_cast<Slot>(part)))
                    reads |= slotBit(static_cast<Slot>(part));
            return reads;
        }
        if (!isRegisterSlot(operand.slot))
            return 0;
        auto const reads =
            operand.role == Role::Use || operand.role == Role::UseDef || operand.role == Role::Value;
        return reads ? slotBit(operand.slot) : 0;
    }

    /// @return The registers @p operand defines anew: its own for Def and Early. A UseDef rewrites a register
    ///         already defined, so it defines nothing new.
    [[nodiscard]] constexpr uint64_t definitionsOf(StepOperand const& operand) noexcept
    {
        auto const defines = operand.role == Role::Def || operand.role == Role::Early;
        return defines && isRegisterSlot(operand.slot) ? slotBit(operand.slot) : 0;
    }

    /// @return The fault of @p steps, of a row whose result is @p result, under the facts @p facts, Ok if
    ///         none; records in @p applied the steps that apply.
    [[nodiscard]] constexpr WellFormedness faultUnder(std::span<Step const> steps,
                                                      RowResult result,
                                                      Facts facts,
                                                      std::span<bool> applied) noexcept
    {
        auto defined = OperandSlots;
        for (auto const index: std::views::iota(std::size_t { 0 }, steps.size()))
        {
            auto const& step = steps[index];
            if (!appliesUnder(step, facts))
                continue;
            applied[index] = true;
            auto const operands = std::span(step.operands).first(step.count);
            auto reads = uint64_t { 0 };
            auto definitions = uint64_t { 0 };
            for (auto const& operand: operands)
            {
                reads |= readsOf(operand);
                definitions |= definitionsOf(operand);
            }
            if ((reads & ~defined) != 0)
                return WellFormedness::ReadBeforeDefined;
            if ((definitions & defined) != 0)
                return WellFormedness::DefinedTwice;
            defined |= definitions;
        }
        auto const isDefined = (defined & slotBit(Slot::Result)) != 0;
        if (result == RowResult::None)
            return isDefined ? WellFormedness::ResultDefined : WellFormedness::Ok;
        return isDefined ? WellFormedness::Ok : WellFormedness::ResultUndefined;
    }
} // namespace detail

/// Checks a row's steps under every combination of the facts they name that can hold (isPossible()): each
/// register defined before it is read and at most once (the instruction's operands are defined on entry and
/// never again), each step applying under some combination, and the result defined at the end under each
/// (never, of a row of no result).
/// @param steps The row's steps, in order.
/// @param result Whether the row's instruction has a result.
/// @return Ok, or the first fault found.
[[nodiscard]] constexpr WellFormedness isWellFormed(std::span<Step const> steps,
                                                    RowResult result = RowResult::Defined) noexcept
{
    auto named = Facts {};
    for (auto const& step: steps)
    {
        if (step.count > MaxStepOperands)
            return WellFormedness::TooManyOperands;
        named = named.unitedWith(step.when).unitedWith(step.unless);
    }
    auto factBits = std::array<uint64_t, MaxStepFacts> {};
    auto factCount = 0U;
    for (auto const bit: std::views::iota(0U, FactCapacity))
    {
        if ((named.bits() & (uint64_t { 1 } << bit)) == 0)
            continue;
        if (factCount == MaxStepFacts)
            return WellFormedness::TooManyFacts;
        factBits[factCount] = uint64_t { 1 } << bit;
        ++factCount;
    }

    if (steps.size() > MaxSteps)
        return WellFormedness::TooManySteps;
    // One flag per step: whether it applied under some combination.
    auto applied = std::array<bool, MaxSteps> {};
    for (auto const mask: std::views::iota(0U, 1U << factCount))
    {
        auto facts = uint64_t { 0 };
        for (auto const position: std::views::iota(0U, factCount))
            if ((mask & (1U << position)) != 0)
                facts |= factBits[position];
        if (!isPossible(Facts::fromBits(facts), named))
            continue;
        if (auto const fault = detail::faultUnder(steps, result, Facts::fromBits(facts), applied);
            fault != WellFormedness::Ok)
            return fault;
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, steps.size()))
        if (!applied[index])
            return WellFormedness::NeverApplies;
    return WellFormedness::Ok;
}

} // namespace isoline::compiler::machine
