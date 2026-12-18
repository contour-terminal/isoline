// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/CodeMap.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <isoline/meta/Check.hpp>

namespace isoline::compiler
{

namespace
{
    /// @p name with every control character as `?`.
    [[nodiscard]] std::string printableOf(std::string_view name)
    {
        auto text = std::string { name };
        std::ranges::replace_if(
            text,
            [](char character) { return static_cast<unsigned char>(character) < 0x20 || character == 0x7f; },
            '?');
        return text;
    }

    /// The name of the function of @p functionIndex: the name section's, `func[N]` where it names none.
    [[nodiscard]] std::string functionNameOf(std::span<binary::NameAssoc const> names, uint32_t functionIndex)
    {
        auto const found = std::ranges::lower_bound(names, functionIndex, {}, &binary::NameAssoc::index);
        if (found != names.end() && found->index == functionIndex && !found->name.empty())
            return printableOf(found->name);
        return std::format("func[{}]", functionIndex);
    }

    /// Where @p code's instructions end: the start of the data range that holds its unwind table and the pad
    /// before it (Require: one, ending the code, the table within it).
    [[nodiscard]] uint32_t unwindTableStartOf(CompiledCode const& code) noexcept
    {
        ISOLINE_PRECONDITION(!code.dataRanges.empty());
        auto const& range = code.dataRanges.back();
        ISOLINE_PRECONDITION(uint64_t { range.offset } + range.size == code.codeBytes);
        ISOLINE_PRECONDITION(range.offset <= code.unwindTableOffset);
        return range.offset;
    }

    /// The region of @p kind from @p start to @p end.
    [[nodiscard]] CodeRegion regionOf(CodeRegionKind kind,
                                      uint32_t start,
                                      uint32_t end,
                                      std::optional<uint32_t> functionIndex,
                                      std::string name)
    {
        Require(start <= end);
        return CodeRegion { .kind = kind,
                            .functionIndex = functionIndex,
                            .name = std::move(name),
                            .offset = start,
                            .size = end - start };
    }
} // namespace

std::vector<binary::NameAssoc> functionNamesOf(binary::Module const& module)
{
    auto const section =
        std::ranges::find(module.customs, binary::NameSectionName, &binary::CustomSection::name);
    if (section == module.customs.end())
        return {};
    auto names = binary::decodeNameSection(section->bytes);
    if (!names)
        return {};
    return std::move(names->direct[std::to_underlying(binary::NameKind::Function)]);
}

std::vector<CodeRegion> codeMapOf(CompiledCode const& code, std::span<binary::NameAssoc const> functionNames)
{
    auto const codeEnd = code.codeBytes;
    // An unwind table and its pad are the data range that ends the code (Compiler::codeOf()).
    auto const instructionsEnd = code.unwindTableBytes == 0 ? codeEnd : unwindTableStartOf(code);
    auto const functions = code.functionOffsets.size();
    Require(code.adapterOffsets.size() == functions);
    // Imported functions come first in the function index space: one host-call row each.
    auto const imported = static_cast<uint32_t>(code.hostScratchValues.size());
    auto const firstEntry = functions == 0 ? code.trampolineOffset : code.functionOffsets.front();
    auto regions = std::vector<CodeRegion> {};
    regions.reserve((2 * functions) + 4);
    regions.push_back(regionOf(
        CodeRegionKind::Pad, 0, firstEntry, std::nullopt, std::string { nameOf(CodeRegionKind::Pad) }));
    auto const nextOf = [&](std::span<uint32_t const> offsets, std::size_t index, uint32_t after) {
        return index + 1 < offsets.size() ? offsets[index + 1] : after;
    };
    for (auto const codeIndex: std::views::iota(std::size_t { 0 }, functions))
    {
        auto const functionIndex = imported + static_cast<uint32_t>(codeIndex);
        regions.push_back(regionOf(CodeRegionKind::Function,
                                   code.functionOffsets[codeIndex],
                                   nextOf(code.functionOffsets, codeIndex, code.trampolineOffset),
                                   functionIndex,
                                   functionNameOf(functionNames, functionIndex)));
    }
    auto const adaptersStart = functions == 0 ? instructionsEnd : code.adapterOffsets.front();
    regions.push_back(regionOf(CodeRegionKind::Trampoline,
                               code.trampolineOffset,
                               code.trapExitOffset,
                               std::nullopt,
                               std::string { nameOf(CodeRegionKind::Trampoline) }));
    regions.push_back(regionOf(CodeRegionKind::TrapExit,
                               code.trapExitOffset,
                               adaptersStart,
                               std::nullopt,
                               std::string { nameOf(CodeRegionKind::TrapExit) }));
    // The typed entries follow the adapters, each after a pad of zeros in a frame of its own; the first
    // function of each type names its type's.
    auto typed = std::vector<std::pair<uint32_t, uint32_t>> {}; // offset, the first function index
    for (auto const [codeIndex, offset]: core::views::enumerate(code.typedEntryOffsets))
        if (offset != 0 && !std::ranges::contains(typed, offset, &std::pair<uint32_t, uint32_t>::first))
            typed.emplace_back(offset, imported + static_cast<uint32_t>(codeIndex));
    std::ranges::sort(typed);
    auto const padBefore = [&](uint32_t entry) {
        auto const pad = std::ranges::find_if(code.frames, [&](FrameDescription const& frame) {
            return frame.functionOffset + frame.functionBytes == entry;
        });
        Require(pad != code.frames.end()); // Compiler::emitTypedEntries()
        return pad->functionOffset;
    };
    auto const adaptersEnd = typed.empty() ? instructionsEnd : padBefore(typed.front().first);
    for (auto const codeIndex: std::views::iota(std::size_t { 0 }, functions))
    {
        auto const functionIndex = imported + static_cast<uint32_t>(codeIndex);
        regions.push_back(regionOf(CodeRegionKind::EntryAdapter,
                                   code.adapterOffsets[codeIndex],
                                   nextOf(code.adapterOffsets, codeIndex, adaptersEnd),
                                   functionIndex,
                                   functionNameOf(functionNames, functionIndex) + " (entry adapter)"));
    }
    for (auto const [index, entry]: core::views::enumerate(typed))
    {
        auto const [offset, functionIndex] = entry;
        auto const position = static_cast<std::size_t>(index);
        regions.push_back(regionOf(CodeRegionKind::Pad,
                                   padBefore(offset),
                                   offset,
                                   std::nullopt,
                                   std::string { nameOf(CodeRegionKind::Pad) }));
        auto const end = position + 1 < typed.size() ? padBefore(typed[position + 1].first) : instructionsEnd;
        regions.push_back(regionOf(CodeRegionKind::TypedEntry,
                                   offset,
                                   end,
                                   functionIndex,
                                   functionNameOf(functionNames, functionIndex) + " (typed entry)"));
    }
    if (instructionsEnd != codeEnd)
        regions.push_back(regionOf(CodeRegionKind::UnwindTable,
                                   instructionsEnd,
                                   codeEnd,
                                   std::nullopt,
                                   std::string { nameOf(CodeRegionKind::UnwindTable) }));
    return regions;
}

std::optional<std::size_t> findFunction(std::span<CodeRegion const> map, std::string_view selector)
{
    auto const isFunction = [](CodeRegion const& region) {
        return region.kind == CodeRegionKind::Function;
    };
    auto const position = [&](auto const& found) -> std::optional<std::size_t> {
        if (found == map.end())
            return std::nullopt;
        return static_cast<std::size_t>(found - map.begin());
    };
    if (auto const named = position(std::ranges::find_if(
            map, [&](CodeRegion const& region) { return isFunction(region) && region.name == selector; }));
        named)
        return named;
    // An index is decimal digits only: no sign, no space, nothing after them.
    auto const digits = std::string { selector };
    auto index = uint32_t { 0 };
    auto const isDigit = [](char character) {
        return character >= '0' && character <= '9';
    };
    if (digits.empty() || !std::ranges::all_of(digits, isDigit))
        return std::nullopt;
    if (auto const parsed = std::from_chars(digits.data(), digits.data() + digits.size(), index);
        parsed.ec != std::errc {})
        return std::nullopt;
    return position(std::ranges::find_if(
        map, [&](CodeRegion const& region) { return isFunction(region) && region.functionIndex == index; }));
}

} // namespace isoline::compiler
