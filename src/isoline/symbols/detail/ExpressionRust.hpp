// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/detail/ExpressionNumber.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

namespace isoline::symbols::detail
{

/// What the numbers of an expression are in Rust, node by node.
///
/// Every integer keeps its own type, and both sides of an operator have the same one. A literal without a
/// suffix takes that of what it is computed with, however deep it stands: `x == 1 << 31` of a `u64` shifts
/// one. Until it meets a type it is open, and at the end it is an `i32` or an `f64`. A result that its type
/// does not hold is an error, as the program would panic, and so is what rustc refuses.
///
/// Three things are taken that rustc refuses, since they can mean only one thing: `~x` is `!x`, a character
/// is a literal like any other, and `usize` is the unsigned type of its width.
class RustReading
{
  public:
    /// @param tree The expression, which must outlive this object.
    /// @param addressBits ISymbolSource::addressBits(), the width of `usize`.
    RustReading(ExpressionTree const& tree, uint32_t addressBits);

    /// Gives a node a number that was read or computed elsewhere.
    /// @param node The node.
    /// @param number Its number.
    void set(NodeIndex node, Number const& number);

    /// Reads a literal, or computes an operator that is no `&&` or `||`. The operands were given or computed
    /// before.
    /// @param node The node: an IntegerNode, a RealNode, a UnaryNode or a BinaryNode. Any other has no
    /// number.
    /// @return Nothing, or why Rust has no number for it.
    [[nodiscard]] std::expected<void, ExpressionError> compute(NodeIndex node);

    /// The number that a node is. An open one becomes an `i32` or an `f64`.
    /// @param node The node.
    /// @return It, or why there is none.
    [[nodiscard]] std::expected<Number, ExpressionError> numberOf(NodeIndex node) const;

    /// Whether a node holds, which only a `bool` can.
    /// @param node The node.
    /// @return Whether it does, or that it is none.
    [[nodiscard]] std::expected<bool, ExpressionError> truthOf(NodeIndex node) const;

  private:
    using Computed = std::expected<Number, ExpressionError>;

    /// How far the type of a node is known.
    enum class State : uint8_t
    {
        None,        ///< Rust has no number for it, or it was not evaluated.
        OpenInteger, ///< It is made of integer literals without a suffix.
        OpenReal,    ///< It is made of such literals with a fraction.
        Known,
    };

    struct Reading
    {
        State state = State::None;
        Number number {}; ///< Of a Known one.
    };

    [[nodiscard]] std::expected<Reading, ExpressionError> read(NodeIndex index,
                                                               IntegerNode const& node) const;
    [[nodiscard]] std::expected<Reading, ExpressionError> read(NodeIndex index, RealNode const& node) const;
    [[nodiscard]] std::expected<Reading, ExpressionError> read(NodeIndex index, UnaryNode const& node) const;
    [[nodiscard]] std::expected<Reading, ExpressionError> read(NodeIndex index, BinaryNode const& node) const;

    /// An operand as the type of @p like has it, if it is open; else as it is.
    [[nodiscard]] Computed numberLike(NodeIndex node, Number const& like) const;
    [[nodiscard]] Computed literalLike(NodeIndex index, IntegerNode const& node, Number const& like) const;
    /// Calls itself for the operands of an open operation, of which the tree's depth bounds how many there
    /// are.
    /// @param index A node that is open.
    [[nodiscard]] Computed openLike(NodeIndex index, Number const& like) const;
    [[nodiscard]] Computed unary(NodeIndex index, Operator op, Number const& operand) const;
    [[nodiscard]] Computed infix(NodeIndex index, Operator op, Number const& left, Number const& right) const;

    [[nodiscard]] std::unexpected<ExpressionError> refused(ExpressionErrorCode code,
                                                           NodeIndex node,
                                                           std::string detail = {}) const;

    ExpressionTree const& _tree;
    uint32_t _addressBits;
    std::vector<Reading> _readings;
};

} // namespace isoline::symbols::detail
