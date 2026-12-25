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
#include <isoline/compiler/machine/Steps.hpp>

namespace isoline::compiler::machine
{

/// Where a word a stub call passes comes from.
enum class StubWordKind : uint8_t
{
    Parameter, ///< The row's parameter (an operation's code, a stub's selector), materialized.
    Operand,   ///< The instruction's operand `index`, its register as it is.
    Immediate, ///< The instruction's immediate `index`, materialized.
    Constant,  ///< The constant `value`, materialized.
    /// The low 64-bit half of the instruction's v128 operand `index`, in a General register: a word of a
    /// StubResult::Halves row only.
    OperandLow,
    /// The high 64-bit half of the instruction's v128 operand `index`, in a General register: a word of a
    /// StubResult::Halves row only.
    OperandHigh,
    /// The half of the instruction's v128 operand `index` the call is for, in a General register: its low
    /// half in the first call, its high half in the second; a word of a StubResult::Halves row only.
    OperandHalf,
    /// The bits of the instruction's float operand `index`, in a General register (#538's rounding stub): the
    /// target moves every float operand a word names so before the words are made, in the order the words
    /// first name them, and its operandRegister then gives that register.
    OperandBits,
    /// How many operands the instruction has, its safepoint's roots left out, materialized (#540:
    /// array.new_fixed's count of elements).
    OperandCount,
};

/// @return Whether a word of @p kind passes a 64-bit half of a v128 operand.
[[nodiscard]] constexpr bool isHalfWord(StubWordKind kind) noexcept
{
    return kind == StubWordKind::OperandLow || kind == StubWordKind::OperandHigh
           || kind == StubWordKind::OperandHalf;
}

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
    /// The instruction's v128 result, made one 64-bit half per call: the stub is called twice, for the low
    /// half and then the high one, after every v128 operand a word names was split into its halves (in the
    /// order the words first name them), and the two values are joined (D10's SSE2 fallback by a stub).
    Halves,
    /// The instruction's float result: the stub's value is its bits, which the target moves into a float
    /// register of the instruction's type (#538's rounding stub).
    Bits,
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

    /// The low half of the instruction's v128 operand @p index.
    [[nodiscard]] constexpr StubWord operandLow(uint8_t index) noexcept
    {
        return { .kind = StubWordKind::OperandLow, .index = index };
    }

    /// The high half of the instruction's v128 operand @p index.
    [[nodiscard]] constexpr StubWord operandHigh(uint8_t index) noexcept
    {
        return { .kind = StubWordKind::OperandHigh, .index = index };
    }

    /// The half of the instruction's v128 operand @p index the call is for.
    [[nodiscard]] constexpr StubWord operandHalf(uint8_t index) noexcept
    {
        return { .kind = StubWordKind::OperandHalf, .index = index };
    }

    /// The bits of the instruction's float operand @p index, in a General register.
    [[nodiscard]] constexpr StubWord operandBits(uint8_t index) noexcept
    {
        return { .kind = StubWordKind::OperandBits, .index = index };
    }

    /// How many operands the instruction has.
    [[nodiscard]] constexpr StubWord operandCount() noexcept
    {
        return { .kind = StubWordKind::OperandCount };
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
///         the at most @p operands operands and @p immediates immediates an instruction has, and a half word
///         in a StubResult::Halves row only.
[[nodiscard]] constexpr bool isWellFormed(StubCallRow const& row,
                                          std::size_t operands,
                                          std::size_t immediates) noexcept
{
    if (row.count > MaxStubWords)
        return false;
    for (auto const& word: row.used())
    {
        if (isHalfWord(word.kind) && row.result != StubResult::Halves)
            return false;
        if ((word.kind == StubWordKind::Operand || word.kind == StubWordKind::OperandBits
             || isHalfWord(word.kind))
            && word.index >= operands)
            return false;
        if (word.kind == StubWordKind::Immediate && word.index >= immediates)
            return false;
    }
    return true;
}

/// The registers of @p row's words for its call @p half, in order: an Operand's by @p operandRegister, a half
/// word's by @p halfRegister, every other word's value materialized by @p materialize, each at its word's
/// turn, so that the Writer calls follow the row.
/// @tparam Register The target's register type.
/// @param row The row.
/// @param half The call: 0, or 1 for a StubResult::Halves row's second.
/// @param immediates The instruction's immediates.
/// @param operandRegister From an operand's index to its register.
/// @param halfRegister From an operand's index and a half (0 the low, 1 the high) to the register that holds
///        that half of it.
/// @param materialize From a 64-bit value to a new register holding it.
/// @param operands How many operands the instruction has, which an OperandCount word passes.
/// @return The words' registers; the first row.count of them.
template <typename Register, typename OperandRegister, typename HalfRegister, typename Materialize>
[[nodiscard]] std::array<Register, MaxStubWords> stubWordRegistersOf(StubCallRow const& row,
                                                                     uint8_t half,
                                                                     std::span<uint64_t const> immediates,
                                                                     OperandRegister operandRegister,
                                                                     HalfRegister halfRegister,
                                                                     Materialize materialize,
                                                                     std::size_t operands = 0)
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
            case StubWordKind::OperandLow:
                registers[position] = halfRegister(word.index, uint8_t { 0 });
                break;
            case StubWordKind::OperandHigh:
                registers[position] = halfRegister(word.index, uint8_t { 1 });
                break;
            case StubWordKind::OperandHalf: registers[position] = halfRegister(word.index, half); break;
            // The target moved the operand's bits to a General register before the words.
            case StubWordKind::OperandBits: registers[position] = operandRegister(word.index); break;
            case StubWordKind::OperandCount: registers[position] = materialize(uint64_t { operands }); break;
        }
    }
    return registers;
}

/// The registers of @p row's words, in order, for a row of no half word (isWellFormed() keeps them to
/// StubResult::Halves rows): stubWordRegistersOf() of its one call.
/// @tparam Register The target's register type.
/// @param row The row.
/// @param immediates The instruction's immediates.
/// @param operandRegister From an operand's index to its register.
/// @param materialize From a 64-bit value to a new register holding it.
/// @param operands How many operands the instruction has, which an OperandCount word passes.
/// @return The words' registers; the first row.count of them.
template <typename Register, typename OperandRegister, typename Materialize>
[[nodiscard]] std::array<Register, MaxStubWords> stubWordRegisters(StubCallRow const& row,
                                                                   std::span<uint64_t const> immediates,
                                                                   OperandRegister operandRegister,
                                                                   Materialize materialize,
                                                                   std::size_t operands = 0)
{
    // A row of no half word never asks for a half: the operand's own register stands in, unreached.
    return stubWordRegistersOf<Register>(
        row,
        uint8_t { 0 },
        immediates,
        operandRegister,
        [&](uint8_t operand, uint8_t) { return operandRegister(operand); },
        materialize,
        operands);
}

/// The step that calls runtime stub @p stub with @p words, after the execution state and the instance
/// context, under the target's host convention (#541's E16): each word a register it reads (Role::Use), the
/// stub's value defined into @p result unless it is Slot::None.
/// @param stub The stub.
/// @param words The words it passes, in order, at most MaxStubWords.
/// @param result The register its value defines, or Slot::None.
/// @param when The facts that must all hold.
/// @param unless The facts none of which may hold.
/// @return The step; its count above MaxStepOperands where @p words are too many, which isWellFormed()
///         refuses.
[[nodiscard]] constexpr Step stubCallStep(RuntimeStub stub,
                                          std::initializer_list<StepOperand> words,
                                          Slot result = Slot::None,
                                          Facts when = {},
                                          Facts unless = {}) noexcept
{
    auto step = makeStep(StepKind::StubCall, std::to_underlying(stub), words, when, unless);
    if (result == Slot::None)
        return step;
    if (step.count < MaxStepOperands)
        step.operands[step.count] = { .slot = result, .role = Role::Def };
    ++step.count;
    return step;
}

/// The stubs whose instruction's operands cross the host scratch before the words are made, one
/// runtime::RawValue cell each, in order, as a throw's payload does (P20b D18): the stub roots them while it
/// runs, so that an allocation's collection rewrites them in place.
inline constexpr auto ScratchOperandStubs =
    std::to_array({ RuntimeStub::AllocateObject, RuntimeStub::BulkArray });

/// Whether a call of @p stub passes the instruction's operands through the host scratch
/// (ScratchOperandStubs).
[[nodiscard]] constexpr bool passesOperandsInScratch(RuntimeStub stub) noexcept
{
    return std::ranges::any_of(ScratchOperandStubs, [stub](RuntimeStub row) { return row == stub; });
}

} // namespace isoline::compiler::machine
