// SPDX-License-Identifier: Apache-2.0
#pragma once

// What each IR operation computes, and where it traps, as a meaning (machine/Meaning.hpp): the specification
// a lowering's steps are checked against (#528, #531). The rows are OperationMeanings.def's; an operation
// without a row has no meaning yet. A guard's meaning is built from its definition in Guards.hpp, term by
// term, and its test holds the two equal, so that the guard's semantics are stated once.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler::intermediate
{

/// Where the TrapCode an operation traps with where its trap condition holds comes from.
enum class TrapCodeSource : uint8_t
{
    Row,           ///< Its row's: OperationMeaning::trap.
    TrapImmediate, ///< Its instruction's `trap` immediate (ImmediateField::Trap): a guard's.
};

/// Where a guard's lowering selects under SpectreGuard::Enabled, so that an access run ahead of a
/// mispredicted trap branch reaches nothing the guest chose: its pointer, or the index it forms it from
/// (#536).
enum class ClampRule : uint8_t
{
    /// It selects nothing of its own: it is no guard, its pointer needs no select (needsNoSelect()), or
    /// another guard's select clamps what it forms (clampAddress's dominating check, loadTableRow's slot).
    None,
    /// It selects exactly where its trap condition (OperationMeaning::trapsWhen) holds, bit for bit: the
    /// clamp is the trap's condition, so a target's clamp is checked against the meaning's trap.
    OnTrapCondition,
    /// It selects under a condition of its own, which no trap of it shares: guardAddress's address 0, kept 0;
    /// checkFunctionReference's address at or past the store's dispatch capacity, which never traps.
    OwnCondition,
};

/// The meaning of one operation.
struct OperationMeaning
{
    Operation operation = Operation::Removed;    ///< The operation.
    std::span<machine::MeaningNode const> nodes; ///< Its meaning's nodes.
    std::optional<uint16_t> result;              ///< The node of its result; none if it has none.
    std::optional<uint16_t> trapsWhen; ///< The 1-bit node of its trap condition; none if it never traps.
    runtime::TrapCode trap = runtime::TrapCode::Unreachable; ///< What it traps with where trapsWhen holds.
    TrapCodeSource trapSource = TrapCodeSource::Row;         ///< Where that code comes from.
    /// The 1-bit node of a second trap condition, which counts where trapsWhen does not hold (div_s's
    /// overflow after its zero divisor); none if it has no second one.
    std::optional<uint16_t> secondTrapsWhen;
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What it traps with there.
    ClampRule clamp = ClampRule::None; ///< Where its lowering selects under SpectreGuard::Enabled.
    /// The node of what it gives where it clamps (its pointer 0, or the address of an index 0); none where it
    /// clamps nothing.
    std::optional<uint16_t> clampedResult;
    /// The 1-bit node of where it clamps, of a ClampRule::OwnCondition guard; none for any other, which
    /// clamps where trapsWhen holds or nowhere.
    std::optional<uint16_t> clampWhen;
};

/// The number of an operation's operands that its meaning's variables reserve: its operands are variables 0
/// to 3.
inline constexpr auto OperationOperandVariables = uint16_t { 4 };

/// The variable of an operation's meaning that holds its operand @p operand.
/// @param operand The operand's index, below OperationOperandVariables.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operationVariableOf(unsigned operand) noexcept
{
    return static_cast<uint16_t>(operand);
}

/// The variable of an operation's meaning that holds its immediate @p field: one per ImmediateField, after
/// the operands.
/// @param field The immediate.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operationVariableOf(ImmediateField field) noexcept
{
    return static_cast<uint16_t>(OperationOperandVariables + std::to_underlying(field));
}

/// The number of variables of an operation's meaning that its immediates reserve, one per ImmediateField.
inline constexpr auto OperationImmediateVariables =
    static_cast<uint16_t>(std::to_underlying(LastImmediateField) + 1);

/// The variable of an operation's meaning that holds the Type of its operand @p operand, its enumerator, 8
/// bits: what a meaning reads whose operand may be of more than one type (an index, I32 or I64), so that one
/// meaning states both. One per operand, after the immediates.
/// @param operand The operand's index, below OperationOperandVariables.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operationTypeVariableOf(unsigned operand) noexcept
{
    return static_cast<uint16_t>(OperationOperandVariables + OperationImmediateVariables + operand);
}

/// What an operation's meaning may read that is neither an operand nor an immediate: the addresses of the
/// records the runtime keeps, which its Load nodes read fields of (ContextLayout.hpp).
enum class OperationContext : uint8_t
{
    InstanceContext, ///< The instance's context (InstanceContextField).
    ExecutionState,  ///< The store's execution state (ExecutionStateField).
    /// No record: the memory's declared minimum in bytes (minimumBytesOf()), 0 where unknown, which a memory
    /// check's clamp form reads (memoryClampOf()).
    MemoryMinimum,
};

/// The variable of an operation's meaning that holds the address @p context names, 64 bits: after the
/// operands' types.
/// @param context The record.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operationVariableOf(OperationContext context) noexcept
{
    return static_cast<uint16_t>(operationTypeVariableOf(OperationOperandVariables)
                                 + std::to_underlying(context));
}

/// What a row of OperationMeanings.def builds: its result and, where it traps, its trap condition.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct OperationTerms
{
    std::optional<machine::MeaningTerm<N>> result;    ///< The result; none for an operation without one.
    std::optional<machine::MeaningTerm<N>> trapsWhen; ///< The 1-bit trap condition; none if it never traps.
    std::optional<machine::MeaningTerm<N>> secondTrapsWhen; ///< The 1-bit second trap condition, if any.
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What it traps with there.
    ClampRule clamp = ClampRule::None; ///< Where its lowering selects under SpectreGuard::Enabled.
    std::optional<machine::MeaningTerm<N>> clampedResult {}; ///< What it gives where it clamps, if it does.
    std::optional<machine::MeaningTerm<N>> clampWhen {}; ///< The 1-bit condition of an OwnCondition clamp.
};

/// The terms of a row that never traps.
/// @param result Its result.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> operationTerms(machine::MeaningTerm<N> result) noexcept
{
    return { .result = result,
             .trapsWhen = std::nullopt,
             .secondTrapsWhen = std::nullopt,
             .secondTrap = runtime::TrapCode::Unreachable,
             .clamp = ClampRule::None };
}

/// The terms of a row that traps.
/// @param result Its result, where it does not trap.
/// @param trapsWhen The 1-bit condition under which it traps.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> trappingTerms(machine::MeaningTerm<N> result,
                                                        machine::MeaningTerm<N> trapsWhen) noexcept
{
    return { .result = result,
             .trapsWhen = trapsWhen,
             .secondTrapsWhen = std::nullopt,
             .secondTrap = runtime::TrapCode::Unreachable,
             .clamp = ClampRule::None };
}

/// The terms of a row that has no result and traps.
/// @param trapsWhen The 1-bit condition under which it traps.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> resultlessTerms(machine::MeaningTerm<N> trapsWhen) noexcept
{
    return { .result = std::nullopt,
             .trapsWhen = trapsWhen,
             .secondTrapsWhen = std::nullopt,
             .secondTrap = runtime::TrapCode::Unreachable,
             .clamp = ClampRule::None };
}

/// The terms of a row that traps two ways: with the row's Trap where @p trapsWhen holds, else with
/// @p secondTrap where @p secondTrapsWhen does.
/// @param result Its result, where it does not trap.
/// @param trapsWhen The 1-bit condition of its first trap.
/// @param secondTrapsWhen The 1-bit condition of its second.
/// @param secondTrap What the second traps with.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> doublyTrappingTerms(machine::MeaningTerm<N> result,
                                                              machine::MeaningTerm<N> trapsWhen,
                                                              machine::MeaningTerm<N> secondTrapsWhen,
                                                              runtime::TrapCode secondTrap) noexcept
{
    return { .result = result,
             .trapsWhen = trapsWhen,
             .secondTrapsWhen = secondTrapsWhen,
             .secondTrap = secondTrap,
             .clamp = ClampRule::None };
}

/// The terms @p terms of a guard whose lowering selects exactly where its trap condition holds, giving
/// @p clampedResult there: the guard's clamp is part of its meaning, bit for bit (#536).
/// @param terms A guard's terms, which trap.
/// @param clampedResult What it gives where it clamps, at its result's width.
/// @return The same terms, clamped on their trap condition (ClampRule::OnTrapCondition).
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> clampedOnTrap(OperationTerms<N> terms,
                                                        machine::MeaningTerm<N> clampedResult)
{
    Require(terms.trapsWhen.has_value() && terms.result.has_value()
            && terms.result->width == clampedResult.width);
    terms.clamp = ClampRule::OnTrapCondition;
    terms.clampedResult = clampedResult;
    return terms;
}

/// The terms @p terms of a guard whose lowering selects where @p clampWhen holds, a condition of its own
/// (ClampRule::OwnCondition), giving @p clampedResult there.
/// @param terms A guard's terms.
/// @param clampWhen The 1-bit condition of its clamp.
/// @param clampedResult What it gives there, at its result's width.
/// @return The same terms, so clamped.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> clampedOnItsOwnCondition(OperationTerms<N> terms,
                                                                   machine::MeaningTerm<N> clampWhen,
                                                                   machine::MeaningTerm<N> clampedResult)
{
    Require(clampWhen.width == 1 && terms.result.has_value() && terms.result->width == clampedResult.width);
    terms.clamp = ClampRule::OwnCondition;
    terms.clampWhen = clampWhen;
    terms.clampedResult = clampedResult;
    return terms;
}

/// A row's meaning, built at build time.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct BuiltOperationMeaning
{
    machine::Meaning<N> meaning;       ///< Its nodes, its root its result's (else its trap condition's).
    std::optional<uint16_t> result;    ///< The node of its result, if any.
    std::optional<uint16_t> trapsWhen; ///< The node of its trap condition, if any.
    std::optional<uint16_t> secondTrapsWhen;                       ///< The node of its second, if any.
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What the second traps with.
    ClampRule clamp = ClampRule::None;                             ///< Where its lowering selects.
    std::optional<uint16_t> clampedResult;                         ///< What it gives where it clamps.
    std::optional<uint16_t> clampWhen; ///< Where it clamps, of an OwnCondition clamp.
};

/// Builds a row's meaning with @p build.
/// @tparam N The builder's capacity.
/// @param build From a MeaningBuilder<N>& to the row's OperationTerms.
/// @return Its meaning.
template <std::size_t N, typename Build>
[[nodiscard]] constexpr BuiltOperationMeaning<N> buildOperationMeaning(Build build)
{
    auto builder = machine::MeaningBuilder<N> {};
    auto const terms = build(builder);
    if (terms.trapsWhen.has_value())
        Require(terms.trapsWhen->width == 1);
    if (terms.secondTrapsWhen.has_value())
        Require(terms.trapsWhen.has_value() && terms.secondTrapsWhen->width == 1);
    Require(terms.result.has_value() || terms.trapsWhen.has_value());
    auto const indexOf = [](auto const& term) {
        return term.index;
    };
    return { .meaning = builder.finish(terms.result.has_value() ? *terms.result : *terms.trapsWhen),
             .result = terms.result.transform(indexOf),
             .trapsWhen = terms.trapsWhen.transform(indexOf),
             .secondTrapsWhen = terms.secondTrapsWhen.transform(indexOf),
             .secondTrap = terms.secondTrap,
             .clamp = terms.clamp,
             .clampedResult = terms.clampedResult.transform(indexOf),
             .clampWhen = terms.clampWhen.transform(indexOf) };
}

// The integer operations' building blocks (Task 8 of #536): what Wasm's integer instructions share.

/// Operand @p operand of an integer operation, @p width bits of its register.
/// @param build The row's builder.
/// @param operand The operand's index.
/// @param width 32 for an I32 operand, 64 for an I64 one.
/// @return Its term.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> integerOperand(machine::MeaningBuilder<N>& build,
                                                               unsigned operand,
                                                               uint8_t width)
{
    return build.variable(operationVariableOf(operand), width);
}

/// A comparison's 1-bit @p holds as Wasm's i32 result: 1 or 0.
/// @return Its term, 32 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> truthOf(machine::MeaningTerm<N> holds)
{
    return machine::meaning::zeroExtend(holds, 32);
}

/// A shift or rotate count as Wasm takes it: @p count modulo the width of @p value.
/// @return Its term, at @p count's width.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> wasmCountOf(machine::MeaningTerm<N> count)
{
    return machine::meaning::bitAnd(count, count.builder->constant(count.width - 1U, count.width));
}

/// Whether @p value is zero, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> isZero(machine::MeaningTerm<N> value)
{
    return machine::meaning::equal(value, value.builder->constant(0, value.width));
}

/// Whether @p dividend / @p divisor overflows in two's complement: the least value divided by -1, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> signedDivisionOverflows(machine::MeaningTerm<N> dividend,
                                                                        machine::MeaningTerm<N> divisor)
{
    namespace meaning = machine::meaning;
    auto const width = dividend.width;
    auto const least = dividend.builder->constant(uint64_t { 1 } << (width - 1U), width);
    auto const minusOne = meaning::bitNot(dividend.builder->constant(0, width));
    return meaning::bitAnd(meaning::equal(dividend, least), meaning::equal(divisor, minusOne));
}

/// The 128-bit value of the operands @p low and @p high of a wide operation: @p high above @p low.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> wideOperand(machine::MeaningBuilder<N>& build,
                                                            unsigned low,
                                                            unsigned high)
{
    return machine::meaning::concat(integerOperand(build, high, 64), integerOperand(build, low, 64));
}

// The vector operations' building blocks (#537).

/// Operand @p operand of a vector operation: its register's 128 bits.
/// @param build The row's builder.
/// @param operand The operand's index.
/// @return Its term, 128 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> vectorOperand(machine::MeaningBuilder<N>& build,
                                                              unsigned operand)
{
    return build.variable(operationVariableOf(operand), 128);
}

/// The 128-bit immediates of a vector operation: v128.const's Value (its two 64-bit immediates, the high one
/// above), i8x16.shuffle's ShuffleLane (its sixteen lane indices, lane i's in byte i), each one variable.
/// @param build The row's builder.
/// @param field The immediate.
/// @return Its term, 128 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> vectorImmediate(machine::MeaningBuilder<N>& build,
                                                                ImmediateField field)
{
    return build.variable(operationVariableOf(field), 128);
}

// The guards' building blocks (#536): what Guards.hpp's functions share.

/// guardedIndexOf(type, bits) of operand @p operand, its type its type variable's: an I32's low 32 bits,
/// zero-extended, an I64's 64.
/// @return Its term, 64 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> guardedIndexOperand(machine::MeaningBuilder<N>& build,
                                                                    unsigned operand)
{
    namespace meaning = machine::meaning;
    auto const bits = build.variable(operationVariableOf(operand), 64);
    auto const isI64 = meaning::equal(build.variable(operationTypeVariableOf(operand), 8),
                                      build.constant(std::to_underlying(Type::I64), 8));
    return meaning::ifThenElse(isI64, bits, meaning::zeroExtend(meaning::extract(bits, 31, 0), 64));
}

/// The 64-bit field at @p offset of the record @p record points at.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> wordAt(machine::MeaningTerm<N> record, std::size_t offset)
{
    return machine::meaning::load(machine::meaning::add(record, record.builder->constant(offset, 64)), 8);
}

namespace detail
{
    namespace meaning = machine::meaning;

#define ISOLINE_OPERATION_MEANING(Name, Nodes, Build) \
    inline constexpr auto Name##Meaning = buildOperationMeaning<Nodes>(Build);
#define ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Trap, Build) \
    ISOLINE_OPERATION_MEANING(Name, Nodes, Build)
#define ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING(Name, Nodes, Build) \
    ISOLINE_OPERATION_MEANING(Name, Nodes, Build)
#define ISOLINE_RELAXED_OPERATION_MEANING(Name, Choice, Nodes, Build) \
    inline constexpr auto Name##Relaxed##Choice##Meaning = buildOperationMeaning<Nodes>(Build);
#include <isoline/compiler/intermediate/OperationMeanings.def>
#undef ISOLINE_RELAXED_OPERATION_MEANING
#undef ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING
} // namespace detail

/// Every operation's meaning, one row per row of OperationMeanings.def, keyed by its operation.
inline constexpr auto OperationMeaningTable = std::to_array<OperationMeaning>({
#define ISOLINE_OPERATION_MEANING_ROW(Name, Trap, Source)       \
    { .operation = Operation::Name,                             \
      .nodes = detail::Name##Meaning.meaning.nodes,             \
      .result = detail::Name##Meaning.result,                   \
      .trapsWhen = detail::Name##Meaning.trapsWhen,             \
      .trap = runtime::TrapCode::Trap,                          \
      .trapSource = TrapCodeSource::Source,                     \
      .secondTrapsWhen = detail::Name##Meaning.secondTrapsWhen, \
      .secondTrap = detail::Name##Meaning.secondTrap,           \
      .clamp = detail::Name##Meaning.clamp,                     \
      .clampedResult = detail::Name##Meaning.clampedResult,     \
      .clampWhen = detail::Name##Meaning.clampWhen },
#define ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Trap, Build) \
    ISOLINE_OPERATION_MEANING_ROW(Name, Trap, Row)
#define ISOLINE_OPERATION_MEANING(Name, Nodes, Build) ISOLINE_OPERATION_MEANING_ROW(Name, Unreachable, Row)
#define ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING(Name, Nodes, Build) \
    ISOLINE_OPERATION_MEANING_ROW(Name, Unreachable, TrapImmediate)
#define ISOLINE_RELAXED_OPERATION_MEANING(Name, Choice, Nodes, Build)
#include <isoline/compiler/intermediate/OperationMeanings.def>
#undef ISOLINE_RELAXED_OPERATION_MEANING
#undef ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING
#undef ISOLINE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING_ROW
});

/// The meaning of a relaxed operation under one of its choices (#528's E11): what the operation computes
/// where a target's lowering takes that choice of numerics/RelaxedResults.hpp, which a target's
/// RelaxedChoices.hpp names for each of its rows.
struct RelaxedOperationMeaning
{
    OperationMeaning meaning; ///< Its meaning, of its operation.
    uint8_t choice = 0;       ///< The choice of RelaxedChoiceTable, for its operator, that it computes.
};

namespace detail
{
    /// Every relaxed row of OperationMeanings.def, then an end marker, which RelaxedOperationMeaningTable
    /// leaves out: a table of no relaxed row yet still has one.
    inline constexpr auto RelaxedOperationMeaningRows = std::to_array<RelaxedOperationMeaning>({
#define ISOLINE_OPERATION_MEANING(Name, Nodes, Build)
#define ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Trap, Build)
#define ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING(Name, Nodes, Build)
#define ISOLINE_RELAXED_OPERATION_MEANING(Name, Choice, Nodes, Build)                 \
    { .meaning = { .operation = Operation::Name,                                      \
                   .nodes = Name##Relaxed##Choice##Meaning.meaning.nodes,             \
                   .result = Name##Relaxed##Choice##Meaning.result,                   \
                   .trapsWhen = Name##Relaxed##Choice##Meaning.trapsWhen,             \
                   .trap = runtime::TrapCode::Unreachable,                            \
                   .trapSource = TrapCodeSource::Row,                                 \
                   .secondTrapsWhen = Name##Relaxed##Choice##Meaning.secondTrapsWhen, \
                   .secondTrap = Name##Relaxed##Choice##Meaning.secondTrap,           \
                   .clamp = Name##Relaxed##Choice##Meaning.clamp },                   \
      .choice = Choice },
#include <isoline/compiler/intermediate/OperationMeanings.def>
#undef ISOLINE_RELAXED_OPERATION_MEANING
#undef ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING
        RelaxedOperationMeaning {},
    });
} // namespace detail

/// Every relaxed operation's meaning under each choice a row of OperationMeanings.def gives it.
inline constexpr auto RelaxedOperationMeaningTable =
    std::span(detail::RelaxedOperationMeaningRows).first(detail::RelaxedOperationMeaningRows.size() - 1);

/// The meaning of the relaxed operation @p operation under its choice @p choice.
/// @param operation The relaxed operation.
/// @param choice Its choice of RelaxedChoiceTable.
/// @return Its meaning; none where no row gives that choice one yet.
[[nodiscard]] constexpr std::optional<OperationMeaning> relaxedMeaningOf(Operation operation,
                                                                         uint8_t choice) noexcept
{
    for (auto const& row: RelaxedOperationMeaningTable)
        if (row.meaning.operation == operation && row.choice == choice)
            return row.meaning;
    return std::nullopt;
}

/// The meaning of @p operation.
/// @param operation The operation.
/// @return Its meaning; none for an operation without one yet.
[[nodiscard]] constexpr std::optional<OperationMeaning> meaningOf(Operation operation) noexcept
{
    auto const row = std::ranges::find(OperationMeaningTable, operation, &OperationMeaning::operation);
    if (row == OperationMeaningTable.end())
        return std::nullopt;
    return *row;
}

} // namespace isoline::compiler::intermediate
