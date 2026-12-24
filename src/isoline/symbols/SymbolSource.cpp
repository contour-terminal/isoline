// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/SymbolSource.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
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

namespace
{

    /// Looks for a name among values that are given page by page.
    /// @param page Gives some of them, as Value::children() does.
    [[nodiscard]] Lookup findAmong(std::function<Children(uint64_t, uint32_t)> const& page,
                                   std::string_view name)
    {
        constexpr auto AtOnce = uint32_t { 100 };
        // The text of a key may be cut, and so be another one than its name says.
        constexpr auto CutMark = std::string_view { "...]" };
        auto isCut = false;
        auto first = uint64_t { 0 };
        while (first < MostSearchedForName)
        {
            auto const found = page(first, AtOnce);
            auto const row = std::ranges::find(found.values, name, &Value::name);
            if (row != found.values.end())
                return { .value = *row };
            isCut = isCut || std::ranges::any_of(found.values, [&](Value const& value) {
                        return name.starts_with('[') && value.name().ends_with(CutMark);
                    });
            if (found.end == WalkEnd::Complete && isCut)
                return { .certainty = Certainty::Uncertain, .detail = "it may be one whose name is cut" };
            if (found.end == WalkEnd::Complete)
                return {};
            // A page without a value gives no more the next time either.
            if (found.end != WalkEnd::PageFull || found.values.empty())
            {
                auto const message = WalkEndTable[std::to_underlying(found.end)].message;
                return { .certainty = Certainty::Uncertain,
                         .detail = std::string { message.empty() ? "there may be more than could be looked at"
                                                                 : message } };
            }
            first += found.values.size();
        }
        return { .certainty = Certainty::Uncertain,
                 .detail = std::format("it is not among the first {}", MostSearchedForName) };
    }

} // namespace

std::optional<QuotedString> IValue::quoted(uint32_t /*longest*/)
{
    return std::nullopt;
}

Lookup IValue::child(std::string_view name)
{
    return findAmong([this](uint64_t first, uint32_t count) { return children(first, count); }, name);
}

std::optional<Value> IValue::elementAt(int64_t /*index*/)
{
    return std::nullopt;
}

Lookup Value::child(std::string_view name) const
{
    return _value->child(name);
}

std::optional<Value> Value::element(int64_t index) const
{
    return _value->elementAt(index);
}

Lookup ISymbolSource::lookup(LogicalFrame const& frame, std::string_view name, IGuest& guest)
{
    auto result = Lookup {};
    for (auto const& scope: scopes(frame))
    {
        auto found = findAmong(
            [&](uint64_t first, uint32_t count) { return variables(frame, scope, guest, first, count); },
            name);
        // One that was not looked at may be the one that is meant, also where a later scope has another.
        if (result.certainty == Certainty::Certain)
            result = std::move(found);
        else
            result.value = std::move(found.value);
        if (result.value.has_value())
            break;
    }
    return result;
}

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
