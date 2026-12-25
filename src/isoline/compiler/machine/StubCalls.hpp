// SPDX-License-Identifier: Apache-2.0
#pragma once

// A call of a runtime stub as data (#528's E6): a row of a target's StubRows.def names the stub, the words it
// passes after the execution state and the instance context (each one 64-bit word: the row's parameter, an
// operand's register, an immediate of the instruction, or a constant), and what the stub's value is. A
// selection row names one with stubCall(StubRowId); the target's selector materializes the words in order
// (stubWordRegisters()), calls the stub under the host convention as its callStub does, and defines the
// instruction's result from the stub's value. What is shared is here; each target's StubRows.def holds its
// rows.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <span>
#include <string_view>

#include <isoline/compiler/ContextLayout.hpp>

namespace isoline::compiler::machine
{

/// Where a word a stub call passes comes from.
enum class StubWordKind : uint8_t
{
    Parameter, ///< The row's parameter (an operation's code, a stub's selector), materialized.
    Operand,   ///< The instruction's operand `index`, its register as it is.
    Immediate, ///< The instruction's immediate `index`, materialized.
    Constant,  ///< The constant `value`, materialized.
};

/// One word a stub call passes.
struct StubWord
{
    StubWordKind kind = StubWordKind::Parameter; ///< Where it comes from.
    uint8_t index = 0;                           ///< An Operand's or an Immediate's index.
    uint64_t value = 0;                          ///< A Constant's value.
};

/// What a stub call makes of the stub's value.
enum class StubResult : uint8_t
{
    None,  ///< Nothing: the instruction has no result.
    Value, ///< The instruction's result.
};

/// The most words one stub call passes.
inline constexpr auto MaxStubWords = std::size_t { 4 };

/// One row of a target's StubRows.def.
struct StubCallRow
{
    std::string_view name;                       ///< Its name in StubRows.def, its StubRowId enumerator's.
    RuntimeStub stub = RuntimeStub::PollSlow;    ///< The stub it calls.
    uint64_t parameter = 0;                      ///< What a Parameter word passes.
    StubResult result = StubResult::None;        ///< What the stub's value is.
    std::array<StubWord, MaxStubWords> words {}; ///< The words it passes; the first `count`.
    uint8_t count = 0;                           ///< How many words.

    /// @return Its words.
    [[nodiscard]] constexpr std::span<StubWord const> used() const noexcept
    {
        return std::span { words }.first(count);
    }
};

/// The words StubRows.def's rows are spelled with.
namespace stubWords
{
    /// The row's parameter.
    [[nodiscard]] constexpr StubWord parameter() noexcept
    {
        return { .kind = StubWordKind::Parameter };
    }

    /// The instruction's operand @p index, its register.
    [[nodiscard]] constexpr StubWord operand(uint8_t index) noexcept
    {
        return { .kind = StubWordKind::Operand, .index = index };
    }

    /// The instruction's immediate @p index.
    [[nodiscard]] constexpr StubWord immediate(uint8_t index) noexcept
    {
        return { .kind = StubWordKind::Immediate, .index = index };
    }

    /// The constant @p value.
    [[nodiscard]] constexpr StubWord constant(uint64_t value) noexcept
    {
        return { .kind = StubWordKind::Constant, .value = value };
    }
} // namespace stubWords

/// The row @p name: a call of @p stub passing @p words, its parameter @p parameter, its value @p result.
/// @return The row; its count above MaxStubWords where @p words are too many, which isWellFormed() refuses.
[[nodiscard]] constexpr StubCallRow stubCallRowOf(std::string_view name,
                                                  RuntimeStub stub,
                                                  uint64_t parameter,
                                                  StubResult result,
                                                  std::initializer_list<StubWord> words) noexcept
{
    auto row = StubCallRow { .name = name, .stub = stub, .parameter = parameter, .result = result };
    for (auto const position: std::views::iota(std::size_t { 0 }, std::min(words.size(), MaxStubWords)))
        row.words[position] = words.begin()[position];
    row.count = static_cast<uint8_t>(words.size());
    return row;
}

/// @return Whether @p row is well formed: at most MaxStubWords words, each operand and immediate index one of
///         the at most @p operands operands and @p immediates immediates an instruction has.
[[nodiscard]] constexpr bool isWellFormed(StubCallRow const& row,
                                          std::size_t operands,
                                          std::size_t immediates) noexcept
{
    if (row.count > MaxStubWords)
        return false;
    for (auto const& word: row.used())
    {
        if (word.kind == StubWordKind::Operand && word.index >= operands)
            return false;
        if (word.kind == StubWordKind::Immediate && word.index >= immediates)
            return false;
    }
    return true;
}

/// The registers of @p row's words, in order: an Operand's by @p operandRegister, every other word's value
/// materialized by @p materialize, each at its word's turn, so that the Writer calls follow the row.
/// @tparam Register The target's register type.
/// @param row The row.
/// @param immediates The instruction's immediates.
/// @param operandRegister From an operand's index to its register.
/// @param materialize From a 64-bit value to a new register holding it.
/// @return The words' registers; the first row.count of them.
template <typename Register, typename OperandRegister, typename Materialize>
[[nodiscard]] std::array<Register, MaxStubWords> stubWordRegisters(StubCallRow const& row,
                                                                   std::span<uint64_t const> immediates,
                                                                   OperandRegister operandRegister,
                                                                   Materialize materialize)
{
    auto registers = std::array<Register, MaxStubWords> {};
    for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { row.count }))
    {
        auto const& word = row.words[position];
        switch (word.kind)
        {
            case StubWordKind::Operand: registers[position] = operandRegister(word.index); break;
            case StubWordKind::Parameter: registers[position] = materialize(row.parameter); break;
            case StubWordKind::Immediate: registers[position] = materialize(immediates[word.index]); break;
            case StubWordKind::Constant: registers[position] = materialize(word.value); break;
        }
    }
    return registers;
}

} // namespace isoline::compiler::machine
