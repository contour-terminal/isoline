// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/testing/ReadEverything.hpp>

#include <algorithm>
#include <array>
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
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols::testing
{

namespace
{
    /// A guest whose memory and locals follow from their address, their number and a seed.
    class Numbers final: public IGuest
    {
      public:
        explicit Numbers(uint32_t seed): _seed { seed } {}

        [[nodiscard]] std::expected<void, dwarf::ReadError> readMemory(uint64_t address,
                                                                       std::span<std::byte> into) override
        {
            if (!isInside(address, into.size()))
                return std::unexpected { dwarf::ReadError::OutsideMemory };
            for (auto& byte: into)
                byte = static_cast<std::byte>(((address++ * 2'654'435'761U) + _seed) >> 13U);
            return {};
        }

        [[nodiscard]] std::optional<dwarf::WasmBits> readWasm(dwarf::WasmSpace space, uint32_t index) override
        {
            if (space == dwarf::WasmSpace::Operand || index > 40)
                return std::nullopt;
            auto bits = dwarf::WasmBits { .size = static_cast<uint8_t>(index % 3 == 0 ? 8 : 4) };
            auto value = 0x1000U + (index * 0x40U) + (_seed & 0xfffU);
            for (auto& byte: std::span { bits.bytes }.first<4>())
                byte = static_cast<std::byte>(std::exchange(value, value >> 8U));
            return bits;
        }

        [[nodiscard]] std::expected<void, WriteError> writeMemory(uint64_t address,
                                                                  std::span<std::byte const> from) override
        {
            return isInside(address, from.size()) ? std::expected<void, WriteError> {}
                                                  : std::unexpected { WriteError::OutsideMemory };
        }

        [[nodiscard]] std::expected<void, WriteError> writeWasm(dwarf::WasmSpace /*space*/,
                                                                uint32_t /*index*/,
                                                                dwarf::WasmBits const& /*value*/) override
        {
            return {};
        }

        [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t tableIndex) override
        {
            return tableIndex < 64 ? std::optional { tableIndex * 16 } : std::nullopt;
        }

      private:
        [[nodiscard]] static bool isInside(uint64_t address, std::size_t size) noexcept
        {
            constexpr auto Size = uint64_t { 0x2'0000 };
            return address <= Size && size <= Size - address;
        }

        uint32_t _seed;
    };

    /// A stack that is a list of places.
    class Places final: public IStack
    {
      public:
        Places(std::vector<std::optional<debug::CodeLocation>> places, IGuest& guest):
            _places { std::move(places) }, _guest { &guest }
        {
        }

        [[nodiscard]] uint32_t count() const override { return static_cast<uint32_t>(_places.size()); }
        [[nodiscard]] std::optional<debug::CodeLocation> locationOf(uint32_t frame) const override
        {
            return frame < _places.size() ? _places[frame] : std::nullopt;
        }
        [[nodiscard]] IGuest& guest(uint32_t /*frame*/) override { return *_guest; }

      private:
        std::vector<std::optional<debug::CodeLocation>> _places;
        IGuest* _guest;
    };

    /// Whether a text is UTF-8, as every text of a Value is.
    [[nodiscard]] bool isUtf8(std::string_view text)
    {
        struct Lead
        {
            uint32_t first; ///< The first lead byte of the kind, and the last one.
            uint32_t last;
            uint32_t further; ///< How many bytes follow.
            uint32_t least;   ///< The least character that needs so many.
        };
        constexpr auto Leads = std::to_array<Lead>({ { 0x00, 0x7f, 0, 0 },
                                                     { 0xc2, 0xdf, 1, 0x80 },
                                                     { 0xe0, 0xef, 2, 0x800 },
                                                     { 0xf0, 0xf4, 3, 0x1'0000 } });
        while (!text.empty())
        {
            auto const byte = uint32_t { static_cast<uint8_t>(text.front()) };
            auto const lead = std::ranges::find_if(
                Leads, [byte](Lead const& each) { return each.first <= byte && byte <= each.last; });
            if (lead == Leads.end() || text.size() <= lead->further)
                return false;
            auto character = lead->further == 0 ? byte : byte & (0x3fU >> lead->further);
            for (auto const next: text.substr(1, lead->further))
            {
                auto const bits = uint32_t { static_cast<uint8_t>(next) };
                if ((bits & 0b1100'0000U) != 0b1000'0000U)
                    return false;
                character = (character << 6U) | (bits & 0b0011'1111U);
            }
            if (character < lead->least || character > 0x10'ffffU
                || (character >= 0xd800U && character < 0xe000U))
                return false;
            text.remove_prefix(1 + lead->further);
        }
        return true;
    }

    /// Asks one source everything.
    class Asking
    {
      public:
        Asking(debug::CodeMap const& map, DwarfSymbols& symbols, Effort const& effort):
            _map { &map }, _symbols { &symbols }, _effort { effort }, _guest { effort.seed }
        {
        }

        void all()
        {
            files();
            constexpr auto Names = std::to_array<std::string_view>(
                { "run", "length", "Point::length", "twice<int>", "::run()", "" });
            for (auto const name: Names | std::views::take(_effort.functions))
                if (auto const found = _symbols->placesOfFunction(name))
                    check(*found);
            auto const places = instructions();
            for (auto const index: std::views::iota(std::size_t { 0 }, places.size()))
                at(places[index], places[((index * 7) + _effort.seed) % places.size()]);
        }

        uint64_t answers = 0;
        std::string finding {}; ///< The first thing that cannot be.

      private:
        void fail(std::string what)
        {
            if (finding.empty())
                finding = std::move(what);
        }

        /// Instructions from all over the module.
        [[nodiscard]] std::vector<debug::CodeLocation> instructions() const
        {
            auto all = std::vector<debug::CodeLocation> {};
            for (auto function = uint32_t { 0 };; ++function)
            {
                auto const count = _map->instructionCount(function);
                if (!count.has_value() && count.error().code == debug::BreakpointErrorCode::ImportedFunction)
                    continue;
                if (!count.has_value())
                    break;
                for (auto const each: std::views::iota(0U, 4U))
                    all.push_back(_map->locationOf(function, *count * each / 4).value());
            }
            auto chosen = std::vector<debug::CodeLocation> {};
            auto const step = std::max<std::size_t>(1, all.size() / std::max<std::size_t>(1, _effort.places));
            for (auto index = _effort.seed % step; index < all.size(); index += step)
                chosen.push_back(all[index]);
            return chosen;
        }

        void files()
        {
            for (auto const& file: _symbols->files() | std::views::take(_effort.files))
            {
                auto const lines = _symbols->linesWithCode(file, 1, 400);
                auto wanted = std::vector<uint32_t> { 1, 7, 0, 0xffff'ffffU };
                if (lines.has_value())
                    for (auto const& each: *lines | std::views::take(30))
                        wanted.push_back(each.line);
                auto const all = _symbols->placesOf(file, wanted);
                if (all.size() != wanted.size())
                    fail(std::format("{} lines have {} answers", wanted.size(), all.size()));
                for (auto const& answer: all)
                {
                    if (answer.has_value())
                        check(*answer);
                    else if (describe(answer.error()).empty())
                        fail("a refusal without a word");
                }
            }
        }

        /// Checks that breakpoints can be set at the places.
        void check(BreakpointPlaces const& places)
        {
            ++answers;
            if (places.places.empty())
                fail("a line without places");
            for (auto const& place: places.places)
                if (!_map->ordinalOf(place.location).has_value())
                    fail(std::format("the place {:#x} is no stop", place.location.offset));
        }

        void at(debug::CodeLocation const& where, debug::CodeLocation const& caller)
        {
            answers += _symbols->positionOf(where).has_value() ? 1U : 0U;
            answers += _symbols->prologueAt(where).has_value() ? 1U : 0U;
            auto stack = Places { { where, std::nullopt, caller }, _guest };
            auto const frames = _symbols->stack(stack);
            auto last = uint32_t { 0 };
            for (auto const& frame: frames)
            {
                if (frame.physicalFrame < last || frame.physicalFrame > last + 1)
                    fail("a frame of the stack is missing");
                last = frame.physicalFrame;
                check(frame);
                steps(frame, where);
            }
            if (last != 2)
                fail("the last frame of the stack is missing");
        }

        void steps(LogicalFrame const& frame, debug::CodeLocation const& where)
        {
            using debug::ResumeKind;
            for (auto const kind: { ResumeKind::StepIn, ResumeKind::StepOver, ResumeKind::StepOut })
            {
                answers += _symbols->stepPlan(frame, where, kind).within.size();
                answers += _symbols->finishStep(where, kind).has_value() ? 1U : 0U;
            }
        }

        void check(LogicalFrame const& frame)
        {
            ++answers;
            for (auto const& scope: _symbols->scopes(frame))
            {
                auto const page = _symbols->variables(frame, scope, _guest, 0, 10);
                if (page.values.size() > 10)
                    fail("a page of variables is too long");
                for (auto const& value: page.values)
                    check(value, 2);
                answers += _symbols->variables(frame, scope, _guest, 1000, 5).values.size();
            }
        }

        void check(Value const& value, int depth)
        {
            ++answers;
            auto const text = value.text();
            for (auto const& each:
                 { value.name(), value.typeName(), text, value.raw().text(), value.explanation() })
                if (!isUtf8(each))
                    fail("a text that is no UTF-8");
            if (text.empty())
                fail("a value without a text");
            if (depth == 0)
                return;
            auto const count = value.childCount();
            auto const page = value.children(0, 5);
            if (page.values.size() > 5 || (count.has_value() && page.values.size() > *count))
                fail(std::format("a page has {} children", page.values.size()));
            for (auto const& child: page.values)
                check(child, depth - 1);
            if (count.has_value() && *count > 1000)
                for (auto const& child: value.children(*count - 3, 5).values)
                    check(child, 0);
            answers += value.write("1").has_value() ? 1U : 0U;
        }

        debug::CodeMap const* _map;
        DwarfSymbols* _symbols;
        Effort _effort;
        Numbers _guest;
    };
} // namespace

std::expected<uint64_t, std::string> readEverything(debug::CodeMap const& map,
                                                    dwarf::Sections const& sections,
                                                    SymbolOptions const& options,
                                                    Effort const& effort)
{
    auto const symbols = DwarfSymbols::createFrom(map, sections, options);
    if (!symbols.has_value())
        return uint64_t { 0 };
    auto asking = Asking { map, **symbols, effort };
    asking.all();
    if (!asking.finding.empty())
        return std::unexpected { std::move(asking.finding) };
    return asking.answers + 1;
}

} // namespace isoline::symbols::testing
