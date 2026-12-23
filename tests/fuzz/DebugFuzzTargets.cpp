// SPDX-License-Identifier: Apache-2.0
#include "DebugFuzzTargets.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/testing/ReadEverything.hpp>
#include <isoline/json/ReadError.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/testing/ReadEverything.hpp>

namespace isoline::fuzz::debug
{

namespace
{
    [[nodiscard]] std::string textOf(std::span<std::byte const> bytes)
    {
        auto text = std::string(bytes.size(), '\0');
        std::ranges::transform(bytes, text.begin(), [](std::byte each) { return static_cast<char>(each); });
        return text;
    }

    /// Whether a text has a line and a column, both from 1, or ends there.
    [[nodiscard]] bool isPlaceOf(std::string_view text, uint32_t line, uint32_t column)
    {
        auto number = uint32_t { 0 };
        for (auto const each: text | std::views::split('\n'))
            if (++number == line)
                return column >= 1 && column <= std::ranges::size(each) + 1;
        // An empty text has a first line, too.
        return number == 0 && line == 1 && column == 1;
    }

    /// The code of a module and the module's debug sections, which live as long as the map.
    struct Loaded
    {
        isoline::debug::CodeMap map;
        dwarf::Sections sections;
    };

    /// Loads a module.
    /// @return It; nothing if it is none.
    [[nodiscard]] std::optional<Loaded> loaded(std::span<std::byte const> module)
    {
        auto const engine = api::Engine { api::EngineConfig { .features = FeatureSet::all(),
                                                              .engine = api::ExecutionEngine::Interpreter,
                                                              .debugCode = api::DebugCode::Emitted } };
        auto const found = engine.load(module);
        if (!found.has_value())
            return std::nullopt;
        auto result = Loaded { .map = isoline::debug::CodeMap::of(*found).value(), .sections = {} };
        for (auto const& custom: result.map.customSections())
            if (auto const id = dwarf::sectionOf(custom.name); id.has_value() && result.sections[*id].empty())
                result.sections[*id] = custom.bytes;
        return result;
    }

    /// A number that follows from every byte of the input (FNV-1a).
    [[nodiscard]] uint32_t numberOf(std::span<std::byte const> input)
    {
        auto number = 2'166'136'261U;
        for (auto const byte: input)
            number = (number ^ std::to_integer<uint32_t>(byte)) * 16'777'619U;
        return number;
    }

    /// Asks for everything in a module's debug information.
    [[nodiscard]] std::expected<void, std::string> asked(Loaded const& module,
                                                         symbols::SymbolOptions const& options,
                                                         uint32_t seed)
    {
        return symbols::testing::readEverything(
                   module.map, module.sections, options, { .files = 4, .places = 8, .seed = seed })
            .transform([](uint64_t /*answers*/) {});
    }

    /// Reads a module from its front, as far as it can be read.
    class SectionReader
    {
      public:
        explicit SectionReader(std::span<std::byte const> bytes): _rest { bytes } {}

        [[nodiscard]] bool isAtEnd() const noexcept { return _rest.empty(); }

        /// As many bytes, or as there are.
        [[nodiscard]] std::span<std::byte const> take(std::size_t count)
        {
            auto const taken = _rest.first(std::min(count, _rest.size()));
            _rest = _rest.subspan(taken.size());
            return taken;
        }

        /// A number of at most 32 bits in LEB128.
        [[nodiscard]] uint32_t number()
        {
            auto value = uint32_t { 0 };
            for (auto const shift: { 0U, 7U, 14U, 21U, 28U })
            {
                auto const byte = take(1);
                if (byte.empty())
                    break;
                value |= (std::to_integer<uint32_t>(byte[0]) & 0x7fU) << shift;
                if ((byte[0] & std::byte { 0x80 }) == std::byte { 0 })
                    break;
            }
            return value;
        }

      private:
        std::span<std::byte const> _rest;
    };
} // namespace

std::expected<void, std::string> runJson(std::span<std::byte const> input)
{
    auto const text = textOf(input);
    auto const value = json::read(text);
    if (!value.has_value())
    {
        auto const& error = value.error();
        if (!isPlaceOf(text, error.line, error.column))
            return std::unexpected { std::format(
                "an error at {}:{}, which is not in the text", error.line, error.column) };
        return {};
    }
    auto const written = json::write(*value);
    auto const again = json::read(written);
    if (!again.has_value())
        return std::unexpected { std::format("what was written is no JSON: {}",
                                             json::describe(again.error())) };
    if (*again != *value)
        return std::unexpected { std::format("read back as another value: {}", written) };
    return {};
}

std::expected<void, std::string> runFormatterRules(std::span<std::byte const> input)
{
    auto const end = std::ranges::find(input, std::byte { 0 });
    auto const file = textOf({ input.begin(), end });
    auto rules = symbols::FormatterRules::read(file);
    if (!rules.has_value())
    {
        auto const& error = rules.error();
        if (error.message.empty())
            return std::unexpected { "an error without a message" };
        if (!isPlaceOf(file, error.line, error.column))
            return std::unexpected { std::format(
                "an error at {}:{}, which is not in the file", error.line, error.column) };
        return {};
    }
    if (end == input.end())
        return {};
    auto const module = loaded({ end + 1, input.end() });
    if (!module.has_value())
        return {};
    return asked(*module, { .formatters = { .user = { *std::move(rules) } } }, numberOf(input));
}

std::expected<void, std::string> runDwarf(std::span<std::byte const> input)
{
    auto module = SectionReader { input };
    static_cast<void>(module.take(8));
    auto sections = dwarf::Sections {};
    while (!module.isAtEnd())
    {
        auto const isCustom = module.take(1)[0] == std::byte { 0 };
        auto section = SectionReader { module.take(module.number()) };
        if (!isCustom)
            continue;
        auto const name = textOf(section.take(section.number()));
        if (auto const id = dwarf::sectionOf(name); id.has_value() && sections[*id].empty())
            sections[*id] = section.take(input.size());
    }
    return dwarf::testing::readEverything(sections).transform([](dwarf::testing::WhatWasRead const&) {});
}

std::expected<void, std::string> runSymbols(std::span<std::byte const> input)
{
    auto const module = loaded(input);
    if (!module.has_value())
        return {};
    auto const seed = numberOf(input);
    auto options = symbols::SymbolOptions {};
    if (seed % 8 == 1)
        options.memoryBudget = uint64_t { 1 } << (10U + (seed / 8 % 12));
    if (seed % 8 == 2)
        options.readBudget = uint64_t { 1 } << (4U + (seed / 8 % 16));
    return asked(*module, options, seed);
}

} // namespace isoline::fuzz::debug
