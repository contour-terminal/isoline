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

#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::intermediate
{

/// The meaning of one operation.
struct OperationMeaning
{
    Operation operation = Operation::Removed;    ///< The operation.
    std::span<machine::MeaningNode const> nodes; ///< Its meaning's nodes.
    uint16_t result = 0;                         ///< The node of its result.
    std::optional<uint16_t> trapsWhen; ///< The 1-bit node of its trap condition; none if it never traps.
    runtime::TrapCode trap = runtime::TrapCode::Unreachable; ///< What it traps with where trapsWhen holds.
    /// The 1-bit node of a second trap condition, which counts where trapsWhen does not hold (div_s's
    /// overflow after its zero divisor); none if it has no second one.
    std::optional<uint16_t> secondTrapsWhen;
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What it traps with there.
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

/// What a row of OperationMeanings.def builds: its result and, where it traps, its trap condition.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct OperationTerms
{
    machine::MeaningTerm<N> result;                   ///< The result.
    std::optional<machine::MeaningTerm<N>> trapsWhen; ///< The 1-bit trap condition; none if it never traps.
    std::optional<machine::MeaningTerm<N>> secondTrapsWhen; ///< The 1-bit second trap condition, if any.
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What it traps with there.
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
             .secondTrap = runtime::TrapCode::Unreachable };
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
             .secondTrap = runtime::TrapCode::Unreachable };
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
    return {
        .result = result, .trapsWhen = trapsWhen, .secondTrapsWhen = secondTrapsWhen, .secondTrap = secondTrap
    };
}

/// A row's meaning, built at build time.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct BuiltOperationMeaning
{
    machine::Meaning<N> meaning;             ///< Its nodes and result.
    std::optional<uint16_t> trapsWhen;       ///< The node of its trap condition, if any.
    std::optional<uint16_t> secondTrapsWhen; ///< The node of its second, if any.
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What the second traps with.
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
    auto const indexOf = [](auto const& term) {
        return term.index;
    };
    return { .meaning = builder.finish(terms.result),
             .trapsWhen = terms.trapsWhen.transform(indexOf),
             .secondTrapsWhen = terms.secondTrapsWhen.transform(indexOf),
             .secondTrap = terms.secondTrap };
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

namespace detail
{
    namespace meaning = machine::meaning;

#define ISOLINE_OPERATION_MEANING(Name, Nodes, Build) \
    inline constexpr auto Name##Meaning = buildOperationMeaning<Nodes>(Build);
#define ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Trap, Build) \
    ISOLINE_OPERATION_MEANING(Name, Nodes, Build)
#include <isoline/compiler/intermediate/OperationMeanings.def>
#undef ISOLINE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING
} // namespace detail

/// Every operation's meaning, one row per row of OperationMeanings.def, keyed by its operation.
inline constexpr auto OperationMeaningTable = std::to_array<OperationMeaning>({
#define ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Trap, Build) \
    { .operation = Operation::Name,                                  \
      .nodes = detail::Name##Meaning.meaning.nodes,                  \
      .result = detail::Name##Meaning.meaning.root,                  \
      .trapsWhen = detail::Name##Meaning.trapsWhen,                  \
      .trap = runtime::TrapCode::Trap,                               \
      .secondTrapsWhen = detail::Name##Meaning.secondTrapsWhen,      \
      .secondTrap = detail::Name##Meaning.secondTrap },
#define ISOLINE_OPERATION_MEANING(Name, Nodes, Build) \
    ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Unreachable, Build)
#include <isoline/compiler/intermediate/OperationMeanings.def>
#undef ISOLINE_OPERATION_MEANING
#undef ISOLINE_TRAPPING_OPERATION_MEANING
});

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
