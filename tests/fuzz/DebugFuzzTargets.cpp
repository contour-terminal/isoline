// SPDX-License-Identifier: Apache-2.0
#include "DebugFuzzTargets.hpp"

#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

    /// Reads a module from its front, as far as it can be read.
    class SectionReader
    {
      public:
        explicit SectionReader(std::span<std::byte const> bytes): _rest { bytes } {}

        /// What was not taken yet.
        [[nodiscard]] std::span<std::byte const> rest() const noexcept { return _rest; }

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

    /// How many bytes come before the sections of a module: the magic number and the version.
    constexpr auto HeaderBytes = std::size_t { 8 };
    constexpr auto Header = std::to_array<uint8_t>({ 0, 'a', 's', 'm', 1, 0, 0, 0 });

    /// An input taken for a module, whatever is wrong with it.
    struct Parts
    {
        std::span<std::byte const> header; ///< The first bytes: a module's, or some that choose.
        std::span<std::byte const> code;   ///< The sections before the first one that a debugger reads.
        dwarf::Sections sections;          ///< The debug information.
    };

    /// Takes an input apart. A section that reaches beyond the end ends there, so that bytes that came or
    /// went in one leave those before it as they were.
    [[nodiscard]] Parts partsOf(std::span<std::byte const> input)
    {
        auto module = SectionReader { input };
        auto parts = Parts { .header = module.take(HeaderBytes), .code = module.rest(), .sections = {} };
        auto isCode = true;
        while (!module.isAtEnd())
        {
            auto const before = module.rest();
            auto const isCustom = module.take(1)[0] == std::byte { 0 };
            auto section = SectionReader { module.take(module.number()) };
            if (!isCustom)
                continue;
            auto const id = dwarf::sectionOf(textOf(section.take(section.number())));
            if (!id.has_value())
                continue;
            if (std::exchange(isCode, false))
                parts.code = parts.code.first(parts.code.size() - before.size());
            if (parts.sections[*id].empty())
                parts.sections[*id] = section.rest();
        }
        return parts;
    }

    /// Loads a module.
    /// @return Its code; nothing if it is none.
    [[nodiscard]] std::optional<isoline::debug::CodeMap> loaded(std::span<std::byte const> module)
    {
        auto const engine = api::Engine { api::EngineConfig { .features = FeatureSet::all(),
                                                              .engine = api::ExecutionEngine::Interpreter,
                                                              .debugCode = api::DebugCode::Emitted } };
        auto const found = engine.load(module);
        return found.has_value() ? std::optional { isoline::debug::CodeMap::of(*found).value() }
                                 : std::nullopt;
    }

    /// The code of some debug guests, which an input chooses by its first byte.
    [[nodiscard]] std::expected<isoline::debug::CodeMap, std::string> const& fixedCode(std::size_t number)
    {
        // An input holds a number of these: append only.
        static constexpr auto Names = std::to_array<std::string_view>({ "library-o0-v4",
                                                                        "shapes-o0-v5",
                                                                        "scalars-o0-v4",
                                                                        "scalars-o0-v4-m64",
                                                                        "inlined-o2-v5",
                                                                        "blocks-o2-v5",
                                                                        "computed-o2-v5",
                                                                        "loops-o3-v5",
                                                                        "linked-o0-v5",
                                                                        "stack-o0-v5",
                                                                        "kinds-o0-v4" });
        static auto const maps = [] {
            auto result = std::vector<std::expected<isoline::debug::CodeMap, std::string>> {};
            for (auto const name: Names)
            {
                auto const path = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "debug-guests"
                                  / std::format("{}.wasm", name);
                auto const module = core::platform::NativeFileSystem::instance().readFile(path);
                auto map = module.has_value() ? loaded(std::as_bytes(std::span { *module })) : std::nullopt;
                if (map.has_value())
                    result.emplace_back(*std::move(map));
                else
                    result.emplace_back(std::unexpect, std::format("no module at {}", path.string()));
            }
            return result;
        }();
        return maps[number % maps.size()];
    }

    /// The code that an input's debug information is asked about: its own, where the input begins as a module
    /// does and what is before the debug information loads, or else one of the fixed ones.
    [[nodiscard]] std::expected<isoline::debug::CodeMap, std::string> codeOf(Parts const& parts)
    {
        // The second half of the header is the seed, so it does not count.
        constexpr auto Magic = std::size_t { 4 };
        auto module = std::vector<std::byte> {};
        std::ranges::transform(
            Header, std::back_inserter(module), [](uint8_t each) { return std::byte { each }; });
        if (parts.header.size() == HeaderBytes
            && std::ranges::equal(parts.header.first(Magic), std::span { module }.first(Magic)))
        {
            module.insert(module.end(), parts.code.begin(), parts.code.end());
            if (auto own = loaded(module); own.has_value())
                return *std::move(own);
        }
        return fixedCode(parts.header.empty() ? 0 : std::to_integer<std::size_t>(parts.header[0]));
    }

    /// The number that chooses what is asked, and of what guest: the second half of the header alone, so that
    /// no other change of an input changes the questions.
    [[nodiscard]] uint32_t seedOf(Parts const& parts)
    {
        auto seed = uint32_t { 0 };
        for (auto const byte: parts.header | std::views::drop(4))
            seed = (seed << 8U) | std::to_integer<uint32_t>(byte);
        return seed;
    }

    /// Asks for everything in an input's debug information.
    [[nodiscard]] std::expected<void, std::string> asked(Parts const& parts,
                                                         symbols::SymbolOptions const& options)
    {
        return codeOf(parts).and_then([&](isoline::debug::CodeMap const& map) {
            // Behind the header of an ordinary module, as every seed is one, no byte says which memory: then
            // it is one of each kind.
            auto const isOrdinary = std::ranges::equal(
                parts.header | std::views::drop(4), Header | std::views::drop(4), {}, [](std::byte each) {
                    return std::to_integer<uint8_t>(each);
                });
            return symbols::testing::readEverything(map,
                                                    parts.sections,
                                                    options,
                                                    { .files = 4,
                                                      .places = isOrdinary ? 3U : 8U,
                                                      .seed = seedOf(parts),
                                                      .memories = isOrdinary ? 5U : 1U })
                .transform([](symbols::testing::WhatWasTold const&) {});
        });
    }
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
    return asked(partsOf({ end + 1, input.end() }), { .formatters = { .user = { *std::move(rules) } } });
}

std::expected<void, std::string> runDwarf(std::span<std::byte const> input)
{
    return dwarf::testing::readEverything(partsOf(input).sections)
        .transform([](dwarf::testing::WhatWasRead const&) {});
}

std::expected<void, std::string> runSymbols(std::span<std::byte const> input)
{
    auto const parts = partsOf(input);
    auto const seed = seedOf(parts);
    auto options = symbols::SymbolOptions {};
    if (seed % 8 == 2)
        options.memoryBudget = uint64_t { 1 } << (10U + (seed / 8 % 12));
    if (seed % 8 == 3)
        options.readBudget = uint64_t { 1 } << (4U + (seed / 8 % 16));
    if (seed % 8 == 4)
        options.lookupBudget = uint64_t { 1 } << (4U + (seed / 8 % 16));
    return asked(parts, options);
}

} // namespace isoline::fuzz::debug
