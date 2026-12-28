// SPDX-License-Identifier: Apache-2.0
#pragma once
// A step row compiled at build time (#541's stage 7): its steps reached as constants of an instantiation, so
// that each target's step meaning, inlined, folds their kind, facts, operand slots and extents away. The
// targets' interpreters stay the reference; these helpers name the positions a compiled walk reaches.
#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <span>

#include <isoline/compiler/machine/Steps.hpp>

namespace isoline::compiler::machine
{

/// A source of a compiled row's steps: a class whose static constexpr `steps()` returns them. A class, not a
/// span or a subobject as a template argument, so that every compiler takes it (MSVC refuses subobjects).
template <typename Source>
concept StepSource = requires {
    { Source::steps() } -> std::convertible_to<std::span<Step const>>;
};

/// The array @p Steps, of static storage, as a StepSource: a whole variable as the template argument, which
/// every compiler takes (a target's rowSteps arrays).
template <auto const& Steps>
struct ArraySteps
{
    /// @return Its steps.
    [[nodiscard]] static constexpr std::span<Step const> steps() noexcept { return Steps; }
};

/// @return The body of the ForEach at @p position of @p steps: its steps up to its EndForEach.
[[nodiscard]] constexpr std::span<Step const> forEachBodyOf(std::span<Step const> steps,
                                                            std::size_t position) noexcept
{
    auto const rest = steps.subspan(position + 1);
    auto const end = std::ranges::find(rest, StepKind::EndForEach, &Step::kind);
    return rest.first(static_cast<std::size_t>(end - rest.begin()));
}

/// @return How many positions of @p steps a run reaches itself: each step but those of a ForEach's body
///         and its EndForEach, which the ForEach's loop runs.
[[nodiscard]] consteval std::size_t walkedStepCount(std::span<Step const> steps) noexcept
{
    auto count = std::size_t { 0 };
    auto position = std::size_t { 0 };
    while (position < steps.size())
    {
        ++count;
        position += steps[position].kind == StepKind::ForEach ? forEachBodyOf(steps, position).size() + 2 : 1;
    }
    return count;
}

/// @return The positions of @p steps a run reaches itself (walkedStepCount()), the first @p Count.
template <std::size_t Count>
[[nodiscard]] consteval std::array<std::size_t, Count> walkedSteps(std::span<Step const> steps) noexcept
{
    auto positions = std::array<std::size_t, Count> {};
    auto count = std::size_t { 0 };
    auto position = std::size_t { 0 };
    while (position < steps.size() && count < Count)
    {
        positions[count++] = position;
        position += steps[position].kind == StepKind::ForEach ? forEachBodyOf(steps, position).size() + 2 : 1;
    }
    return positions;
}

/// The positions of @p Source's steps a run reaches itself (walkedSteps()).
template <StepSource Source>
inline constexpr auto WalkedStepsOf = walkedSteps<walkedStepCount(Source::steps())>(Source::steps());

} // namespace isoline::compiler::machine
