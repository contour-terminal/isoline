// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include <isoline/dwarf/Unavailable.hpp>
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

/// A Wasm value.
struct WasmBits
{
    std::array<std::byte, WasmValueSize> bytes {}; ///< The value, little endian, from the first byte on.
    uint8_t size = 0;                              ///< How many bytes it has: those of its type.
};

/// What a register of a machine holds: its low bytes, at most 16 of them, as those of a Wasm value.
using RegisterBits = WasmBits;

/// What an expression reads: the paused function and its memory.
///
/// A program of WebAssembly has no registers, and one for a machine has no locals: a target gives what its
/// kind of program has, and says for the rest that there is none.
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

    /// Reads a register of the function's frame.
    /// @param number Its number, as the machine's ABI has them for DWARF.
    /// @return The value; nothing where there is none, as in WebAssembly.
    [[nodiscard]] virtual std::optional<RegisterBits> readRegister(uint64_t number);

    /// The canonical frame address: what the call frame information of a machine's program computes.
    /// @return The address; nothing where there is none, as in WebAssembly.
    [[nodiscard]] virtual std::optional<uint64_t> callFrameAddress();

    /// What is read from now on is for another piece of the variable. The first one begins without it.
    /// @param bit Where the piece begins in the variable, as ExpressionPiece::bit.
    virtual void beginPiece(uint64_t bit);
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

/// A value that is the content of a register, and so can be written there. As for InWasm, it has the low
/// bytes of a wider one.
struct InRegister
{
    uint64_t number = 0; ///< The register's number, as the machine's ABI has them for DWARF.

    [[nodiscard]] bool operator==(InRegister const&) const noexcept = default;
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
    std::variant<Unavailable, InMemory, InWasm, InRegister, Constant> where; ///< Where its bits are.
    uint32_t bitSize = 0;   ///< How many; 0: the whole variable.
    uint32_t bitOffset = 0; ///< Where they begin there, counted from the lowest bit of the first byte.

    [[nodiscard]] bool operator==(Piece const&) const noexcept = default;
};

/// Where a variable is.
struct Location
{
    /// Its parts from the lowest bit on, never none. They may cover less than the variable: the rest is
    /// not available. A piece of a Wasm value, a register or a constant has no more bits than are known
    /// there.
    std::vector<Piece> pieces;

    [[nodiscard]] bool operator==(Location const&) const = default;
};

/// How large the variable is whose location is asked for.
struct VariableSize
{
    uint64_t bytes = 0; ///< The size of its type; 0 if it is not known.
};

/// A part of an expression that describes one piece of a variable.
struct ExpressionPiece
{
    uint64_t bit = 0; ///< Where the piece begins in the variable.
    /// How many bits it has; the most there are for an expression that is not made of pieces.
    uint64_t size = std::numeric_limits<uint64_t>::max();
    uint64_t from = 0; ///< The first of them in the place that the operators describe.
    /// The operators, without the one that ends the piece.
    std::span<std::byte const> operators {};
};

/// Takes an expression apart: evaluate() finds each piece by its own operators alone.
/// @param expression The expression.
/// @param unit The unit it belongs to. Its Limits::expressionSteps bounds the work.
/// @return Its pieces in their order, never none: one that is not made of pieces is one, and so is one with
///         jumps or with an operator that cannot be read, as nobody can tell where its pieces end, and one
///         with more operators than the limit, of which evaluate() finds nothing.
[[nodiscard]] std::vector<ExpressionPiece> piecesOf(std::span<std::byte const> expression, Unit const& unit);

/// Finds where a location expression leads.
///
/// What DW_OP_WASM_location pushes is the content of a local, a global or an operand, and what an expression
/// computes is an address in memory, unless DW_OP_stack_value says that it is the value. InWasm is given for
/// exactly `DW_OP_WASM_location, DW_OP_stack_value` alone, where the variable is what is kept there.
///
/// **Width.** An expression does not say how wide the numbers of the program are, and DWARF's own rule, the
/// size of an address, is not what clang means: for an i64 in a module of 4-byte addresses it writes
/// `DW_OP_WASM_location, DW_OP_plus_uconst 0x123456789`. A short is kept in a local of 4 bytes, with anything
/// above it. Before DWARF 5 clang writes a number of 4 bytes that becomes one of 8 as a mask or as shifts,
/// and the opposite not at all. A result is given only where all the widths the expression can stand for
/// agree on it, or where the size of the variable tells the width.
///
/// **Registers.** DW_OP_reg names one (InRegister), DW_OP_breg pushes its content and an offset, and
/// DW_OP_call_frame_cfa the canonical frame address, all through ITarget. This half was written from the
/// standard and tried on hand-made expressions alone; what clang writes for WebAssembly was compared with
/// running programs.
///
/// **What is unavailable.** Whatever is not certain, with the reason: malformed expressions, unknown
/// operators, and those that no compiler writes for WebAssembly (entry values, implicit pointers,
/// typed operators but DW_OP_convert between integers); what the target cannot read; numbers of different
/// widths in one operation; DW_OP_mod and comparisons whose result depends on whether numbers have a sign,
/// since clang writes the same operator for both, whatever type they were converted to; an address that an
/// offset carried beyond the last one. A failure concerns its piece alone where the next piece can be found,
/// otherwise the whole variable.
///
/// The value -1 made of one bit is not available either: clang makes it of a variable that is 1, too.
///
/// **Known limits.** No reader of the debug information can see where clang describes a place wrongly, which
/// it does in optimised loops: a local may hold the variable's next value already, and an operand may be on
/// the stack no more. LLVM also gives one local to several values and goes on to name the first: who knows
/// the code can tell (locationAt() gives the range to look at). Before DWARF 5 it may also write `x & 1` for
/// a variable that is x.
/// @param expression The bytes, as expressionAt() and Attribute::asExpression() give them; it may be empty.
/// @param unit The unit it belongs to. Its Limits::expressionSteps and Limits::expressionStack bound the
/// work.
/// @param frameBase Where the DW_AT_frame_base of the function leads: the result of evaluate() for it.
/// @param target What to read.
/// @param firstOnStack The address of the object, for the DW_AT_data_member_location of a virtual base.
/// @param variable The size of the variable. Without it some numbers are not available: a shift of an int and
///                 one of a short are written alike, and before DWARF 5 so are `x / 3` and `(int) x / 3` of a
///                 long long. The variable's size alone tells them apart.
/// @return The location.
[[nodiscard]] Location evaluate(std::span<std::byte const> expression,
                                Unit const& unit,
                                std::optional<Location> const& frameBase,
                                ITarget& target,
                                std::optional<uint64_t> firstOnStack = {},
                                VariableSize variable = {});

} // namespace isoline::dwarf
