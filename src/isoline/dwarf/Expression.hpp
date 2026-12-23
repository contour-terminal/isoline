// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::dwarf
{

/// The largest value of WebAssembly, a vector, in bytes.
inline constexpr auto WasmValueSize = std::size_t { 16 };

/// Where a paused function keeps a value outside of memory.
enum class WasmSpace : uint8_t
{
    Local,   ///< A local, parameters first.
    Global,  ///< A global of the module.
    Operand, ///< A value on the operand stack of the function, counted from the bottom.
};

/// Why memory cannot be read.
enum class ReadError : uint8_t
{
    OutsideMemory,
    NoMemory,
};

/// A Wasm value.
struct WasmBits
{
    std::array<std::byte, WasmValueSize> bytes {}; ///< The value, little endian, from the first byte on.
    uint8_t size = 0;                              ///< How many bytes it has: those of its type.
};

/// What an expression reads: the paused function and its memory.
class ITarget
{
  public:
    ITarget() = default;
    ITarget(ITarget const&) = delete;
    ITarget& operator=(ITarget const&) = delete;
    ITarget(ITarget&&) = delete;
    ITarget& operator=(ITarget&&) = delete;
    virtual ~ITarget() = default;

    /// Reads memory.
    /// @param address The first byte.
    /// @param into What to fill.
    /// @return Nothing, or why not all of it can be read.
    [[nodiscard]] virtual std::expected<void, ReadError> readMemory(uint64_t address,
                                                                    std::span<std::byte> into) = 0;

    /// Reads a local, a global or an operand.
    /// @param space Which of them.
    /// @param index Its number.
    /// @return The value; nothing where there is none.
    [[nodiscard]] virtual std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) = 0;
};

/// A value that nobody can tell.
struct Unavailable
{
    /// Why. BadOffset stands for a value the program does not keep, too, which an optimiser may cause.
    ErrorCode why {};

    [[nodiscard]] bool operator==(Unavailable const&) const noexcept = default;
};

/// A value in memory.
struct InMemory
{
    uint64_t address = 0; ///< Its first byte.

    [[nodiscard]] bool operator==(InMemory const&) const noexcept = default;
};

/// A value that is the content of a local, a global or an operand, and so can be written there. It has the
/// low bytes of a wider one; one that is narrower than the variable does not tell the rest.
struct InWasm
{
    WasmSpace space {}; ///< Which of them.
    uint32_t index = 0; ///< Its number.

    [[nodiscard]] bool operator==(InWasm const&) const noexcept = default;
};

/// A value that was computed, or is written in the debug information.
struct Constant
{
    std::array<std::byte, WasmValueSize> bytes {}; ///< The value, little endian, from the first byte on.
    /// How many bytes are known, which need not be those of the variable. A narrower variable has the low
    /// ones; of a wider one the rest is not known.
    uint8_t size = 0;

    [[nodiscard]] bool operator==(Constant const&) const noexcept = default;
};

/// A part of a variable, or all of it.
struct Piece
{
    std::variant<Unavailable, InMemory, InWasm, Constant> where; ///< Where its bits are.
    uint32_t bitSize = 0;                                        ///< How many; 0: the whole variable.
    uint32_t bitOffset = 0; ///< Where they begin there, counted from the lowest bit of the first byte.

    [[nodiscard]] bool operator==(Piece const&) const noexcept = default;
};

/// Where a variable is.
struct Location
{
    /// Its parts from the lowest bit on, never none. They may cover less than the variable: the rest is
    /// not available. A piece of a Wasm value or a constant has no more bits than are known there.
    std::vector<Piece> pieces;

    [[nodiscard]] bool operator==(Location const&) const = default;
};

/// How large the variable is whose location is asked for.
struct VariableSize
{
    uint64_t bytes = 0; ///< The size of its type; 0 if it is not known.
};

/// Finds where a location expression leads.
///
/// What DW_OP_WASM_location pushes is the content of a local, a global or an operand, and what an expression
/// computes is an address in memory, unless DW_OP_stack_value says that it is the value. InWasm is given for
/// exactly `DW_OP_WASM_location, DW_OP_stack_value` alone, where the variable is what is kept there.
///
/// **Width.** An expression does not say whether the program computes in 4 bytes or in 8, and DWARF's own
/// rule, the size of an address, is not what clang means: for an i64 in a module of 4-byte addresses it
/// writes `DW_OP_WASM_location, DW_OP_plus_uconst 0x123456789`. A result is given only where all the widths
/// the expression can stand for agree on it, or where the variable has 8 bytes, so that it must be the result
/// in 8. Before DWARF 5 clang writes a number of 4 bytes that becomes one of 8 as a mask or as shifts, and
/// the opposite not at all; what follows is then often known in its low bytes alone, or not at all.
///
/// **What is unavailable.** Whatever is not certain, with the reason: malformed expressions, unknown
/// operators, and those that no compiler writes for WebAssembly (registers, entry values, implicit pointers,
/// typed operators but DW_OP_convert between integers); what the target cannot read; numbers of different
/// widths in one operation; DW_OP_mod and comparisons whose result depends on whether numbers have a sign,
/// since clang writes the same operator for both, whatever type they were converted to; an address that an
/// offset carried beyond the last one. A failure concerns its piece alone where the next piece can be found,
/// otherwise the whole variable.
///
/// **Known limits.** No reader can see where clang describes a value wrongly. A shift or a division of a
/// number of 1 or 2 bytes that the program does not make an int first takes other bits above it in its local
/// for a part of it; before DWARF 5, so does one of a number that was cut to so few bytes.
/// @param expression The bytes, as expressionAt() and Attribute::asExpression() give them; it may be empty.
/// @param unit The unit it belongs to.
/// @param frameBase Where the DW_AT_frame_base of the function leads: the result of evaluate() for it.
/// @param target What to read.
/// @param limits What to refuse: Limits::expressionSteps and Limits::expressionStack give LimitReached.
/// @param firstOnStack The address of the object, for the DW_AT_data_member_location of a virtual base.
/// @param variable The size of the variable. Without it some numbers of 8 bytes are not available: before
/// DWARF 5
///                 `x / 3` and `(int) x / 3` are written alike, and the variable's size alone tells them
///                 apart.
/// @return The location.
[[nodiscard]] Location evaluate(std::span<std::byte const> expression,
                                Unit const& unit,
                                std::optional<Location> const& frameBase,
                                ITarget& target,
                                Limits const& limits,
                                std::optional<uint64_t> firstOnStack = {},
                                VariableSize variable = {});

} // namespace isoline::dwarf
