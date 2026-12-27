// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionTree.hpp>

#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/symbols/detail/ExpressionTokens.hpp>

namespace isoline::symbols::detail
{

std::optional<NodeIndex> negatedBy(ExpressionNode const& node)
{
    auto const* const operation = std::get_if<UnaryNode>(&node.content);
    return operation != nullptr && operation->op == Operator::Not ? std::optional { operation->operand }
                                                                  : std::nullopt;
}

std::string insteadOfNot(std::string_view text, std::span<ExpressionNode const> nodes, NodeIndex negation)
{
    auto const negated = negatedBy(nodes[negation]).value_or(negation);
    // `!!x`, which people write for a truth.
    if (auto const inner = negatedBy(nodes[negated]))
        return std::format("write {}",
                           inBackquotes(std::format("({} != 0)", partOf(text, nodes[*inner].range))));
    auto const operand = partOf(text, nodes[negated].range);
    return std::format("write {} for its bits, or {}",
                       inBackquotes(std::format("~{}", operand)),
                       inBackquotes(std::format("({} == 0)", operand)));
}

} // namespace isoline::symbols::detail
