// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/ShadowStackSamples.hpp>

#include <core/Utils.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <isoline/compiler/machine/ShadowStack.hpp>

namespace isoline::compiler::machine
{

namespace
{
    /// The bytes of one instruction word.
    constexpr auto WordBytes = std::size_t { 4 };

    /// The label a branch names past the sequence's last instruction.
    constexpr auto DoneLabel = std::string_view { ".done" };

    /// A line's text with its label dropped, and the label; empty when it has none.
    struct Labelled
    {
        std::string_view label;       ///< `.name`, or empty.
        std::string_view instruction; ///< The rest.
    };

    [[nodiscard]] Labelled labelledOf(std::string_view line) noexcept
    {
        auto const colon = line.find(": ");
        if (!line.starts_with('.') || colon == std::string_view::npos)
            return Labelled { .label = {}, .instruction = line };
        return Labelled { .label = line.substr(0, colon), .instruction = line.substr(colon + 2) };
    }
} // namespace

std::expected<std::vector<std::string>, std::string> fixedWidthSampleLines(
    std::string_view row, std::span<std::string_view const> text, std::span<std::byte const> code)
{
    if (code.size() != WordBytes * text.size())
        return std::unexpected { std::format(
            "{}: {} bytes of code for {} instructions", row, code.size(), text.size()) };
    auto labels = std::map<std::string_view, std::size_t, std::less<>> { { DoneLabel, text.size() } };
    for (auto const [index, line]: core::views::enumerate(text))
        if (auto const labelled = labelledOf(line); !labelled.label.empty())
            labels.emplace(labelled.label, static_cast<std::size_t>(index));
    auto lines = std::vector<std::string> {};
    for (auto const [index, line]: core::views::enumerate(text))
    {
        auto instruction = std::string { labelledOf(line).instruction };
        if (auto const operand = instruction.find(" ."); operand != std::string::npos)
        {
            auto const label = std::string_view { instruction }.substr(operand + 1);
            auto const target = labels.find(label);
            if (target == labels.end())
                return std::unexpected { std::format("{}: `{}` branches to no label", row, line) };
            auto const distance = (static_cast<int64_t>(target->second) - static_cast<int64_t>(index))
                                  * static_cast<int64_t>(WordBytes);
            instruction = std::format("{} #{}", instruction.substr(0, operand), distance);
        }
        auto const word = code.subspan(static_cast<std::size_t>(index) * WordBytes, WordBytes);
        lines.push_back(std::format("{:02x} {:02x} {:02x} {:02x}\t{}\t{}",
                                    static_cast<unsigned>(word[0]),
                                    static_cast<unsigned>(word[1]),
                                    static_cast<unsigned>(word[2]),
                                    static_cast<unsigned>(word[3]),
                                    instruction,
                                    row));
    }
    return lines;
}

std::expected<std::vector<std::string>, std::string> shadowStackSampleLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const& row: ShadowStackTable)
    {
        if (row.saveCode.empty() && row.unwindCode.empty())
            continue;
        for (auto const& [suffix, text, code]:
             { std::tuple { std::string_view { "Save" }, row.save, row.saveCode },
               std::tuple { std::string_view { "Unwind" }, row.unwind, row.unwindCode },
               std::tuple { std::string_view { "Pop" }, row.pop, row.popCode } })
        {
            auto const sequence = fixedWidthSampleLines(std::format("{}{}", row.name, suffix), text, code);
            if (!sequence)
                return std::unexpected { sequence.error() }; // uncovered(shadow-stack-row-malformed)
            lines.insert(lines.end(), sequence->begin(), sequence->end());
        }
    }
    return lines;
}

} // namespace isoline::compiler::machine
