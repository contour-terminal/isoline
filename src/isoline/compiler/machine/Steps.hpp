// SPDX-License-Identifier: Apache-2.0
#pragma once

// One step form for every lowering (#528): a row of a target's selection table says what it emits as a list
// of steps, each a target instruction, pseudo, trap, constant, copy, derived operand or binding over named
// slots, and each applying only under the facts of the selected instruction it names. A target's interpreter
// maps the steps onto its Writer; isWellFormed() checks a row at build time, under every combination of the
// facts the row names: every slot is defined before it is read and at most once, every step applies under
// some combination, and the result is defined under each. What a step's form means is the target's (its
// Meanings.def); this header holds only what every target shares. See docs/design/528-lowering-as-data.md.

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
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
    DivisionByShift,         ///< A division by a constant is a shift: the divisor is a power of two.
    DivisionAddsBack,        ///< A division by a constant multiplies, then adds the dividend back.
    ShiftIsZero,             ///< A division by a constant's final shift is 0: the divisor is 1.
    MultiplierFitsImmediate, ///< A division by a constant's multiplier fits a signed 32-bit immediate.
    FloatType,               ///< The instruction's type is a scalar float's (f32, f64).
    VectorType,              ///< The instruction's type is v128.
    VexEncoding,             ///< The function's vector forms are VEX's, not the legacy SSE ones.
    Index64,                 ///< The guard's index is an i64: its memory's address type is I64.
    /// The guard's trap code names its index as the trap's subject (UndefinedElement, UninitializedElement).
    TrapNamesSubject,
    ReferenceNonNull, ///< The guarded reference is proved not null (intermediate::Nullness::NonNull).
    WideElement,   ///< The array's element is 16 bytes wide, which no scale addresses: the index is shifted.
    AccessIsByte,  ///< The access is one byte wide: always aligned.
    OffsetAligned, ///< The static offset is a multiple of the access's span: the index alone decides
                   ///< alignment.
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
    DivisorIsOne = ShiftIsZero,          ///< arm64's synonym, until the reconciliation (#536).
    ResultIsFloat = FloatType,           ///< arm64's synonym, until the reconciliation (#536).
    ResultIsVector = VectorType,         ///< arm64's synonym, until the reconciliation (#536).
    SpanIsOne = AccessIsByte,            ///< arm64's synonym, until the reconciliation (#536).
    OffsetAlignedToSpan = OffsetAligned, ///< arm64's synonym, until the reconciliation (#536).
    IndexIsWide = Index64,               ///< arm64's synonym, until the reconciliation (#536).
    TrapHasSubject = TrapNamesSubject,   ///< arm64's synonym, until the reconciliation (#536).
};

/// A set of Facts: one bit per Fact.
class Facts
{
  public:
    constexpr Facts() noexcept = default;

    /// The set of exactly @p facts.
    /// @param facts The facts it holds.
    template <std::same_as<Fact>... Members>
    constexpr explicit Facts(Members... facts) noexcept: _bits { (0U | ... | bitOf(facts)) }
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
    [[nodiscard]] constexpr uint32_t bits() const noexcept { return _bits; }

    /// @return The set whose bits are @p bits.
    [[nodiscard]] static constexpr Facts fromBits(uint32_t bits) noexcept
    {
        auto facts = Facts {};
        facts._bits = bits;
        return facts;
    }

    [[nodiscard]] constexpr bool operator==(Facts const&) const noexcept = default;

  private:
    [[nodiscard]] static constexpr uint32_t bitOf(Fact fact) noexcept
    {
        return uint32_t { 1 } << std::to_underlying(fact);
    }

    uint32_t _bits = 0;
};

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

/// @return Whether @p slot names a register, whose definition isWellFormed() tracks.
[[nodiscard]] constexpr bool isRegisterSlot(Slot slot) noexcept
{
    auto const at = std::to_underlying(slot);
    return at <= std::to_underlying(Slot::Vector7)
           || (at >= std::to_underlying(Slot::General8) && at <= std::to_underlying(Slot::Result1));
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

/// Checks a row's steps under every combination of the facts they name: each register defined before it is
/// read and at most once (the instruction's operands are defined on entry and never again), each step
/// applying under some combination, and the result defined at the end under each (never, of a row of no
/// result).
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
    auto factBits = std::array<uint32_t, MaxStepFacts> {};
    auto factCount = 0U;
    for (auto const bit: std::views::iota(0U, 32U))
    {
        if ((named.bits() & (uint32_t { 1 } << bit)) == 0)
            continue;
        if (factCount == MaxStepFacts)
            return WellFormedness::TooManyFacts;
        factBits[factCount] = uint32_t { 1 } << bit;
        ++factCount;
    }

    if (steps.size() > MaxSteps)
        return WellFormedness::TooManySteps;
    // One flag per step: whether it applied under some combination.
    auto applied = std::array<bool, MaxSteps> {};
    for (auto const mask: std::views::iota(0U, 1U << factCount))
    {
        auto facts = uint32_t { 0 };
        for (auto const position: std::views::iota(0U, factCount))
            if ((mask & (1U << position)) != 0)
                facts |= factBits[position];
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
