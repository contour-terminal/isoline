// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/ExpressionEvaluator.hpp>
#include <isoline/symbols/detail/ExpressionParser.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::detail;
using Code = ExpressionErrorCode;

namespace
{

/// A made-up value.
struct Made
{
    std::string name {}; ///< As a child.
    std::string text {};
    std::optional<AnyNumber> number {};
    std::optional<std::string> string {}; ///< What quoted() gives, all of it.
    std::vector<Made> children {};
    std::vector<Made> elements {}; ///< What element() gives, from 0 on.
    std::string unfound {};        ///< Why a child that is not there may be one after all.
};

class MadeValue final: public IValue
{
  public:
    MadeValue(std::string name, Made made): _name { std::move(name) }, _made { std::move(made) } {}

    [[nodiscard]] std::string name() const override { return _name; }
    [[nodiscard]] std::string typeName() const override { return "Made"; }
    [[nodiscard]] std::string text() override { return _made.text; }
    [[nodiscard]] ChildCount childCount() override { return _made.children.size(); }
    [[nodiscard]] Children children(uint64_t first, uint32_t count) override
    {
        auto page = Children {};
        for (auto const& made: _made.children | std::views::drop(first) | std::views::take(count))
            page.values.emplace_back(std::make_shared<MadeValue>(made.name, made));
        page.end = first + count < _made.children.size() ? WalkEnd::PageFull : WalkEnd::Complete;
        return page;
    }
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view /*text*/) override
    {
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable } };
    }
    [[nodiscard]] std::optional<Value> raw() override { return std::nullopt; }
    [[nodiscard]] std::optional<AnyNumber> number() override { return _made.number; }
    [[nodiscard]] std::optional<QuotedString> quoted(uint32_t longest) override
    {
        return _made.string.transform([longest](std::string const& string) {
            auto const isCut = string.size() > longest;
            return QuotedString { .text = string.substr(0, longest),
                                  .extent = isCut ? TextExtent::Cut : TextExtent::Whole };
        });
    }
    [[nodiscard]] Lookup child(std::string_view name) override
    {
        auto found = IValue::child(name);
        if (!found.value.has_value() && !_made.unfound.empty())
            return { .certainty = Certainty::Uncertain, .detail = _made.unfound };
        return found;
    }
    [[nodiscard]] std::optional<Value> elementAt(int64_t index) override
    {
        if (index < 0 || static_cast<uint64_t>(index) >= _made.elements.size())
            return std::nullopt;
        return Value { std::make_shared<MadeValue>(std::format("[{}]", index),
                                                   _made.elements[static_cast<std::size_t>(index)]) };
    }

  private:
    std::string _name;
    Made _made;
};

[[nodiscard]] Made i(int32_t value)
{
    return { .text = std::format("{}", value), .number = value };
}

[[nodiscard]] Made u(uint32_t value)
{
    return { .text = std::format("{}", value), .number = value };
}

[[nodiscard]] Made named(std::string name, Made made)
{
    made.name = std::move(name);
    return made;
}

[[nodiscard]] Made pointer(uint64_t address, std::vector<Made> target)
{
    auto made = Made { .text = std::format("0x{:x}", address), .number = Address { address } };
    if (!target.empty())
        made.children.push_back(named("*", target.front()));
    made.elements = std::move(target);
    return made;
}

/// The variables of the made-up frame.
[[nodiscard]] std::map<std::string, Made, std::less<>> variables()
{
    auto const point =
        Made { .text = "{ x = 3, y = -4 }", .children = { named("x", i(3)), named("y", i(-4)) } };
    auto const pair = Made { .text = "(2, 3)", .children = { named("__0", i(2)), named("__1", i(3)) } };
    auto const running = Made { .text = "Running", .number = int32_t { 2 } };
    auto const map = Made { .text = "size 5",
                            .children = { named("[7]", i(70)),
                                          named(R"(["key"])", i(71)),
                                          named("[97 'a']", i(72)),
                                          named("['b']", i(75)),
                                          named("[Running]", i(73)),
                                          named(R"(["a\nb"])", i(74)) } };
    return {
        { "i", i(3) },
        { "size", u(3) },
        { "flags", u(6) },
        { "yes", { .text = "true", .number = true } },
        { "no", { .text = "false", .number = false } },
        { "ratio", { .text = "0.1", .number = 0.1F } },
        { "half", { .text = "0.5", .number = 0.5F } },
        // The largest and the least of their types.
        { "full", u(std::numeric_limits<uint32_t>::max()) },
        { "none", u(0) },
        { "wide", { .text = "4294967295", .number = uint64_t { 0xffff'ffff } } },
        { "top", i(std::numeric_limits<int32_t>::max()) },
        { "exact", { .text = "0.1", .number = 0.1 } },
        { "letter", { .text = "97 'a'", .number = int32_t { 'a' } } },
        { "state", running },
        { "ns::State::Running", running },
        { "point", point },
        { "p", pointer(0x1000, { point, i(8) }) },
        { "numbers", pointer(0x2000, { i(10), i(11), i(12), i(13) }) },
        { "null_", pointer(0, {}) },
        { "vector", { .text = "size 2", .children = { named("[0]", i(20)), named("[1]", i(21)) } } },
        { "map", map },
        { "tuple", { .text = "(1, (2, 3))", .children = { named("__0", i(1)), named("__1", pair) } } },
        { "name", { .text = R"("main")", .children = { named("[0]", i('m')) } } },
        { "quote", { .text = R"("a\"b\n")" } },
        { "cut", { .text = R"("abc"...)" } },
        // A source that reads more of a string than it shows.
        { "long", { .text = "\"aaa\"...", .string = std::string(300, 'a') } },
        { "longest", { .text = "\"aaa\"...", .string = std::string(MaxExpressionBytes + 1, 'a') } },
        { "nullText", { .text = "null", .number = Address { 0 } } },
        { "gone", { .text = "not available" } },
        { "partial",
          { .text = "partial",
            .children = { named("x", i(1)) },
            .unfound = "stopped after too many steps" } },
    };
}

/// Evaluates with the made-up variables.
class Frame
{
  public:
    std::set<std::string, std::less<>> doubtful {}; ///< Names that are found, but Uncertain.
    std::vector<std::string> asked {};              ///< The names that were looked up.
    std::string unfound {};                         ///< Why a name that is not there may be one after all.

    [[nodiscard]] std::expected<ExpressionResult, ExpressionError> evaluate(std::string_view text)
    {
        auto const tree = parseExpression(text);
        REQUIRE(tree.has_value());
        return evaluateExpression(*tree, [this](std::string_view name) { return lookup(name); });
    }

    /// The text of the result, or what is wrong.
    [[nodiscard]] std::string textOf(std::string_view text)
    {
        auto const result = evaluate(text);
        return result ? result->text() : describe(result.error(), text);
    }

  private:
    [[nodiscard]] Lookup lookup(std::string_view name)
    {
        asked.emplace_back(name);
        auto const found = _variables.find(name);
        if (found == _variables.end())
            return { .certainty = unfound.empty() ? Certainty::Certain : Certainty::Uncertain,
                     .detail = unfound };
        auto result = Lookup { .value = Value { std::make_shared<MadeValue>(found->first, found->second) } };
        if (doubtful.contains(name))
        {
            result.certainty = Certainty::Uncertain;
            result.detail = "another one is in ns";
        }
        return result;
    }

    std::map<std::string, Made, std::less<>> _variables = variables();
};

struct ResultRow
{
    std::string_view text;
    std::string_view result;
};

void checkResults(std::span<ResultRow const> rows)
{
    auto frame = Frame {};
    for (auto const& row: rows)
    {
        INFO("expression: " << row.text);
        CHECK(frame.textOf(row.text) == row.result);
    }
}

struct ErrorRow
{
    std::string_view text;
    Code code;
    std::string_view part;
    std::string_view detail {};
};

void checkErrors(std::span<ErrorRow const> rows)
{
    auto frame = Frame {};
    for (auto const& row: rows)
    {
        INFO("expression: " << row.text);
        auto const result = frame.evaluate(row.text);
        REQUIRE_FALSE(result.has_value());
        auto const& error = result.error();
        INFO("error: " << describe(error, row.text));
        CHECK(error.code == row.code);
        CHECK(row.text.substr(error.offset, error.length) == row.part);
        CHECK(error.detail == row.detail);
    }
}

} // namespace

TEST_CASE("ExpressionEvaluator.computesWithNumbersAndValues")
{
    checkResults(std::to_array<ResultRow>({
        { "42", "42" },
        { "0xffffffffffffffff", "18446744073709551615" },
        { "1.5", "1.5" },
        { "'A'", "65" },
        { "true", "true" },
        { "i", "3" },
        { "i + 1", "4" },
        { "i * -2", "-6" },
        { "size - 4 > 3", "true" },
        { "i == size", "true" },
        { "(flags & 4) != 0", "true" },
        { "flags & ~4", "2" },
        { "half * 2 == 1", "true" },
        { "i < 5 && size >= 3", "true" },
        { "i > 5 || no", "false" },
        { "!i", "false" },
        { "!null_", "true" },
        { "letter == 'a'", "true" },
        { "state == ns::State::Running", "true" },
        { "yes == !no", "true" },
        { "!yes != !!no", "false" },
        { "!(i == 3) == no", "true" },
    }));
}

TEST_CASE("ExpressionEvaluator.countsInTheBitsThatCCountsIn")
{
    checkResults(std::to_array<ResultRow>({
        { "full + 1 == 0", "true" },
        { "none - 1 == 4294967295", "true" },
        { "none - 1 == 0xffffffff", "true" },
        { "~none == 0xffffffff", "true" },
        { "~full == 0", "true" },
        { "full * 31 == 4294967265", "true" },
        { "full + 1ll", "4294967296" },
        { "wide + 1", "4294967296" },
        { "full << 4 == 0xfffffff0", "true" },
        { "top + 1u", "2147483648" },
        { "numbers[none + 1]", "11" },
        { "none == -1", "false" },
    }));
    checkErrors(std::to_array<ErrorRow>({
        { "top + 1 < 0", Code::Overflow, "top + 1", "it has 32 bits, write `ll` behind a number for 64" },
        { "full == -1", Code::MixedSigns, "full == -1", "it is 4294967295 there" },
        { "0 - i < size", Code::MixedSigns, "0 - i < size", "it is 4294967293 there" },
        { "1 << 40", Code::ShiftOutOfRange, "1 << 40", "it has 32, write `ll` behind a number for 64" },
    }));
}

TEST_CASE("ExpressionEvaluator.followsMembersPointersAndElements")
{
    checkResults(std::to_array<ResultRow>({
        { "point", "{ x = 3, y = -4 }" },
        { "point.y", "-4" },
        // `.` and `->` are the same, and a pointer is followed on the way.
        { "point->y", "-4" },
        { "p.x", "3" },
        { "p->x", "3" },
        { "(*p).y", "-4" },
        { "*p", "{ x = 3, y = -4 }" },
        { "p[0].x", "3" },
        { "*numbers + 1", "11" },
        { "numbers[i]", "13" },
        { "numbers[size - 1u]", "12" },
        { "p[1]", "8" },
        // A container's element is a child of its key.
        { "vector[1]", "21" },
        { "map[7]", "70" },
        { "map[i + 4]", "70" },
        { R"(map["key"])", "71" },
        { R"(map["a\nb"])", "74" },
        { "map['a']", "72" },
        { "map['b']", "75" },
        { "map[letter]", "72" },
        { "map[state]", "73" },
        { "map[ns::State::Running]", "73" },
        { "tuple.0", "1" },
        { "tuple.1.0", "2" },
        { "tuple.1.1 == i", "true" },
        { "partial.x", "1" },
        { "p == 0x1000", "true" },
        { "p != null", "true" },
        { "p < numbers", "true" },
        { "null_ == NULL", "true" },
    }));
    auto frame = Frame {};
    auto const value = frame.evaluate("p->x");
    REQUIRE(value.has_value());
    REQUIRE(value->value().has_value());
    CHECK(value->value()->name() == "x");
    auto const number = frame.evaluate("p->x + 0");
    REQUIRE(number.has_value());
    CHECK_FALSE(number->value().has_value());
}

TEST_CASE("ExpressionEvaluator.comparesStrings")
{
    checkResults(std::to_array<ResultRow>({
        { R"(name == "main")", "true" },
        { R"("main" == name)", "true" },
        { R"(name != "main")", "false" },
        { R"(name == "mai")", "false" },
        { R"(name == "")", "false" },
        { R"(quote == "a\"b\n")", "true" },
        { R"("a" == "a")", "true" },
        { R"("a" == "b")", "false" },
        // An enumerator by its name.
        { R"(state == "Running")", "true" },
        { R"(state == "Stopped")", "false" },
        { R"(nullText == "null")", "false" },
        // What was read of a string that was cut may be enough.
        { R"(cut == "ab")", "false" },
        { R"(cut == "abd and more")", "false" },
        { R"(cut != "x")", "true" },
    }));
    checkErrors(std::to_array<ErrorRow>({
        { R"(cut == "abcd")", Code::StringTooLong, "cut" },
        { R"("abc" != cut)", Code::StringTooLong, "cut" },
        { R"(gone == "x")", Code::NoString, "gone", "`not available`" },
        { R"(point == "x")", Code::NoString, "point", "`{ x = 3, y = -4 }`" },
        { R"(p == "x")", Code::NoString, "p", "`0x1000`" },
        { R"(i == "3")", Code::NoString, "i", "`3`" },
        { R"(letter == "a")", Code::NoString, "letter", "`97 'a'`" },
        { R"(3 == "x")", Code::NoString, "3" },
    }));
}

TEST_CASE("ExpressionEvaluator.readsMoreOfAStringThanIsShown")
{
    auto frame = Frame {};
    auto const same = [&](std::string_view name, std::size_t length) {
        return frame.textOf(std::format("{} == \"{}\"", name, std::string(length, 'a')));
    };
    CHECK(same("long", 300) == "true");
    CHECK(same("long", 299) == "false");
    CHECK(same("long", 301) == "false");
    // No literal is as long as this one, so it is never like it.
    CHECK(same("longest", 4000) == "false");
}

TEST_CASE("ExpressionEvaluator.saysWhatHasNoResult")
{
    checkErrors(std::to_array<ErrorRow>({
        { "i + other", Code::UnknownName, "other" },
        { "int - 1", Code::Cast, "int" },
        { "(size_t) * 3", Code::Cast, "(size_t)" },
        { "point.z", Code::UnknownMember, "point.z", "in `Made`" },
        { "p->z", Code::UnknownMember, "p->z", "in `Made`" },
        { "partial.z", Code::UnknownMember, "partial.z", "in `Made`, stopped after too many steps" },
        { "tuple.2", Code::UnknownMember, "tuple.2", "in `Made`" },
        { "3[0]", Code::UnknownElement, "3[0]", "a number has none" },
        { "(i + 1).x", Code::UnknownMember, "(i + 1).x", "a number has none" },
        { "vector[2]", Code::UnknownElement, "vector[2]", "in `size 2`" },
        { "vector[-1]", Code::UnknownElement, "vector[-1]", "in `size 2`" },
        { "null_[0]", Code::UnknownElement, "null_[0]", "in `0x0`" },
        { "partial[0]", Code::UnknownElement, "partial[0]", "stopped after too many steps" },
        { "*i", Code::NoPointer, "*i", "this is `3`" },
        { "*null_", Code::NoPointer, "*null_", "this is `0x0`" },
        { "*3", Code::NoPointer, "*3" },
        { "point + 1", Code::NoNumber, "point", "`{ x = 3, y = -4 }`" },
        { "1 < gone", Code::NoNumber, "gone", "`not available`" },
        { "gone && i", Code::NoNumber, "gone", "`not available`" },
        { "i && gone", Code::NoNumber, "gone", "`not available`" },
        { "1 + i / (size - 3)", Code::DivisionByZero, "i / (size - 3)" },
        { "i << 64", Code::ShiftOutOfRange, "i << 64", "it has 32, write `ll` behind a number for 64" },
        { "p + 1", Code::PointerArithmetic, "p + 1", "an element is written `p[1]`" },
        { "p == -1", Code::NegativeAddress, "p == -1", "write it as `0xffffffff`" },
    }));
}

TEST_CASE("ExpressionEvaluator.refusesWhatCAndRustReadDifferently")
{
    checkErrors(std::to_array<ErrorRow>({
        { "!i == 0", Code::MisplacedNot, "!i", "write `~i` for its bits, or `(i == 0)`" },
        { "0 == !(flags)",
          Code::MisplacedNot,
          "!(flags)",
          "write `~(flags)` for its bits, or `((flags) == 0)`" },
        { "!!i == yes", Code::MisplacedNot, "!!i", "write `(i != 0)`" },
        { "!!!i == yes", Code::MisplacedNot, "!!!i", "write `(!i != 0)`" },
        { "!null_ == yes", Code::MisplacedNot, "!null_", "write `~null_` for its bits, or `(null_ == 0)`" },
        { "ratio == 0.1", Code::RoundedReal, "0.1", "write `0.1f`" },
        { "1e-1 != ratio", Code::RoundedReal, "1e-1", "write `0.1f`" },
        { "ratio <= (0.1)", Code::RoundedReal, "(0.1)", "write `0.1f`" },
        { "-ratio == -0.1", Code::RoundedReal, "-0.1", "write `-0.1f`" },
    }));
    checkResults(std::to_array<ResultRow>({
        // Both say the same here.
        { "ratio == 0.2", "false" },
        { "ratio < 0.2", "true" },
        { "half == 0.5", "true" },
        { "ratio == 0.1f", "true" },
        { "ratio == 1e300", "false" },
        { "exact == 0.1", "true" },
        // A double beside a float is one in C, and Rust has no such comparison.
        { "ratio == exact", "false" },
    }));
}

TEST_CASE("ExpressionEvaluator.leavesOutWhatDoesNotDecide")
{
    struct AskedRow
    {
        std::string_view text;
        std::string_view result;
        std::vector<std::string> asked;
    };
    for (auto const& row: std::vector<AskedRow> {
             { "no && gone", "false", { "no" } },
             { "yes || gone", "true", { "yes" } },
             { "null_ && null_->x > 3", "false", { "null_" } },
             { "no && gone || i", "true", { "no", "i" } },
             { "(no && gone) == (yes || gone)", "false", { "no", "yes" } },
             { "no && gone && gone", "false", { "no" } },
             { "yes || gone && gone || gone", "true", { "yes" } },
             { "yes && (no || i)", "true", { "yes", "no", "i" } },
             { "!(yes || gone) || 1 + size", "true", { "yes", "size" } },
             { "i && 5", "true", { "i" } },
         })
    {
        INFO("expression: " << row.text);
        auto frame = Frame {};
        CHECK(frame.textOf(row.text) == row.result);
        CHECK(frame.asked == row.asked);
    }
}

TEST_CASE("ExpressionEvaluator.aConditionHoldsOrSaysWhyThatIsNotKnown")
{
    auto frame = Frame {};
    frame.doubtful = { "size", "flags" };
    auto const holds = [&frame](std::string_view text) {
        auto const result = frame.evaluate(text);
        REQUIRE(result.has_value());
        auto const answer = result->holds();
        return answer ? std::string { *answer ? "yes" : "no" } : answer.error();
    };
    CHECK(holds("i") == "yes");
    CHECK(holds("i - 3") == "no");
    CHECK(holds("p") == "yes");
    CHECK(holds("null_") == "no");
    CHECK(holds("0.0") == "no");
    CHECK(holds("point") == "the condition is no number: { x = 3, y = -4 }");
    CHECK(holds("size == 4") == "`size` may be another one: another one is in ns");
    CHECK(holds("size + flags == 4") == "`size` may be another one: another one is in ns");
    // It was not asked for.
    CHECK(holds("no && size") == "no");
    CHECK(frame.evaluate("i")->doubt().empty());

    frame.unfound = "only a part was searched";
    CHECK(frame.textOf("other == 1") == "column 1: no such name was found: only a part was searched");
}

TEST_CASE("ExpressionEvaluator.theDeepestExpression")
{
    auto frame = Frame {};
    auto chain = std::string { "i" };
    for ([[maybe_unused]] auto const time: std::views::iota(1U, MaxExpressionDepth))
        chain.append("+i");
    CHECK(frame.textOf(chain) == std::format("{}", 3 * MaxExpressionDepth));
}
