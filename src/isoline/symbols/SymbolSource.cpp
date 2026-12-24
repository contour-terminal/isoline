// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/SymbolSource.hpp>

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <isoline/symbols/detail/SourceFiles.hpp>

namespace isoline::symbols
{

std::string describe(SymbolError const& error)
{
    auto text = std::string { SymbolErrorTable[std::to_underlying(error.code)].message };
    auto separator = std::string_view { ": " };
    for (auto const& file: error.files)
    {
        text.append(separator).append(file);
        separator = ", ";
    }
    if (!error.detail.empty())
        text.append(": ").append(error.detail);
    return text;
}

bool isSameFrame(std::span<LogicalFrame const> left, std::span<LogicalFrame const> right)
{
    if (left.empty() || left.size() != right.size())
        return false;
    auto const identity = [](LogicalFrame const& frame) {
        return std::tie(frame.function, frame.physicalFrame, frame.inlineDepth, frame.ranges);
    };
    return identity(left.front()) == identity(right.front());
}

std::expected<FileFit, SymbolError> ISymbolSource::fitOf(std::string_view path)
{
    auto known = detail::SourceFiles { {} };
    for (auto const& file: files())
        known.add(file, {});
    return known.fitOf(path);
}

} // namespace isoline::symbols
