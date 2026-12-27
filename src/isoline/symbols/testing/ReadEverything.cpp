// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/testing/ReadEverything.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/Expression.hpp>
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

    /// How many reads of the memory a name may take that is no element's. To find out how a value is shown
    /// can take a thousand, as that a string is one by its characters, and a walk over its elements many
    /// thousands.
    constexpr auto MostReadsOfName = uint64_t { 4000 };

    /// How many an expression may, or the look for an element: some for each value that a walk may go over.
    constexpr auto MostReadsOfExpression = 20 * MostSearchedInExpression;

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
            positions(places);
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
                if (auto const fit = _symbols->fitOf(file); fit.has_value())
                    for (auto const& each: fit->files)
                        checkText("a file that fits", each);
                else
                    check(fit.error());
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

        /// Checks that places asked for together have the positions that each has alone.
        void positions(std::span<debug::CodeLocation const> places)
        {
            auto const all = _symbols->positionsOf(places);
            if (all.size() != places.size())
            {
                fail(std::format("{} places have {} positions", places.size(), all.size()));
                return;
            }
            for (auto const& [where, position]: std::views::zip(places, all))
                // Where it takes too long to read for all, some have none.
                if (position.has_value() && position != _symbols->positionOf(where))
                    fail(std::format("the place {:#x} has two positions", where.offset));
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
                _memory = memory;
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
            if (auto const bits = _symbols->addressBits(); bits != 32 && bits != 64)
                fail(std::format("an address has {} bits", bits));
            if (frame.position.has_value())
                checkText("the path of a frame", frame.position->path);
            for (auto const& scope: _symbols->scopes(frame))
            {
                checkText("a scope's name", scope.name);
                auto const page = _symbols->variables(frame, scope, *_guest, 0, 10);
                seen(page);
                if (page.values.size() > 10)
                    fail("a page of variables is too long");
                for (auto const& [index, value]: core::views::enumerate(page.values))
                    check(value, 2, static_cast<uint32_t>(index));
                told.answers += _symbols->variables(frame, scope, *_guest, 1000, 5).values.size();
                for (auto const& [index, value]: core::views::enumerate(page.values | std::views::take(4)))
                    if (isTurnOf(static_cast<uint32_t>(index)))
                        named(frame, value, static_cast<uint32_t>(index));
            }
            if (!isTurnOf(frame.physicalFrame))
                return;
            for (auto const* const name: { "x", "a::x", "::x", "this", "Color::Red" })
                lookUp(frame, name, frame.physicalFrame);
            evaluate(frame, "x + 1 > 2 || a::x != 3 && *this == 0");
        }

        /// Whether what is asked beside a value's text and children is asked with this memory. With each it
        /// would be most of the work, so each value is asked with one of them.
        /// @param value The value's number: that among its siblings and those of what it is in, added up.
        [[nodiscard]] bool isTurnOf(uint32_t value) const
        {
            return (value + _memory) % std::max(_effort.memories, 1U) == 0;
        }

        /// Asks something, which must not take more reads of the memory than it may.
        /// @param what What it is, for a person.
        /// @param most How many reads.
        /// @param question Asks it.
        /// @return What @p question returns.
        template <typename Question>
        [[nodiscard]] auto within(std::string_view what, uint64_t most, Question const& question)
        {
            auto const before = _guest->reads();
            auto result = question();
            if (auto const reads = _guest->reads() - before; reads > most)
                fail(std::format("{} takes {} reads of the memory", what, reads));
            return result;
        }

        /// Asks by the name of a variable that is shown, and of the enumerator it is, if it is one.
        /// @param turn The value's number for isTurnOf().
        void named(LogicalFrame const& frame, Value const& value, uint32_t turn)
        {
            auto const name = value.name();
            lookUp(frame, name, turn);
            evaluate(frame, std::format("{0} == 1 || {0}[1] < 2 || *{0} != 3", name));
            auto const text = value.text();
            if (value.number().has_value() && std::isalpha(static_cast<unsigned char>(text.front())) != 0)
                lookUp(frame, text, turn);
        }

        void lookUp(LogicalFrame const& frame, std::string_view name, uint32_t turn)
        {
            ++told.answers;
            auto const found = within(std::format("to look up `{}`", name), MostReadsOfName, [&] {
                return _symbols->lookup(frame, name, *_guest);
            });
            checkAnswer(found);
            if (!found.value.has_value())
                return;
            ++told.names;
            check(*found.value, 0, turn);
        }

        /// Checks what is said beside a value that was asked for by its name.
        void checkAnswer(Lookup const& found)
        {
            checkText("what is said of a name", found.detail);
            if (found.certainty == Certainty::Uncertain && found.detail.empty())
                fail("a name is uncertain without a word");
        }

        void evaluate(LogicalFrame const& frame, std::string_view text)
        {
            // Not every name of a variable is one in an expression.
            auto const expression = Expression::parse(text);
            if (!expression.has_value())
            {
                checkText("why an expression cannot be read", describe(expression.error(), text));
                return;
            }
            ++told.answers;
            auto const result = within(std::format("`{}`", text), MostReadsOfExpression, [&] {
                return expression->evaluate(*_symbols, frame, *_guest);
            });
            if (!result.has_value())
            {
                auto const& error = result.error();
                if (error.offset > text.size() || error.length > text.size() - error.offset)
                    fail("an expression is wrong outside of its text");
                checkText("why an expression has no result", describe(error, text));
                return;
            }
            ++told.results;
            checkText("a result", result->text());
            checkText("the doubt about a result", result->doubt());
            if (auto const holds = result->holds(); !holds.has_value())
                checkText("why a condition is not known", holds.error());
        }

        /// Asks a value what a client computes with.
        void compute(Value const& value)
        {
            auto const number = value.number();
            if (value.numberRole() == NumberRole::RawPointer && number.has_value()
                && !std::holds_alternative<Address>(*number))
                fail("a pointer whose number is no address");
            checkString(value, 20);
            told.answers += value.address().has_value() ? 1U : 0U;
            told.answers += value.place().has_value() ? 1U : 0U;
        }

        void checkString(Value const& value, uint32_t longest)
        {
            if (auto const string = value.quoted(longest))
                checkText("a string", string->text);
        }

        /// Asks a value for what takes a walk: a long string, and single children.
        void parts(Value const& value)
        {
            checkString(value, 0);
            checkString(value, LongestQuoted);
            for (auto const index: { int64_t { 0 }, int64_t { -1 }, std::numeric_limits<int64_t>::max() })
                if (auto const element = value.element(index))
                    checkText("the text of an element", element->text());
            for (auto const* const name: { "*", "[0]", "x", "" })
                childOf(value, name);
        }

        void childOf(Value const& value, std::string_view name)
        {
            // Only an element may have to be looked for among the others.
            auto const most = name.starts_with('[') ? MostReadsOfExpression : MostReadsOfName;
            auto const child = within(std::format("the child `{}` of a `{}`", name, value.typeName()),
                                      most,
                                      [&] { return value.child(name); });
            checkAnswer(child);
            if (child.value.has_value())
                checkText("the text of a child", child.value->text());
        }

        /// @param turn The value's number for isTurnOf().
        void check(Value const& value, int depth, uint32_t turn)
        {
            ++told.answers;
            auto const text = value.text();
            auto const explanation = value.explanation();
            for (auto const& each: { value.name(), value.typeName(), text, value.raw().text(), explanation })
                checkText("a text of a value", each);
            if (text.empty())
                fail("a value without a text");
            auto const isComputedWith = isTurnOf(turn);
            if (isComputedWith)
                compute(value);
            if (depth == 0)
                return;
            if (isComputedWith)
                parts(value);
            if (auto const line = shownBy(explanation))
                ++told.variants[*line];
            auto const count = value.childCount();
            auto const page = value.children(0, 5);
            seen(page);
            told.containers += text.starts_with("size ") && !page.values.empty() ? 1U : 0U;
            if (page.values.size() > 5 || (count.has_value() && page.values.size() > *count))
                fail(std::format("a page has {} children", page.values.size()));
            checkSecondPage(value, page);
            if (isComputedWith && !page.values.empty())
                childOf(value, page.values.back().name());
            for (auto const& [index, child]: core::views::enumerate(page.values))
                check(child, depth - 1, turn + static_cast<uint32_t>(index));
            if (count.has_value() && *count > 1000)
            {
                auto const last = value.children(*count - 3, 5);
                seen(last);
                for (auto const& [index, child]: core::views::enumerate(last.values))
                    check(child, 0, turn + static_cast<uint32_t>(index));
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
        /// which the refusal says.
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
            else if (value.text() != text)
                fail(std::format("`{}` was written, and `{}` is there", text, value.text()));
            _guest->restore();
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
        uint32_t _memory = 0;              ///< Which of Effort::memories the guest has.
        std::optional<MadeUpGuest> _guest; ///< Never empty: a guest is not assigned to.
    };
} // namespace

WhatWasTold& WhatWasTold::operator+=(WhatWasTold const& other)
{
    answers += other.answers;
    names += other.names;
    results += other.results;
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
