// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/SymbolSource.hpp>

#include <algorithm>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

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
    auto const asked = normalizedPath(path);
    auto fit = FileFit {};
    // The source's own names are kept as they are: it is asked by them.
    for (auto& file: files())
    {
        auto const shared = detail::sharedParts(asked, normalizedPath(file));
        if (shared == 0 || shared < fit.sharedParts.value_or(0))
            continue;
        if (shared > fit.sharedParts.value_or(0))
            fit.files.clear();
        fit.sharedParts = shared;
        if (fit.files.size() < FileFit::MostFiles)
            fit.files.push_back(std::move(file));
    }
    std::ranges::sort(fit.files);
    return fit;
}

std::vector<std::optional<SourcePosition>> ISymbolSource::positionsOf(
    std::span<debug::CodeLocation const> where)
{
    auto positions = std::vector<std::optional<SourcePosition>> {};
    positions.reserve(where.size());
    for (auto const& each: where)
        positions.push_back(positionOf(each));
    return positions;
}

} // namespace isoline::symbols
