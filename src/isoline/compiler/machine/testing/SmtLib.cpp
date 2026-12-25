// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/testing/SmtLib.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/numerics/NumericKernels.hpp>

namespace isoline::compiler::machine::testing
{

namespace
{
    /// Where a term stands: a comparison prints as a Bool only where an `ite` tests it.
    enum class Context : uint8_t
    {
        BitVector, ///< A bit-vector operand: a comparison is a 1-bit vector.
        Condition, ///< An `ite`'s condition: a comparison is a Bool, any other 1-bit term is compared to 1.
    };

    /// @return The SMT-LIB literal of the low @p width bits of @p low and @p high.
    std::string literalOf(uint64_t low, uint64_t high, unsigned width)
    {
        auto text = std::string {};
        if (width % 4 == 0)
        {
            text = "#x";
            for (auto const nibble: std::views::iota(0U, width / 4) | std::views::reverse)
            {
                auto const bit = nibble * 4;
                auto const value = bit >= 64 ? (high >> (bit - 64U)) & 0xFU : (low >> bit) & 0xFU;
                text += "0123456789abcdef"[value];
            }
            return text;
        }
        text = "#b";
        for (auto const bit: std::views::iota(0U, width) | std::views::reverse)
            text += ((bit >= 64 ? high >> (bit - 64U) : low >> bit) & 1U) != 0 ? '1' : '0';
        return text;
    }

    /// @return How many of its operand nodes @p node reads.
    std::size_t operandCountOf(MeaningNode const& node)
    {
        switch (node.op)
        {
            case MeaningOp::Variable:
            case MeaningOp::Constant: return 0;
            case MeaningOp::Not:
            case MeaningOp::Extract:
            case MeaningOp::ZeroExtend:
            case MeaningOp::SignExtend:
            case MeaningOp::Load: return 1;
            case MeaningOp::IfThenElse: return 3;
            case MeaningOp::Apply:
                return numerics::numericKernelRow(static_cast<numerics::NumericKernel>(node.literal))
                    .operands;
            case MeaningOp::Call: return callOperandCountOf(node.literal);
            default: return 2;
        }
    }

    /// The printer's recursion over the nodes of one meaning.
    struct Printer
    {
        std::span<MeaningNode const> nodes;

        [[nodiscard]] std::string binary(std::string_view name, MeaningNode const& node) const
        {
            return std::format("({} {} {})", name, term(node.lhs), term(node.rhs));
        }

        [[nodiscard]] std::string comparison(MeaningNode const& node) const
        {
            if (node.op == MeaningOp::UnsignedLess)
                return binary("bvult", node);
            if (node.op == MeaningOp::SignedLess)
                return binary("bvslt", node);
            Require(node.op == MeaningOp::Equal);
            return binary("=", node);
        }

        /// A rotate left by @p count, as (x << (n mod w)) | (x >> (w - n mod w)).
        [[nodiscard]] std::string rotate(MeaningNode const& node,
                                         std::string_view toward,
                                         std::string_view back) const
        {
            auto const value = term(node.lhs);
            auto const width = literalOf(node.width, 0, node.width);
            auto const count = std::format("(bvurem {} {})", term(node.rhs), width);
            return std::format(
                "(bvor ({} {} {}) ({} {} (bvsub {} {})))", toward, value, count, back, value, width, count);
        }

        [[nodiscard]] std::string load(MeaningNode const& node) const
        {
            auto const address = term(node.lhs);
            auto const addressWidth = nodes[node.lhs].width;
            auto bytes = std::string {};
            for (auto const byte: std::views::iota(uint64_t { 0 }, node.literal) | std::views::reverse)
            {
                auto const at = byte == 0
                                    ? address
                                    : std::format("(bvadd {} {})", address, literalOf(byte, 0, addressWidth));
                bytes += std::format("{}(select mem {})", bytes.empty() ? "" : " ", at);
            }
            return node.literal == 1 ? bytes : std::format("(concat {})", bytes);
        }

        /// An uninterpreted kernel's application: `(isoline.<symbol> operands…)`.
        [[nodiscard]] std::string apply(MeaningNode const& node) const
        {
            auto const& row = numerics::numericKernelRow(static_cast<numerics::NumericKernel>(node.literal));
            auto text = std::format("(isoline.{}", row.symbol);
            auto const operands = std::array { node.lhs, node.rhs, node.third };
            for (auto const operand: std::span(operands).first(row.operands))
                text += " " + term(operand);
            return text + ")";
        }

        /// The symbol of a call node's uninterpreted function: its callee, its operands' widths and its own,
        /// `isoline.call<callee>.<widths>`, so that calls of one callee at other widths are other functions.
        [[nodiscard]] std::string callSymbol(MeaningNode const& node) const
        {
            auto text = std::format("isoline.call{}", calleeOf(node.literal));
            auto const operands = std::array { node.lhs, node.rhs, node.third };
            for (auto const operand: std::span(operands).first(callOperandCountOf(node.literal)))
                text += std::format(".{}", nodes[operand].width);
            return text + std::format(".{}", node.width);
        }

        /// An uninterpreted call: `(isoline.call<callee>.<widths> operands…)`.
        [[nodiscard]] std::string call(MeaningNode const& node) const
        {
            auto text = "(" + callSymbol(node);
            auto const operands = std::array { node.lhs, node.rhs, node.third };
            for (auto const operand: std::span(operands).first(callOperandCountOf(node.literal)))
                text += " " + term(operand);
            return text + ")";
        }

        [[nodiscard]] std::string term(uint16_t index, Context context = Context::BitVector) const
        {
            Require(index < nodes.size());
            auto const& node = nodes[index];
            auto const isComparison = node.op == MeaningOp::Equal || node.op == MeaningOp::UnsignedLess
                                      || node.op == MeaningOp::SignedLess;
            if (context == Context::Condition)
                return isComparison ? comparison(node) : std::format("(= {} #b1)", term(index));
            if (isComparison)
                return std::format("(ite {} #b1 #b0)", comparison(node));
            switch (node.op)
            {
                case MeaningOp::Variable: return std::format("v{}", node.literal);
                case MeaningOp::Constant: return literalOf(node.literal, 0, node.width);
                case MeaningOp::Add: return binary("bvadd", node);
                case MeaningOp::Sub: return binary("bvsub", node);
                case MeaningOp::Mul: return binary("bvmul", node);
                case MeaningOp::And: return binary("bvand", node);
                case MeaningOp::Or: return binary("bvor", node);
                case MeaningOp::Xor: return binary("bvxor", node);
                case MeaningOp::Not: return std::format("(bvnot {})", term(node.lhs));
                case MeaningOp::Shl: return binary("bvshl", node);
                case MeaningOp::Lshr: return binary("bvlshr", node);
                case MeaningOp::Ashr: return binary("bvashr", node);
                case MeaningOp::Rotl: return rotate(node, "bvshl", "bvlshr");
                case MeaningOp::Rotr: return rotate(node, "bvlshr", "bvshl");
                case MeaningOp::Extract:
                    return std::format(
                        "((_ extract {} {}) {})", node.literal >> 8U, node.literal & 0xFFU, term(node.lhs));
                case MeaningOp::ZeroExtend:
                    return std::format(
                        "((_ zero_extend {}) {})", node.width - nodes[node.lhs].width, term(node.lhs));
                case MeaningOp::SignExtend:
                    return std::format(
                        "((_ sign_extend {}) {})", node.width - nodes[node.lhs].width, term(node.lhs));
                case MeaningOp::Concat: return binary("concat", node);
                case MeaningOp::IfThenElse:
                    return std::format("(ite {} {} {})",
                                       term(node.lhs, Context::Condition),
                                       term(node.rhs),
                                       term(node.third));
                case MeaningOp::Load: return load(node);
                case MeaningOp::UnsignedDiv: return binary("bvudiv", node);
                case MeaningOp::UnsignedRem: return binary("bvurem", node);
                case MeaningOp::SignedDiv: return binary("bvsdiv", node);
                case MeaningOp::SignedRem: return binary("bvsrem", node);
                case MeaningOp::Apply: return apply(node);
                case MeaningOp::Call: return call(node);
                case MeaningOp::Equal:
                case MeaningOp::UnsignedLess:
                case MeaningOp::SignedLess: break;
            }
            Require(false);
            return {};
        }
    };
} // namespace

std::string smtLibOf(std::span<MeaningNode const> nodes, uint16_t root)
{
    return Printer { .nodes = nodes }.term(root);
}

std::string smtLibDeclarationsOf(std::span<MeaningNode const> nodes, uint16_t root)
{
    // The nodes root reaches: children come before their parents, so one pass down from root marks them all.
    Require(root < nodes.size());
    auto reached = std::vector<uint8_t>(std::size_t { root } + 1U, 0);
    auto applied = std::vector<uint8_t>(numerics::NumericKernelTable.size(), 0);
    auto called = std::vector<std::size_t> {};
    reached[root] = 1;
    for (auto const index:
         std::views::iota(std::size_t { 0 }, std::size_t { root } + 1U) | std::views::reverse)
    {
        if (reached[index] == 0)
            continue;
        auto const& node = nodes[index];
        if (node.op == MeaningOp::Apply)
            applied[node.literal] = 1;
        if (node.op == MeaningOp::Call)
            called.push_back(index);
        auto const operands = operandCountOf(node);
        auto const children = std::array { node.lhs, node.rhs, node.third };
        for (auto const child: std::span(children).first(operands))
            if (child < index)
                reached[child] = 1;
    }
    auto text = std::string {};
    for (auto const& row: numerics::NumericKernelTable)
    {
        if (applied[std::to_underlying(row.kernel)] == 0)
            continue;
        text += std::format("(declare-fun isoline.{} (", row.symbol);
        for (auto const operand: std::views::iota(0U, unsigned { row.operands }))
            text += std::format("{}(_ BitVec {})", operand == 0 ? "" : " ", row.operandBits);
        text += std::format(") (_ BitVec {}))\n", row.resultBits);
    }
    // Each call's function, once per symbol, in node order.
    auto const printer = Printer { .nodes = nodes };
    auto declared = std::vector<std::string> {};
    for (auto const index: called | std::views::reverse)
    {
        auto const& node = nodes[index];
        auto symbol = printer.callSymbol(node);
        if (std::ranges::contains(declared, symbol))
            continue;
        text += std::format("(declare-fun {} (", symbol);
        auto const operands = std::array { node.lhs, node.rhs, node.third };
        for (auto const [position, operand]:
             std::views::zip(std::views::iota(0U), std::span(operands).first(callOperandCountOf(node.literal))))
            text += std::format("{}(_ BitVec {})", position == 0 ? "" : " ", nodes[operand].width);
        text += std::format(") (_ BitVec {}))\n", node.width);
        declared.push_back(std::move(symbol));
    }
    return text;
}

std::string smtLibMemoryOf(std::span<MeaningNode const> nodes, std::span<MemoryEffect const> effects)
{
    auto const printer = Printer { .nodes = nodes };
    auto memory = std::string { "mem" };
    for (auto const& effect: effects)
    {
        auto const address = printer.term(effect.address);
        auto const value = printer.term(effect.value);
        auto stored = memory;
        for (auto const byte: std::views::iota(0U, unsigned { effect.bytes }))
        {
            auto const at =
                byte == 0 ? address : std::format("(bvadd {} {})", address, literalOf(byte, 0, 64));
            stored = std::format(
                "(store {} {} ((_ extract {} {}) {}))", stored, at, (byte * 8U) + 7U, byte * 8U, value);
        }
        memory = effect.when.has_value()
                     ? std::format(
                           "(ite {} {} {})", printer.term(*effect.when, Context::Condition), stored, memory)
                     : stored;
    }
    return memory;
}

} // namespace isoline::compiler::machine::testing
