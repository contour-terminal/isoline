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
};

/// The terms of a row that never traps.
/// @param result Its result.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> operationTerms(machine::MeaningTerm<N> result) noexcept
{
    return { .result = result, .trapsWhen = std::nullopt };
}

/// The terms of a row that traps.
/// @param result Its result, where it does not trap.
/// @param trapsWhen The 1-bit condition under which it traps.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> trappingTerms(machine::MeaningTerm<N> result,
                                                        machine::MeaningTerm<N> trapsWhen) noexcept
{
    return { .result = result, .trapsWhen = trapsWhen };
}

/// A row's meaning, built at build time.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct BuiltOperationMeaning
{
    machine::Meaning<N> meaning;       ///< Its nodes and result.
    std::optional<uint16_t> trapsWhen; ///< The node of its trap condition, if any.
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
    return { .meaning = builder.finish(terms.result),
             .trapsWhen = terms.trapsWhen.transform([](auto const& term) { return term.index; }) };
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
      .trap = runtime::TrapCode::Trap },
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
