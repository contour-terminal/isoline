// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/ExpressionEvaluator.hpp>
#include <isoline/symbols/detail/ExpressionNumber.hpp>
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
    std::string type = "Made";
    std::string text {};
    std::optional<AnyNumber> number {};
    NumberRole role = NumberRole::Plain;
    std::optional<std::string> string {};     ///< What quoted() gives, all of it.
    std::optional<std::string> quotedText {}; ///< What quoted() gives, as it is.
    bool isEndless = false;                   ///< Whether nobody can tell where the string ends.
    bool isFleeting = false;                  ///< Whether quoted() gives no more than a character of it.
    bool isItsOwnTarget = false;              ///< Whether it is a pointer to itself.
    std::vector<Made> children {};
    std::vector<Made> elements {};   ///< What element() gives, from 0 on.
    std::vector<Made> before {};     ///< What element() gives for -1, if there is one.
    std::string unfound {};          ///< Why a child that is not there may be one after all.
    std::string nowhere {};          ///< Why it is a pointer without a child `*`.
    std::string doubted {};          ///< Why a child that is there may be another one.
    std::vector<AnyNumber> later {}; ///< What number() gives after the first time, as other threads write it.
};

class MadeValue final: public IValue
{
  public:
    MadeValue(std::string name, Made made): _name { std::move(name) }, _made { std::move(made) } {}

    [[nodiscard]] std::string name() const override { return _name; }
    [[nodiscard]] std::string typeName() const override { return _made.type; }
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
    [[nodiscard]] std::optional<AnyNumber> number() override
    {
        auto const now = _made.number;
        if (!_made.later.empty())
        {
            _made.number = _made.later.front();
            _made.later.erase(_made.later.begin());
        }
        return now;
    }
    [[nodiscard]] NumberRole numberRole() override { return _made.role; }
    [[nodiscard]] std::optional<QuotedString> quoted(uint32_t longest) override
    {
        if (_made.isFleeting && longest > 1)
            return std::nullopt;
        if (_made.quotedText.has_value())
            return QuotedString { .text = *_made.quotedText, .extent = TextExtent::Whole };
        if (!_made.string.has_value())
            return std::nullopt;
        auto const isCut = _made.isEndless || _made.string->size() > longest;
        auto const shown = stringText(std::as_bytes(std::span { *_made.string }), 1, longest);
        return QuotedString { .text = shown.text, .extent = isCut ? TextExtent::Cut : TextExtent::Whole };
    }
    [[nodiscard]] Lookup child(std::string_view name, NameWalk& walk) override
    {
        if (_made.isItsOwnTarget && name == "*")
            return { .value = Value { std::make_shared<MadeValue>("*", _made) } };
        auto found = IValue::child(name, walk);
        if (name == "*" && !_made.nowhere.empty())
            return { .detail = _made.nowhere };
        if (!found.value.has_value() && !_made.unfound.empty())
            return { .certainty = Certainty::Uncertain, .detail = _made.unfound };
        if (found.value.has_value() && !_made.doubted.empty())
            return { .value = found.value, .certainty = Certainty::Uncertain, .detail = _made.doubted };
        return found;
    }
    [[nodiscard]] std::optional<Value> elementAt(int64_t index) override
    {
        if (index == -1 && !_made.before.empty())
            return Value { std::make_shared<MadeValue>("[-1]", _made.before.front()) };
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

[[nodiscard]] Made pointer(uint64_t address,
                           std::vector<Made> target,
                           NumberRole role = NumberRole::RawPointer)
{
    auto made = Made { .text = std::format("0x{:x}", address), .number = Address { address }, .role = role };
    if (!target.empty())
        made.children.push_back(named("*", target.front()));
    made.elements = std::move(target);
    made.before = { i(9) };
    return made;
}

/// The variables of the made-up frame.
[[nodiscard]] std::map<std::string, Made, std::less<>> variables()
{
    auto const point =
        Made { .text = "{ x = 3, y = -4 }", .children = { named("x", i(3)), named("y", i(-4)) } };
    auto const pair = Made { .text = "(2, 3)", .children = { named("__0", i(2)), named("__1", i(3)) } };
    auto const running = Made { .type = "ns::State", .text = "Running", .number = int32_t { 2 } };
    auto const stopped = Made { .type = "ns::State", .text = "Stopped", .number = int32_t { 0 } };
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
        { "progress", { .text = "0.7", .number = 0.7F } },
        { "most", { .text = "3.4028235e+38", .number = std::numeric_limits<float>::max() } },
        { "flip", { .text = "1", .number = int32_t { 1 }, .later = { int32_t { 0 } } } },
        { "truth", { .text = "true", .number = true, .later = { int32_t { 5 } } } },
        // The largest and the least of their types.
        { "byte", { .text = "200", .number = uint8_t { 200 } } },
        { "brim", { .text = "255", .number = uint8_t { 255 } } },
        { "bit31", { .text = "2147483648", .number = uint64_t { 0x8000'0000 } } },
        { "full", u(std::numeric_limits<uint32_t>::max()) },
        { "none", u(0) },
        { "wide", { .text = "4294967295", .number = uint64_t { 0xffff'ffff } } },
        { "top", i(std::numeric_limits<int32_t>::max()) },
        { "exact", { .text = "0.1", .number = 0.1 } },
        { "letter", { .text = "97 'a'", .number = int32_t { 'a' } } },
        { "state", running },
        { "::i", i(103) },
        { "::ns::deep", i(104) },
        { "crate::i", i(105) },
        { "ns::State::Running", running },
        { "ns::State::Stopped", stopped },
        { "idle", { .type = "ns::State", .text = "_Idle", .number = int32_t { 3 } } },
        { "odd", { .type = "ns::State", .text = "7", .number = int32_t { 7 } } },
        { "point", point },
        { "p", pointer(0x1000, { point, i(8) }) },
        { "numbers", pointer(0x2000, { i(10), i(11), i(12), i(13) }) },
        { "null_", pointer(0, {}) },
        { "vector", { .text = "size 2", .children = { named("[0]", i(20)), named("[1]", i(21)) } } },
        { "map", map },
        { "tuple", { .text = "(1, (2, 3))", .children = { named("__0", i(1)), named("__1", pair) } } },
        { "name", { .text = "shown", .string = "main", .children = { named("[0]", i('m')) } } },
        { "quote", { .text = "shown", .string = "a\"b\n" } },
        // Its end is not known.
        { "cut", { .text = "shown", .string = "abc", .isEndless = true } },
        // A formatter's summary, which is no string.
        { "summary", { .text = R"("k": "v")" } },
        // A source that reads more of a string than it shows.
        { "long", { .text = "shown", .string = std::string(300, 'a') } },
        { "longest", { .text = "shown", .string = std::string(MaxExpressionBytes + 1, 'a') } },
        // As a wide string shows it.
        { "wide16", { .text = "shown", .quotedText = R"(a\u001bb)" } },
        { "nullText", { .text = "null", .number = Address { 0 } } },
        { "gone", { .text = "not available" } },
        { "twins",
          { .text = "0x10",
            .number = Address { 16 },
            .children = { named("x", i(1)), named("*", i(8)), named("[9]", i(4)) },
            .doubted = "there are two" } },
        { "hiding",
          { .text = "0x10",
            .number = Address { 16 },
            .children = { named("*", { .text = "{}", .children = { named("y", i(2)) } }) },
            .unfound = "a base cannot be read" } },
        // As `&Box<Point>` and `&(i32, (i32, i32))` of Rust.
        { "boxed", pointer(0x3000, { pointer(0x3010, { point }, NumberRole::Box) }, NumberRole::Reference) },
        { "lent",
          pointer(0x3100, { pointer(0x3110, { pair }, NumberRole::Reference) }, NumberRole::Reference) },
        // References of Rust, of which some lead nowhere.
        { "ref", pointer(0x3200, { i(3) }, NumberRole::Reference) },
        { "refs",
          pointer(0x3210, { pointer(0x3200, { i(3) }, NumberRole::Reference) }, NumberRole::Reference) },
        { "owned", pointer(0x3220, { i(3) }, NumberRole::Box) },
        { "truthful", pointer(0x3230, { { .text = "true", .number = true } }, NumberRole::Reference) },
        { "lost", { .text = "not available", .role = NumberRole::Reference } },
        { "refToLost", pointer(0x3240, { { .text = "not available" } }, NumberRole::Reference) },
        { "refDoubted",
          { .text = "0x10",
            .number = Address { 16 },
            .role = NumberRole::Reference,
            .children = { named("*", i(3)) },
            .doubted = "there are two" } },
        // As a frame of an optimised function has them.
        { "dropped", { .type = "Point*", .text = "not available", .nowhere = "not available" } },
        { "outside",
          { .type = "Point*", .text = "outside of the memory", .nowhere = "outside of the memory" } },
        { "toDropped",
          pointer(0x3260,
                  { { .text = "not available", .role = NumberRole::Box, .nowhere = "not available" } },
                  NumberRole::Reference) },
        { "toNull", pointer(0x3270, { pointer(0, {}) }, NumberRole::Reference) },
        // An `Rc<i32>` behind a formatter, and a reference to one.
        { "rc", pointer(0x3280, { i(3) }, NumberRole::Held) },
        { "sameRc", pointer(0x3290, { i(3) }, NumberRole::Held) },
        { "refToRc",
          pointer(0x32a0, { pointer(0x3280, { i(3) }, NumberRole::Held) }, NumberRole::Reference) },
        { "unstated", pointer(0x3250, { i(3) }, NumberRole::Plain) },
        { "raw", pointer(0x3200, { i(3) }) },
        { "cutToo", { .text = "shown", .string = "abc", .isEndless = true } },
        { "fleeting", { .text = "shown", .string = "abc", .isFleeting = true } },
        { "constant", { .type = "const ns::State", .text = "Stopped", .number = int32_t { 0 } } },
        { "abd", { .text = "shown", .string = "abd" } },
        { "abcd", { .text = "shown", .string = "abcd" } },
        // Of 128 bits, that 64 hold.
        { "wideOne", { .text = "1", .number = uint64_t { 1 }, .role = NumberRole::Wide } },
        { "wideNegative", { .text = "-1", .number = int64_t { -1 }, .role = NumberRole::Wide } },
        { "wideMost",
          { .text = "18446744073709551615",
            .number = std::numeric_limits<uint64_t>::max(),
            .role = NumberRole::Wide } },
        // What it points to has a member of the name as well.
        { "shadowing",
          { .text = "0x10",
            .number = Address { 16 },
            .children = { named("x", i(1)), named("*", pointer(0x3010, { point })) } } },
        { "hidingDeeper",
          { .text = "0x10",
            .number = Address { 16 },
            .children = { named("*", pointer(0x3010, { point })) },
            .unfound = "a base cannot be read" } },
        { "endless",
          { .text = "0x10",
            .number = Address { 16 },
            .role = NumberRole::Reference,
            .isItsOwnTarget = true } },
        { "tupleOfTwo",
          { .text = "(1)", .children = { named("__0", i(1)) }, .unfound = "a base cannot be read" } },
        { "keyed",
          { .text = "size 9",
            .children = { named("[2]", i(5)) },
            .unfound = "stopped after too many steps" } },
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
    NumberRules rules {};                           ///< The language is not known, unless a test says so.
    std::set<std::string, std::less<>> doubtful {}; ///< Names that are found, but Uncertain.
    std::vector<std::string> asked {};              ///< The names that were looked up.
    NameWalk walk { MostSearchedInExpression };     ///< What each expression may take.
    std::string unfound {};                         ///< Why a name that is not there may be one after all.

    [[nodiscard]] std::expected<ExpressionResult, ExpressionError> evaluate(std::string_view text)
    {
        auto const tree = parseExpression(text);
        REQUIRE(tree.has_value());
        return evaluateExpression(
            *tree, [this](std::string_view name, NameWalk& /*walk*/) { return lookup(name); }, rules, walk);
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

void checkResults(std::span<ResultRow const> rows, SourceLanguage language = SourceLanguage::Unknown)
{
    auto frame = Frame {};
    frame.rules.language = language;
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

/// A value of a type of Rust, as `Box<&i32>`: @p value is what is at the end of it.
[[nodiscard]] Made rustValue(std::string_view type, std::string_view value)
{
    struct PointerRow
    {
        std::string_view prefix;
        std::string_view suffix;
        NumberRole role;
    };
    constexpr auto Pointers = std::to_array<PointerRow>({
        { .prefix = "&mut ", .suffix = "", .role = NumberRole::Reference },
        { .prefix = "&", .suffix = "", .role = NumberRole::Reference },
        { .prefix = "Box<", .suffix = ">", .role = NumberRole::Box },
    });
    auto roles = std::vector<NumberRole> {};
    // A reference to a `str` is no pointer: it has a length beside.
    while (type != "&str" && type != "Box<str>")
    {
        auto const row = std::ranges::find_if(
            Pointers, [&](PointerRow const& each) { return type.starts_with(each.prefix); });
        if (row == Pointers.end())
            break;
        roles.push_back(row->role);
        type.remove_prefix(row->prefix.size());
        type.remove_suffix(row->suffix.size());
    }
    auto const text = std::string { value };
    auto made = Made { .text = text };
    if (type == "i32")
        made.number = std::stoi(text);
    else if (type == "f32")
        made.number = std::stof(text);
    else if (type == "bool")
        made.number = text == "true";
    else if (type.starts_with('*'))
        made = pointer(std::stoull(text), { i(0) });
    else
        made.string = text;
    auto address = uint64_t { 0x1000 };
    for (auto const role: roles | std::views::reverse)
        made = pointer(address += 16, { made }, role);
    return made;
}

/// A type of Rust without a word on whether what it leads to can be changed.
[[nodiscard]] std::string withoutMut(std::string type)
{
    for (auto const& [word, instead]: { std::pair { "&mut ", "&" }, std::pair { "*mut ", "*const " } })
        if (type.starts_with(word))
            type.replace(0, std::string_view { word }.size(), instead);
    return type;
}

/// A number of the compiler's table, whose type is `u32` or alike.
[[nodiscard]] Number compiledNumber(std::string_view type, uint64_t bits)
{
    if (type == "bool")
        return bits != 0;
    if (type == "f32")
        return std::bit_cast<float>(static_cast<uint32_t>(bits));
    if (type == "f64")
        return std::bit_cast<double>(bits);
    if (type == "u32")
        return static_cast<uint32_t>(bits);
    if (type == "i64")
        return std::bit_cast<int64_t>(bits);
    if (type == "u64")
        return bits;
    if (type == "i8")
        return static_cast<int8_t>(bits);
    if (type == "u8")
        return static_cast<uint8_t>(bits);
    if (type == "u16")
        return static_cast<uint16_t>(bits);
    return static_cast<int32_t>(bits);
}

/// A number as an expression's result shows it.
[[nodiscard]] std::string textOfNumber(Number const& number)
{
    return std::visit(
        []<typename Type>(Type value) -> std::string {
            if constexpr (std::is_same_v<Type, Address>)
                return {};
            else
                return std::format("{}", value);
        },
        number);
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
                     { "full == -1", "true" },
                     { "0 - i < size", "false" },
                     { "1 << 31 < 0", "true" },
                     { "top == 0x7fffffff", "true" },
                     { "p[no].x", "3" },
                     { "numbers[yes]", "11" },
                 }),
                 SourceLanguage::C);
    checkErrors(std::to_array<ErrorRow>({
        { "top + 1 < 0", Code::Overflow, "top + 1", "it has 32 bits, write `ll` behind a number for 64" },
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
        { "numbers[-1]", "9" },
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

TEST_CASE("ExpressionEvaluator.aMemberIsFoundThroughTheReferencesOfRust")
{
    auto frame = Frame {};
    frame.rules.language = SourceLanguage::Rust;
    for (auto const& row: std::to_array<ResultRow>({
             { "point.x", "3" },
             { "tuple.0", "1" },
             { "tuple.1.0", "2" },
             { "p.x", "3" },
             { "boxed.x", "3" },
             { "boxed.x == 3 && (*boxed).y == -4", "true" },
             { "(**boxed).x", "3" },
             { "lent.1", "3" },
             // The nearest one, as in Rust.
             { "shadowing.x", "1" },
             { "shadowing.y", "-4" },
         }))
    {
        INFO("expression: " << row.text);
        CHECK(frame.textOf(row.text) == row.result);
    }
    for (auto const* const text: { "boxed.z", "endless.x" })
    {
        INFO("expression: " << text);
        auto const missing = frame.evaluate(text);
        REQUIRE_FALSE(missing.has_value());
        CHECK(missing.error().code == Code::UnknownMember);
    }

    // What is not certain on the way makes the member uncertain.
    auto const doubted = frame.evaluate("hidingDeeper.x");
    REQUIRE(doubted.has_value());
    CHECK(doubted->text() == "3");
    CHECK(doubted->doubt() == "`hidingDeeper.x` may be another one: a base cannot be read");

    // C and C++ follow one pointer.
    for (auto const language: { SourceLanguage::C, SourceLanguage::Unknown })
    {
        frame.rules.language = language;
        CHECK(frame.textOf("p.x") == "3");
        CHECK(frame.textOf("(*boxed).x") == "3");
        auto const refused = frame.evaluate("boxed.x");
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == Code::UnknownMember);
    }
}

TEST_CASE("ExpressionEvaluator.comparesStrings")
{
    checkResults(std::to_array<ResultRow>({
        { R"(name == "main")", "true" },
        { R"("main" == name)", "true" },
        { R"(wide16 == "ab")", "false" },
        { R"(wide16 == "a\x1bz")", "false" },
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

TEST_CASE("ExpressionEvaluator.comparesControlCharactersOfWideStrings")
{
    // Those of one byte a character are `\x1b` in text(), and wider ones `\u001b`. A `b` behind `\x1b` would
    // be a digit of it in C, so the parser asks for the other form.
    CHECK(Frame {}.textOf(R"(wide16 == "a\u{1b}b")") == "true");
    CHECK(Frame {}.textOf(R"(wide16 == "a\u{1b}\u{e4}")") == "false");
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
    CHECK(same("longest", 4080) == "false");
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
        // This is not -1.
        { "numbers[0xffffffffffffffff]", Code::UnknownElement, "numbers[0xffffffffffffffff]", "in `0x2000`" },
        { "vector[-1]", Code::UnknownElement, "vector[-1]", "in `size 2`" },
        { "null_[0]", Code::UnknownElement, "null_[0]", "in `0x0`" },
        { "partial[0]", Code::UnknownElement, "partial[0]", "stopped after too many steps" },
        { "*i", Code::NoPointer, "*i", "this is `3`" },
        { "*null_", Code::NoTarget, "null_", "`null_` is null" },
        { "*3", Code::NoPointer, "*3" },
        // It may be a pointer after all.
        { "*partial", Code::NoPointer, "*partial", "stopped after too many steps" },
        { "point + 1", Code::NoNumber, "point", "`{ x = 3, y = -4 }`" },
        { "1 < gone", Code::NoNumber, "gone", "`not available`" },
        { "-point", Code::NoNumber, "point", "`{ x = 3, y = -4 }`" },
        { "map[p]", Code::UnknownElement, "map[p]", "in `size 5`" },
        { "map[0xffffffffffffffff]", Code::UnknownElement, "map[0xffffffffffffffff]", "in `size 5`" },
        { "gone && i", Code::NoNumber, "gone", "`not available`" },
        { "i && gone", Code::NoNumber, "gone", "`not available`" },
        { "1 + i / (size - 3)", Code::DivisionByZero, "i / (size - 3)" },
        { "i << 64", Code::ShiftOutOfRange, "i << 64", "it has 32, write `ll` behind a number for 64" },
        { "p + 1", Code::PointerArithmetic, "p + 1", "an element is written `p[1]`" },
        { "p == -1", Code::NegativeAddress, "p == -1", "write it as `0xffffffff`" },
    }));
}

TEST_CASE("ExpressionEvaluator.refusesANotThatCAndRustReadDifferently")
{
    checkErrors(std::to_array<ErrorRow>({
        { "!i == 0", Code::MisplacedNot, "!i", "write `~i` for its bits, or `(i == 0)`" },
        { "0 == !(flags)",
          Code::MisplacedNot,
          "!(flags)",
          "write `~(flags)` for its bits, or `((flags) == 0)`" },
        { "!!i == yes", Code::MisplacedNot, "!!i", "write `(i != 0)`" },
        { "!!i == 1", Code::MisplacedNot, "!!i", "write `(i != 0)`" },
        { "!!!i == yes", Code::MisplacedNot, "!!!i", "write `(!i != 0)`" },
        { "flags & !4", Code::MisplacedNot, "!4", "write `~4` for its bits, or `(4 == 0)`" },
        { "i & (!point.x)",
          Code::MisplacedNot,
          "(!point.x)",
          "write `~point.x` for its bits, or `(point.x == 0)`" },
        { "!!(i & 4) + i", Code::MisplacedNot, "!!(i & 4)", "write `((i & 4) != 0)`" },
        { "~!i", Code::MisplacedNot, "!i", "write `~i` for its bits, or `(i == 0)`" },
        { "-!i", Code::MisplacedNot, "!i", "write `~i` for its bits, or `(i == 0)`" },
        { "*!i", Code::MisplacedNot, "!i", "write `~i` for its bits, or `(i == 0)`" },
        { "vector[!i]", Code::MisplacedNot, "!i", "write `~i` for its bits, or `(i == 0)`" },
        { "(!i)[0]", Code::MisplacedNot, "(!i)", "write `~i` for its bits, or `(i == 0)`" },
        { "(!i).b", Code::MisplacedNot, "(!i)", "write `~i` for its bits, or `(i == 0)`" },
        { "!null_ == yes", Code::MisplacedNot, "!null_", "write `~null_` for its bits, or `(null_ == 0)`" },
    }));
}

TEST_CASE("ExpressionEvaluator.countsALiteralBesideAFloatInBothWays")
{
    // Of the made-up floats ratio is 0.1, progress 0.7 and most f32::MAX, as they are written.
    checkErrors(std::to_array<ErrorRow>({
        { "ratio == 0.1", Code::LanguagesDiffer, "0.1", "write `0.1f`" },
        { "1e-1 != ratio", Code::LanguagesDiffer, "1e-1", "write `1e-1f`" },
        { "ratio <= (0.1)", Code::LanguagesDiffer, "(0.1)", "write `0.1f`" },
        { "-ratio == -0.1", Code::LanguagesDiffer, "0.1", "write `0.1f`" },
        { "progress * 100.0 >= 70.0", Code::LanguagesDiffer, "100.0", "write `100.0f`" },
        { "ratio * 2.0 == 0.2", Code::LanguagesDiffer, "2.0", "write `2.0f`" },
        { "ratio + 0.2 == 0.3", Code::LanguagesDiffer, "0.2", "write `0.2f`" },
        { "ratio == 0.05 + 0.05", Code::LanguagesDiffer, "0.05", "write `0.05f`" },
        { "most == 3.4028235e38", Code::LanguagesDiffer, "3.4028235e38", "write `3.4028235e38f`" },
        { "i == 3 && ratio == 0.1", Code::LanguagesDiffer, "0.1", "write `0.1f`" },
    }));
    checkResults(std::to_array<ResultRow>({
        // Both say the same here.
        { "ratio == 0.2", "false" },
        { "ratio < 0.2", "true" },
        { "half == 0.5", "true" },
        { "half * 100.0 == 50.0", "true" },
        { "half * 100.0", "50" },
        { "ratio == 0.1f", "true" },
        { "progress * 100.0f >= 70.0f", "true" },
        { "ratio == 1e300", "false" },
        { "most < 1e300", "true" },
        // Beside a double a literal is one in Rust, too.
        { "exact == 0.1", "true" },
        { "exact + 0.2 == 0.1 + 0.2", "true" },
        { "0.1 + 0.2 == 0.3", "false" },
        { "half == 0.5 && exact == 0.1", "true" },
        // One with a suffix is what it says.
        { "ratio == 0.1f64", "false" },
        { "ratio == exact", "false" },
        { "ratio == exact * 1.0", "false" },
        // Rust would not take a number for a truth, so this is C.
        { "ratio - 0.1 && i", "true" },
        { "!(ratio - 0.1)", "false" },
        { "ratio - 0.1", "1.4901161138336505e-09" },
        { "ratio / 1e-50 > 1", "true" },
    }));
}

TEST_CASE("ExpressionEvaluator.numbersFollowTheLanguageOfTheFrame")
{
    /// What an expression is in C, in Rust, and where the language is not known; or a part of the error.
    struct LanguageRow
    {
        std::string_view text;
        std::string_view inC;
        std::string_view inRust;
        std::string_view inEither;
    };
    constexpr auto Differ = std::string_view { "languages do not agree on this" };
    constexpr auto NoFit = std::string_view { "the types do not fit in Rust" };
    constexpr auto NotAsC = std::string_view { "read `!` of a number differently" };
    // byte is a u8 of 200, brim one of 255, and bit31 a u64 of 1 << 31.
    for (auto const& row: std::to_array<LanguageRow>({
             { "!byte == 55", "false", "true", NotAsC },
             { "~byte == 55", "false", "true", Differ },
             { "(~byte & 0xff) == 55", "true", "true", "true" },
             { "brim << 4 == 0xf0", "false", "true", Differ },
             { "brim + 1 == 256", "true", "too large for its type", "true" },
             { "brim + 1 == 0", "false", "too large for its type", "false" },
             { "brim + 1", "256", "too large for its type", "256" },
             { "bit31 == 1 << 31", "false", "true", Differ },
             { "bit31 == 1ull << 31", "true", "true", "true" },
             { "full == -1", "true", NoFit, "it is true in C and false by the values" },
             { "point.y < size", "false", NoFit, "it is false in C and true by the values" },
             { "!i == no", "true", NoFit, NotAsC },
             { "!!i + 1", "2", "4", NotAsC },
             { "~!i", "-1", "3", NotAsC },
             { "numbers[!i]", "10", "no such element", NotAsC },
             { "wideOne == 1", "true", "true", "true" },
             { "wideNegative < size", "true", "true", "true" },
             { "wideNegative < wideMost", "one side is negative", "one side is negative", "one side" },
             { "wideOne > -1", "one side is negative", NoFit, "one side is negative" },
             { "wideOne < wideMost", "true", "true", "true" },
             { "wideOne == 1.0", "true", NoFit, "true" },
             { "wideOne << 40 > 0", "128 bits can only", "128 bits can only", "128 bits can only" },
             { "wideOne < 1 << 63", "fewer bits", "column 11: integers of 128 bits", "fewer bits" },
             { "wideMost < !0", "false", "column 12: integers of 128 bits", NotAsC },
             { "2 - 1 == wideOne", "true", "column 1: integers of 128 bits", "true" },
             { "wideNegative == -1", "true", "true", "true" },
             { "1 + wideOne", "128 bits can only", "128 bits can only", "128 bits can only" },
             { "-wideOne", "128 bits can only", "128 bits can only", "128 bits can only" },
             { "!wideOne", "false", "128 bits can only", "false" },
             { "i - 5 < 0", "true", "true", "true" },
             { "i < size", "false", NoFit, "false" },
             { "flags & !4", "0", "2", NotAsC },
             { "progress * 100.0 >= 70.0", "false", "true", Differ },
             { "ratio == 0.1", "false", "true", Differ },
             { "progress * 100 >= 70", "true", NoFit, "true" },
             { "!yes", "false", "false", "false" },
             { "!i", "false", "-4", "false" },
             { "i && yes", "true", "only a `bool` is true or false", "true" },
             { "yes && i > 2", "true", "true", "true" },
             { "yes == no", "false", "false", "false" },
             { "1 << 31", "-2147483648", "-2147483648", "-2147483648" },
             { "3000000000", "3000000000", "the number is too large", "3000000000" },
             { "numbers[1]", "11", "11", "11" },
             { "numbers[1 + 1]", "12", "12", "12" },
             { R"(name == "main")", "true", "true", "true" },
             { "state == ns::State::Running", "true", "true", "true" },
             { "p == null", "false", "false", "false" },
         }))
    {
        INFO("expression: " << row.text);
        auto frame = Frame {};
        frame.rules.language = SourceLanguage::C;
        CHECK(frame.textOf(row.text).contains(row.inC));
        frame.rules.language = SourceLanguage::Rust;
        CHECK(frame.textOf(row.text).contains(row.inRust));
        frame.rules.language = SourceLanguage::Unknown;
        CHECK(frame.textOf(row.text).contains(row.inEither));
    }
    // In Rust a number is no condition, but may be looked at.
    auto frame = Frame {};
    frame.rules.language = SourceLanguage::Rust;
    auto const number = frame.evaluate("i");
    REQUIRE(number.has_value());
    CHECK(number->text() == "3");
    CHECK(number->holds().error() == "column 1: only a `bool` is true or false in Rust: write `(i != 0)`");
    CHECK(frame.evaluate("i != 0")->holds() == true);
}

TEST_CASE("ExpressionEvaluator.saysWhyAPointerCannotBeFollowed")
{
    auto frame = Frame {};
    constexpr auto Message = std::string_view { "the pointer cannot be followed" };
    for (auto const language: { SourceLanguage::Unknown, SourceLanguage::C, SourceLanguage::Rust })
    {
        frame.rules.language = language;
        for (auto const& row: std::to_array<ResultRow>({
                 { "dropped.x > 1", "`dropped` is not available" },
                 { "dropped->x", "`dropped` is not available" },
                 { "*dropped", "`dropped` is not available" },
                 { "outside.x", "`outside` is outside of the memory" },
                 { "null_.x", "`null_` is null" },
                 { "*null_", "`null_` is null" },
                 { "(*toDropped).x", "`(*toDropped)` is not available" },
             }))
        {
            INFO("expression: " << row.text);
            auto const result = frame.evaluate(row.text);
            REQUIRE_FALSE(result.has_value());
            CHECK(result.error().code == Code::NoTarget);
            CHECK(result.error().detail == row.result);
            CHECK(describe(result.error(), row.text).contains(Message));
        }
    }
    // Rust goes on to the one that breaks the way.
    CHECK(frame.evaluate("toDropped.x").error().detail == "`*toDropped` is not available");
    CHECK(frame.evaluate("toNull.x").error().detail == "`*toNull` is null");
    // What can be read and has none is a mistake in the name.
    CHECK(frame.evaluate("ref.z").error().code == Code::UnknownMember);
}

TEST_CASE("ExpressionEvaluator.whatAFormatterShowsAsAPointerIsNotComparedInRust")
{
    auto frame = Frame {};
    frame.rules.language = SourceLanguage::Rust;
    constexpr auto Message =
        std::string_view { "column 1: whether this compares by address or by value is not known: write " };
    for (auto const& row: std::to_array<ResultRow>({
             { "rc == sameRc", "`*rc == *sameRc`" },
             { "rc != rc", "`*rc != *rc`" },
             { "rc == 3", "`*rc == 3`" },
             { "ref < rc", "`*ref < *rc`" },
             { "refToRc == refToRc", "`**refToRc == **refToRc`" },
             { "raw == rc", "`raw == *rc`" },
             { "rc + 1", "`*rc`" },
         }))
    {
        INFO("expression: " << row.text);
        CHECK(frame.textOf(row.text) == std::format("{}{}", Message, row.result));
    }
    CHECK(frame.textOf("*rc == *sameRc && **refToRc == 3") == "true");
    // As the operator of a `shared_ptr` does.
    frame.rules.language = SourceLanguage::C;
    CHECK(frame.textOf("rc == rc && rc != sameRc && rc != null") == "true");
}

TEST_CASE("ExpressionEvaluator.referencesOfRustAreComparedByWhatTheyLeadTo")
{
    auto frame = Frame {};
    frame.rules.language = SourceLanguage::Rust;
    for (auto const& row: std::to_array<ResultRow>({
             { "ref == ref && refs == refs && owned >= owned", "true" },
             { "*ref == 3 && **refs == i", "true" },
             { "ref == 3", "column 1: in Rust a reference is not what it leads to: write `*ref`" },
             { "3 == refs", "column 6: in Rust a reference is not what it leads to: write `**refs`" },
             { "refs == ref", "column 1: in Rust a reference is not what it leads to: write `*refs`" },
             { "ref + 1", "column 1: in Rust a reference is not what it leads to: write `*ref`" },
             { "yes && truthful",
               "column 8: in Rust a reference is not what it leads to: write `*truthful`" },
             { "ref == owned", "column 1: the types do not fit in Rust: a `Box` and a reference" },
             // A structure, and what cannot be read.
             { "boxed == boxed", "column 1: this is no number: `{ x = 3, y = -4 }`" },
             { "lost == ref", "column 1: this is no number: `not available`" },
             { "ref == refToLost", "column 8: this is no number: `not available`" },
             { "endless == endless", "column 1: this is no number: `0x10`" },
             { "unstated == unstated",
               "column 1: the debug information does not tell whether this is a reference" },
             { "raw == raw && raw != p", "true" },
             { "raw == ref", "true" },
             { "ref == raw", "column 1: the types do not fit in Rust: one side alone is a raw pointer" },
             // Strings.
             { "name == name", "true" },
             { "name != quote", "true" },
             { "cut == cutToo", "column 1: the string is too long to compare" },
             // Either may go on as the other.
             { "cut == abcd", "column 1: the string is too long to compare" },
             { "abcd != cut", "column 1: the string is too long to compare" },
             { "cut == abd", "false" },
             { "abd == cut", "false" },
             { "fleeting == abd", "column 1: this cannot be compared with a string" },
             { "abd == fleeting", "column 8: this cannot be compared with a string" },
             { "ref == lost", "column 8: this is no number: `not available`" },
             { "name < quote",
               "column 1: a string can only be compared by `==` and `!=`, or be a key in `[]`" },
         }))
    {
        INFO("expression: " << row.text);
        CHECK(frame.textOf(row.text) == row.result);
    }
    CHECK(frame.evaluate("refDoubted == ref")->doubt() == "`refDoubted` may be another one: there are two");
    CHECK(frame.evaluate("ref")->holds().error()
          == "column 1: in Rust a reference is not what it leads to: write `*ref`");
    // An address is one in C, also where the debug information says more.
    frame.rules.language = SourceLanguage::C;
    CHECK(frame.textOf("ref == 0x3200 && ref != refs && unstated") == "true");
}

TEST_CASE("ExpressionEvaluator.agreesWithRustOnReferences")
{
    auto file = std::ifstream { ISOLINE_SOURCE_DIR "/src/isoline/symbols/testing/RustReferences.txt" };
    REQUIRE(file.is_open());
    auto known = std::map<std::string, std::pair<std::string, Made>, std::less<>> {};
    auto compared = 0;
    for (auto line = std::string {}; std::getline(file, line);)
    {
        if (line.starts_with('#'))
            continue;
        auto stream = std::istringstream { line };
        auto expected = std::string {};
        std::getline(stream, expected, '|');
        if (expected == "let")
        {
            auto type = std::string {};
            auto value = std::string {};
            auto name = std::string {};
            std::getline(stream, type, '|');
            std::getline(stream, value, '|');
            std::getline(stream, name);
            known.emplace(name, std::pair { type, rustValue(type, value) });
            continue;
        }
        auto text = std::string {};
        std::getline(stream, text);
        INFO(line);
        auto const tree = parseExpression(text);
        REQUIRE(tree.has_value());
        auto const result =
            evaluateExpression(*tree,
                               [&known](std::string_view name, NameWalk& /*walk*/) {
                                   auto const found = known.find(name);
                                   // An enumerator of the name of a string is asked for, too.
                                   if (found == known.end())
                                       return Lookup {};
                                   return Lookup { .value = Value { std::make_shared<MadeValue>(
                                                       std::string { name }, found->second.second) } };
                               },
                               { .language = SourceLanguage::Rust });
        INFO((result ? result->text() : describe(result.error(), text)));
        ++compared;
        auto const space = text.find(' ');
        auto const typeOf = [&](std::string const& side) {
            auto const found = known.find(side);
            return found != known.end() ? found->second.first : std::string {};
        };
        auto const left = typeOf(text.substr(0, space));
        auto const right = typeOf(text.substr(text.rfind(' ') + 1));
        auto const isString = [](std::string_view type) {
            return type.empty() || type.contains("str") || type.contains("String");
        };
        if (expected != "refused")
        {
            // Strings have no order here.
            auto const isOrder = text.contains('<') || text.contains('>');
            if (isOrder && isString(left) && isString(right))
                CHECK_FALSE(result.has_value());
            // Beside `<`, though not beside `==`, rustc follows what stands on the right by itself. Here the
            // hint says how to write it for all.
            else if (isOrder && !result.has_value())
            {
                CHECK((result.error().code == Code::Reference || result.error().code == Code::MixedTypes));
                CHECK(withoutMut(left) != withoutMut(right));
            }
            else
            {
                REQUIRE(result.has_value());
                CHECK(result->text() == expected);
            }
        }
        else if (result.has_value())
        {
            // What rustc refuses and yet can mean one thing only: strings through any references, one side
            // that can be changed, and an address beside a number or a reference.
            auto const isOneThing = (isString(left) && isString(right))
                                    || withoutMut(left) == withoutMut(right) || left.starts_with('*')
                                    || right.starts_with('*');
            CHECK(isOneThing);
        }
    }
    CHECK(compared > 3000);
}

TEST_CASE("ExpressionEvaluator.aNameOfTheGlobalScope")
{
    auto frame = Frame {};
    for (auto const language: { SourceLanguage::Unknown, SourceLanguage::C })
    {
        frame.rules.language = language;
        CHECK(frame.textOf("i == 3 && ::i == 103 && ::ns::deep == 104") == "true");
        CHECK(frame.textOf("::point") == "column 1: no such name was found");
    }
    frame.rules.language = SourceLanguage::Rust;
    CHECK(frame.textOf("i == ::i") == "column 6: no such name was found: write `crate::i`");
    CHECK(frame.textOf("::ns::deep") == "column 1: no such name was found");
    CHECK(frame.textOf("crate::i") == "105");
}

TEST_CASE("ExpressionEvaluator.readsAValueOnce")
{
    auto frame = Frame {};
    // It is true when it decides, and 0 if it is read again.
    CHECK(frame.textOf("flip && yes") == "true");
    CHECK(frame.textOf("flip || no") == "true");
    CHECK(frame.textOf("!yes || flip") == "true");
    CHECK(frame.textOf("!truth == no") == "true");
    CHECK(frame.evaluate("flip")->holds() == true);
}

TEST_CASE("ExpressionEvaluator.comparesEnumeratorsByName")
{
    checkResults(std::to_array<ResultRow>({
        { "state == \"Running\"", "true" },
        { "state == \"State::Running\"", "true" },
        { "state == \"ns::State::Running\"", "true" },
        { "state == \"Stopped\"", "false" },
        { "state != \"State::Stopped\"", "true" },
        { "constant == \"Running\"", "false" },
        // A number that is no enumerator is not this one either.
        { "odd == \"Running\"", "false" },
        { "idle == \"_Idle\"", "true" },
        { "idle == \"ns::State::Running\"", "false" },
    }));
    checkErrors(std::to_array<ErrorRow>({
        { "state == \"Runing\"", Code::UnknownEnumerator, "state", "in `ns::State`" },
        { "\"State::Runing\" != state", Code::UnknownEnumerator, "state", "in `ns::State`" },
        { "yes == \"yes\"", Code::UnknownEnumerator, "yes", "in `Made`" },
        { "summary == \"k\"", Code::NoString, "summary", R"(`"k": "v"`)" },
    }));
    // There may be an enumerator of the name that was not found.
    auto frame = Frame {};
    frame.unfound = "stopped after too many steps";
    auto const unsure = frame.evaluate("state == \"Runing\"");
    REQUIRE_FALSE(unsure.has_value());
    CHECK(unsure.error().code == Code::UnknownEnumerator);
    CHECK(unsure.error().detail == "in `ns::State`, stopped after too many steps");
}

TEST_CASE("ExpressionEvaluator.addressesDecideHowWideALongIs")
{
    auto frame = Frame {};
    CHECK(frame.textOf("full + 1ul == 0") == "true");
    CHECK(frame.textOf("full + 1usize") == "0");
    frame.rules.addressBits = 64;
    CHECK(frame.textOf("full + 1ul == 0") == "false");
    CHECK(frame.textOf("full + 1usize") == "4294967296");
}

TEST_CASE("ExpressionEvaluator.agreesWithTheCompiler")
{
    // Written by scripts/make-compiled-expressions.py, which says what the columns are.
    auto file = std::ifstream { ISOLINE_SOURCE_DIR "/src/isoline/symbols/testing/CompiledExpressions.txt" };
    REQUIRE(file.is_open());
    auto known = std::map<std::string, Number, std::less<>> {};
    auto compared = 0;
    for (auto line = std::string {}; std::getline(file, line);)
    {
        if (line.starts_with('#'))
            continue;
        auto fields = std::array<std::string, 4> {};
        auto stream = std::istringstream { line };
        for (auto& field: fields | std::views::take(3))
            std::getline(stream, field, '|');
        std::getline(stream, fields[3]);
        auto const& [width, type, bits, text] = fields;
        auto const isBeyond = bits == "overflow";
        auto const number = compiledNumber(type, isBeyond ? 0 : std::stoull(bits, nullptr, 16));
        if (width == "let")
        {
            known.emplace(text, number);
            continue;
        }
        auto const tree = parseExpression(text);
        INFO(line);
        REQUIRE(tree.has_value());
        for (auto const addressBits: { 32U, 64U })
        {
            if (width != "*" && width != std::to_string(addressBits))
                continue;
            auto const result = evaluateExpression(
                *tree,
                [&known](std::string_view name, NameWalk& /*walk*/) {
                    auto const found = known.find(name);
                    REQUIRE(found != known.end());
                    return Lookup { .value = Value { std::make_shared<MadeValue>(
                                        std::string { name }, Made { .number = found->second }) } };
                },
                { .language = SourceLanguage::C, .addressBits = addressBits });
            REQUIRE(result.has_value() == !isBeyond);
            if (isBeyond)
                CHECK(result.error().code == Code::Overflow);
            else
                CHECK(result->text() == textOfNumber(number));
            ++compared;
        }
    }
    CHECK(compared > 5000);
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

    // Members, pointers and elements that may be others than those that were found.
    auto const doubted = [&](std::string_view text, std::string_view part) {
        INFO("expression: " << text);
        CHECK(holds(text) == std::format("`{}` may be another one: there are two", part));
        CHECK(frame.evaluate(text)->doubt() == holds(text));
    };
    doubted("twins.x == 1", "twins.x");
    doubted("*twins == 8", "*twins");
    doubted("twins[9] == 4", "twins[9]");
    doubted("1 + twins.x > 5 || i", "twins.x");
    // The pointer has a member that was not found, or it is not known what it leads to.
    CHECK(holds("hiding.y == 2") == "`hiding.y` may be another one: a base cannot be read");
    CHECK(holds("tupleOfTwo.0 == 1") == "`tupleOfTwo.0` may be another one: a base cannot be read");
    CHECK(holds("keyed[state] == 5") == "`keyed[state]` may be another one: stopped after too many steps");

    frame.unfound = "only a part was searched";
    CHECK(frame.textOf("other == 1") == "column 1: no such name was found: only a part was searched");
}

namespace
{

/// A value with a thousand children, which counts those that are looked at.
class Wide final: public IValue
{
  public:
    static constexpr auto Children = uint64_t { 1000 };

    explicit Wide(uint64_t& seen) noexcept: _seen { &seen } {}

    [[nodiscard]] std::string name() const override { return "wide"; }
    [[nodiscard]] std::string typeName() const override { return "Wide"; }
    [[nodiscard]] std::string text() override { return "size 1000"; }
    [[nodiscard]] ChildCount childCount() override { return Children; }
    [[nodiscard]] isoline::symbols::Children children(uint64_t first, uint32_t count) override
    {
        auto page = isoline::symbols::Children {};
        for (auto const index: std::views::iota(first, std::min(first + count, Children)))
            page.values.emplace_back(
                std::make_shared<MadeValue>(std::format("c{}", index), Made { .number = int32_t { 7 } }));
        *_seen += page.values.size();
        page.end = first + count < Children ? WalkEnd::PageFull : WalkEnd::Complete;
        return page;
    }
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view /*text*/) override
    {
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable } };
    }
    [[nodiscard]] std::optional<Value> raw() override { return std::nullopt; }

  private:
    uint64_t* _seen;
};

} // namespace

TEST_CASE("ExpressionEvaluator.allNamesOfAnExpressionShareWhatTheirWalksMayTake")
{
    auto seen = uint64_t { 0 };
    auto const evaluated = [&seen](std::string_view text, NameWalk walk) {
        auto const tree = parseExpression(text);
        REQUIRE(tree.has_value());
        seen = 0;
        auto const lookup = [&seen](std::string_view /*name*/, NameWalk& /*walk*/) {
            return Lookup { .value = Value { std::make_shared<Wide>(seen) } };
        };
        auto const result = evaluateExpression(*tree, lookup, {}, std::move(walk));
        return result ? result->text() : describe(result.error(), text);
    };
    // The first one is found in each walk, and 900 in the last of its pages.
    CHECK(evaluated("w.c0 + w.c899", NameWalk { 1000 }) == "14");
    CHECK(seen == 1000);
    // What was not looked at is not said to be missing.
    CHECK(evaluated("w.c0 + w.c899", NameWalk { 950 })
          == "column 8: no such member was found: in `Wide`, no more than 950 values are looked at for all "
             "names together");
    CHECK(seen == 950);
    CHECK(evaluated("w.none", NameWalk { 5000 }) == "column 1: no such member was found: in `Wide`");

    // Hundreds of walks fit in an expression. In pairs of pairs they are not too deep.
    auto longest = std::string { "w.c999" };
    for ([[maybe_unused]] auto const time: std::views::iota(0, 8))
        longest = std::format("({0}+{0})", longest);
    CHECK(evaluated(longest, NameWalk { MostSearchedInExpression }).contains("values are looked at"));
    CHECK(seen == MostSearchedInExpression);

    // It ends in the middle of a walk once nobody waits for it, and with nothing to walk over, too.
    auto asked = 0;
    auto const isGivenUp = [&asked] {
        ++asked;
        return asked > 4;
    };
    auto const givenUp = evaluated("w.none", NameWalk { 5000, isGivenUp });
    CHECK(givenUp.ends_with("the evaluation was given up"));
    CHECK(seen == 200);
    CHECK(
        evaluated("1 + 2", NameWalk { 5000, [] { return true; } }).ends_with("the evaluation was given up"));
}

TEST_CASE("ExpressionEvaluator.theDeepestExpression")
{
    auto frame = Frame {};
    auto chain = std::string { "i" };
    for ([[maybe_unused]] auto const time: std::views::iota(1U, MaxExpressionDepth))
        chain.append("+i");
    CHECK(frame.textOf(chain) == std::format("{}", 3 * MaxExpressionDepth));
}
