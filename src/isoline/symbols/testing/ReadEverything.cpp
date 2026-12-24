// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/testing/ReadEverything.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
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
#include <isoline/symbols/testing/MadeUpGuest.hpp>

namespace isoline::symbols::testing
{

namespace
{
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

    /// The line of the variant of the built-in rules that shows a value.
    /// @param explanation Value::explanation().
    /// @return It; nothing where none does.
    [[nodiscard]] std::optional<uint32_t> shownBy(std::string_view explanation)
    {
        constexpr auto Before = std::string_view { "variant in line " };
        auto const end = explanation.find(": it fits and is shown");
        if (end == std::string_view::npos || !explanation.contains(" of the built-in rules"))
            return std::nullopt;
        auto const begin = explanation.rfind(Before, end);
        if (begin == std::string_view::npos)
            return std::nullopt;
        auto line = uint32_t { 0 };
        auto const digits = explanation.substr(begin + Before.size(), end - begin - Before.size());
        auto const read = std::from_chars(digits.data(), digits.data() + digits.size(), line);
        return read.ec == std::errc {} ? std::optional { line } : std::nullopt;
    }

    /// Asks one source everything.
    class Asking
    {
      public:
        Asking(debug::CodeMap const& map, DwarfSymbols& symbols, Effort const& effort):
            _map { &map },
            _symbols { &symbols },
            _effort { effort },
            _guest { std::in_place, effort.seed, effort.memory }
        {
        }

        void all()
        {
            files();
            constexpr auto Names = std::to_array<std::string_view>(
                { "run", "length", "Point::length", "twice<int>", "::run()", "" });
            for (auto const name: Names | std::views::take(_effort.functions))
            {
                auto const found = _symbols->placesOfFunction(name);
                if (found.has_value())
                    check(*found);
                else
                    check(found.error());
            }
            auto const places = instructions();
            for (auto const index: std::views::iota(std::size_t { 0 }, places.size()))
                at(places[index], places[((index * 7) + _effort.seed) % places.size()]);
        }

        WhatWasTold told;
        std::string finding {}; ///< The first thing that cannot be.

      private:
        void fail(std::string what)
        {
            if (finding.empty())
                finding = std::move(what);
        }

        /// Instructions from all over the module: one of them all, and the others with a line, if there are
        /// any.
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
            if (all.empty() || _effort.places == 0)
                return chosen;
            // Most functions of some guests have no lines. A few hundred instructions tell where there are
            // some.
            auto withLine = std::vector<debug::CodeLocation> {};
            for (auto const& each: spread(all, 500))
                if (_symbols->positionOf(each).has_value())
                    withLine.push_back(each);
            chosen = spread(withLine, _effort.places - 1);
            chosen.push_back(all[_effort.seed % all.size()]);
            return chosen;
        }

        /// At most so many of some instructions, at like distances.
        [[nodiscard]] std::vector<debug::CodeLocation> spread(std::span<debug::CodeLocation const> all,
                                                              std::size_t count) const
        {
            auto result = std::vector<debug::CodeLocation> {};
            auto const wanted = std::min(count, all.size());
            for (auto const index: std::views::iota(std::size_t { 0 }, wanted))
                result.push_back(all[((index * all.size() / wanted) + _effort.seed) % all.size()]);
            return result;
        }

        void files()
        {
            for (auto const& file: _symbols->files() | std::views::take(_effort.files))
            {
                checkText("a file's path", file);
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
                    else
                        check(answer.error());
                }
            }
        }

        /// Checks that breakpoints can be set at the places.
        void check(BreakpointPlaces const& places)
        {
            ++told.answers;
            if (places.places.empty())
                fail("a line without places");
            for (auto const& place: places.places)
                if (!_map->ordinalOf(place.location).has_value())
                    fail(std::format("the place {:#x} is no stop", place.location.offset));
        }

        void at(debug::CodeLocation const& where, debug::CodeLocation const& caller)
        {
            told.answers += _symbols->positionOf(where).has_value() ? 1U : 0U;
            told.answers += _symbols->prologueAt(where).has_value() ? 1U : 0U;
            auto stack = Places { { where, std::nullopt, caller }, *_guest };
            auto const frames = _symbols->stack(stack);
            auto last = uint32_t { 0 };
            for (auto const& frame: frames)
            {
                if (frame.physicalFrame < last || frame.physicalFrame > last + 1)
                    fail("a frame of the stack is missing");
                last = frame.physicalFrame;
                steps(frame, where);
            }
            for (auto const memory: std::views::iota(0U, _effort.memories))
            {
                _guest.emplace((_effort.seed * 8) + memory, _effort.memory);
                for (auto const& frame: frames)
                    check(frame);
            }
            if (last != 2)
                fail("the last frame of the stack is missing");
        }

        void steps(LogicalFrame const& frame, debug::CodeLocation const& where)
        {
            using debug::ResumeKind;
            for (auto const kind: { ResumeKind::StepIn, ResumeKind::StepOver, ResumeKind::StepOut })
            {
                told.answers += _symbols->stepPlan(frame, where, kind).within.size();
                for (auto const begunIn: { SteppedFrame::Stands, SteppedFrame::Ended })
                    told.answers += _symbols->finishStep(where, kind, begunIn).has_value() ? 1U : 0U;
            }
        }

        void check(LogicalFrame const& frame)
        {
            ++told.answers;
            checkText("a function's name", frame.function);
            if (frame.position.has_value())
                checkText("the path of a frame", frame.position->path);
            for (auto const& scope: _symbols->scopes(frame))
            {
                checkText("a scope's name", scope.name);
                auto const page = _symbols->variables(frame, scope, *_guest, 0, 10);
                seen(page);
                if (page.values.size() > 10)
                    fail("a page of variables is too long");
                for (auto const& value: page.values)
                    check(value, 2);
                told.answers += _symbols->variables(frame, scope, *_guest, 1000, 5).values.size();
            }
        }

        void check(Value const& value, int depth)
        {
            ++told.answers;
            auto const text = value.text();
            for (auto const& each:
                 { value.name(), value.typeName(), text, value.raw().text(), value.explanation() })
                checkText("a text of a value", each);
            if (text.empty())
                fail("a value without a text");
            if (depth == 0)
                return;
            if (auto const line = shownBy(value.explanation()))
                ++told.variants[*line];
            auto const count = value.childCount();
            auto const page = value.children(0, 5);
            seen(page);
            told.containers += text.starts_with("size ") && !page.values.empty() ? 1U : 0U;
            if (page.values.size() > 5 || (count.has_value() && page.values.size() > *count))
                fail(std::format("a page has {} children", page.values.size()));
            checkSecondPage(value, page);
            for (auto const& child: page.values)
                check(child, depth - 1);
            if (count.has_value() && *count > 1000)
            {
                auto const last = value.children(*count - 3, 5);
                seen(last);
                for (auto const& child: last.values)
                    check(child, 0);
            }
            write(value);
        }

        void seen(Children const& page)
        {
            ++told.ends[static_cast<std::size_t>(std::to_underlying(page.end))];
        }

        /// Checks that two short pages have the children of a long one.
        void checkSecondPage(Value const& value, Children const& whole)
        {
            constexpr auto First = uint32_t { 2 };
            if (whole.values.size() <= First)
                return;
            auto const begin = value.children(0, First);
            auto const rest = value.children(First, static_cast<uint32_t>(whole.values.size()) - First);
            auto names = std::vector<std::string> {};
            for (auto const* const page: { &begin, &rest })
                for (auto const& child: page->values)
                    names.push_back(child.name());
            if (begin.end != WalkEnd::PageFull
                || !std::ranges::equal(names, whole.values, {}, {}, &Value::name))
                fail("the second page does not go on where the first ends");
        }

        /// Checks that a value which was changed is shown in a form it can be changed to. The text of a
        /// pointer may be that of what it leads to instead, and that of an enumerator may stand for several,
        /// which the refusal says. A damaged name of one may read as a number or as flags, which it is then
        /// taken for.
        void write(Value const& value)
        {
            if (!value.write("1").has_value())
                return;
            ++told.answers;
            auto const text = value.text();
            auto const isOfTarget = text.starts_with('"') || text.starts_with('&');
            auto const written = isOfTarget ? std::expected<void, SymbolError> {} : value.write(text);
            if (!written.has_value() && written.error().detail.empty())
                fail(std::format("`{}` was written to a `{}`, but is refused", text, value.typeName()));
            else if (value.text() != text && !readsAsAnother(text))
                fail(std::format("`{}` was written, and `{}` is there", text, value.text()));
            _guest->restore();
        }

        /// Whether the text of a value that is 1 may be an enumerator's name that reads as something else.
        [[nodiscard]] static bool readsAsAnother(std::string_view text)
        {
            auto const isNumber =
                text != "1" && text.find_first_not_of("+-0123456789abcdefABCDEFxX") == std::string_view::npos;
            return isNumber || text.contains('|');
        }

        void checkText(std::string_view what, std::string_view text)
        {
            if (!isUtf8(text))
                fail(std::format("{} is no UTF-8", what));
        }

        /// Checks why there is no answer.
        void check(SymbolError const& error)
        {
            if (describe(error).empty())
                fail("a refusal without a word");
            checkText("a refusal", describe(error));
            checkText("what a refusal says of the reason", error.detail);
            for (auto const& file: error.files)
                checkText("a file's path", file);
        }

        debug::CodeMap const* _map;
        DwarfSymbols* _symbols;
        Effort _effort;
        std::optional<MadeUpGuest> _guest; ///< Never empty: a guest is not assigned to.
    };
} // namespace

WhatWasTold& WhatWasTold::operator+=(WhatWasTold const& other)
{
    answers += other.answers;
    containers += other.containers;
    std::ranges::transform(ends, other.ends, ends.begin(), std::plus {});
    for (auto const& [line, count]: other.variants)
        variants[line] += count;
    return *this;
}

std::expected<WhatWasTold, std::string> readEverything(debug::CodeMap const& map,
                                                       dwarf::Sections const& sections,
                                                       SymbolOptions const& options,
                                                       Effort const& effort)
{
    auto const symbols = DwarfSymbols::createFrom(map, sections, options);
    if (!symbols.has_value())
        return WhatWasTold {};
    auto asking = Asking { map, **symbols, effort };
    asking.all();
    if (!asking.finding.empty())
        return std::unexpected { std::move(asking.finding) };
    // The budget bounds what may grow. A few tables are kept beside it.
    constexpr auto Beside = uint64_t { 64 } << 10U;
    if (auto const kept = (*symbols)->keptBytes(); kept > options.memoryBudget + Beside)
        return std::unexpected { std::format(
            "{} bytes are kept, of a budget of {}", kept, options.memoryBudget) };
    ++asking.told.answers;
    return asking.told;
}

} // namespace isoline::symbols::testing
