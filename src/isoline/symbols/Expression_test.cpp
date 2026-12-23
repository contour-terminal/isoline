// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>
#include <isoline/symbols/detail/ExpressionParser.hpp>
#include <isoline/symbols/detail/ExpressionTokens.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>
#include <isoline/symbols/testing/ExpressionText.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::detail;
using Code = ExpressionErrorCode;

namespace
{

/// How @p text is read, with parentheses around every operation; or what is wrong with it.
[[nodiscard]] std::string readingOf(std::string_view text)
{
    auto const tree = parseExpression(text);
    return tree ? isoline::symbols::testing::grouped(*tree) : describe(tree.error(), text);
}

/// A text and how it is read.
struct ReadingRow
{
    std::string_view text;
    std::string_view reading;
};

void checkReadings(std::span<ReadingRow const> rows)
{
    for (auto const& row: rows)
    {
        INFO("expression: " << row.text);
        CHECK(readingOf(row.text) == row.reading);
    }
}

/// A text that is refused: why, and the part of it that the error is about.
struct RefusalRow
{
    std::string_view text;
    Code code;
    std::string_view part;
    std::string_view detail {};
};

void checkRefusals(std::span<RefusalRow const> rows)
{
    for (auto const& row: rows)
    {
        INFO("expression: " << row.text);
        auto const tree = parseExpression(row.text);
        REQUIRE_FALSE(tree.has_value());
        auto const& error = tree.error();
        INFO("error: " << describe(error, row.text));
        CHECK(error.code == row.code);
        CHECK(row.text.substr(error.offset, error.length) == row.part);
        CHECK(error.detail == row.detail);
    }
}

[[nodiscard]] std::string repeated(std::string_view text, std::size_t count)
{
    auto result = std::string {};
    for ([[maybe_unused]] auto const time: std::views::iota(std::size_t { 0 }, count))
        result.append(text);
    return result;
}

/// How tightly an infix operator binds in C (C17, 6.5.5 to 6.5.14) and in Rust (its reference, "Expression
/// precedence"), written apart from OperatorTable. The higher, the tighter; both group to the left.
struct LanguageRow
{
    std::string_view text;
    int inC;
    int inRust;
};

constexpr auto Languages = std::to_array<LanguageRow>({
    { .text = "*", .inC = 10, .inRust = 10 },
    { .text = "/", .inC = 10, .inRust = 10 },
    { .text = "%", .inC = 10, .inRust = 10 },
    { .text = "+", .inC = 9, .inRust = 9 },
    { .text = "-", .inC = 9, .inRust = 9 },
    { .text = "<<", .inC = 8, .inRust = 8 },
    { .text = ">>", .inC = 8, .inRust = 8 },
    { .text = "<", .inC = 7, .inRust = 3 },
    { .text = "<=", .inC = 7, .inRust = 3 },
    { .text = ">", .inC = 7, .inRust = 3 },
    { .text = ">=", .inC = 7, .inRust = 3 },
    { .text = "==", .inC = 6, .inRust = 3 },
    { .text = "!=", .inC = 6, .inRust = 3 },
    { .text = "&", .inC = 5, .inRust = 7 },
    { .text = "^", .inC = 4, .inRust = 6 },
    { .text = "|", .inC = 3, .inRust = 5 },
    { .text = "&&", .inC = 2, .inRust = 2 },
    { .text = "||", .inC = 1, .inRust = 1 },
});

[[nodiscard]] bool isComparison(LanguageRow const& row)
{
    return row.inRust == 3;
}

} // namespace

TEST_CASE("Expression.everyPairOfOperatorsIsReadAsInCAndRustOrRefused")
{
    auto const infix = std::ranges::count(OperatorTable, OperatorForm::Infix, &OperatorRow::form);
    REQUIRE(static_cast<std::size_t>(infix) == Languages.size());
    auto refused = 0;
    for (auto const& first: Languages)
        for (auto const& second: Languages)
        {
            auto const text = std::format("a {} b {} c", first.text, second.text);
            INFO("expression: " << text);
            auto const left = std::format("((a {} b) {} c)", first.text, second.text);
            auto const right = std::format("(a {} (b {} c))", first.text, second.text);
            auto const& inC = first.inC >= second.inC ? left : right;
            auto const& inRust = first.inRust >= second.inRust ? left : right;
            auto const tree = parseExpression(text);
            if (isComparison(first) && isComparison(second))
            {
                REQUIRE_FALSE(tree.has_value());
                auto const looksLikeTemplate = first.text == "<" && second.text.starts_with('>');
                CHECK(tree.error().code
                      == (looksLikeTemplate ? Code::TemplateArguments : Code::ChainedComparison));
            }
            else if (inC != inRust)
            {
                ++refused;
                REQUIRE_FALSE(tree.has_value());
                CHECK(tree.error().code == Code::MixedBitwise);
                // Both ways out are read as they say.
                auto const parts = tree.error().detail;
                auto const middle = parts.find("` or `");
                REQUIRE(middle != std::string::npos);
                CHECK(readingOf(parts.substr(1, middle - 1)) == inRust);
                CHECK(readingOf(parts.substr(middle + 6, parts.size() - middle - 7)) == inC);
            }
            else
                CHECK(readingOf(text) == inC);
        }
    // Three bitwise operators beside six comparisons, on either side.
    CHECK(refused == 36);
}

TEST_CASE("Expression.prefixOperatorsBindTighterThanInfixOnes")
{
    auto prefixes = OperatorTable | std::views::filter([](OperatorRow const& row) {
                        return row.form == OperatorForm::Prefix;
                    });
    CHECK(std::ranges::distance(prefixes) == 4);
    for (auto const& prefix: prefixes)
    {
        for (auto const& infix: Languages)
        {
            // `!` is refused beside most of them.
            if (prefix.op == Operator::Not && !isComparison(infix) && infix.inC > 2)
                continue;
            auto const before = std::format("{} a {} b", prefix.text, infix.text);
            INFO("expression: " << before);
            CHECK(readingOf(before) == std::format("(({} a) {} b)", prefix.text, infix.text));
            auto const behind = std::format("a {} {} b {} c", infix.text, prefix.text, infix.text);
            if (!isComparison(infix))
                CHECK(readingOf(behind)
                      == std::format("((a {} ({} b)) {} c)", infix.text, prefix.text, infix.text));
        }
        for (auto const postfix: { ".b", "->b", "[b]" })
        {
            auto const text = std::format("{} a{}", prefix.text, postfix);
            INFO("expression: " << text);
            CHECK(readingOf(text) == std::format("({} (a{}))", prefix.text, postfix));
        }
    }
}

TEST_CASE("Expression.needsLittleStack")
{
    constexpr auto StackBytes = std::size_t { 128 } * 1024;
    // Every level of precedence waits for a value in each of the brackets.
    auto const nested = repeated("(a||a&&a==a+a*", MaxExpressionDepth);
    auto const texts = std::to_array<std::string>({
        repeated("(a||a&&a==a|a^a&a<<a+a*", MaxExpressionDepth) + "a",
        nested + "a" + repeated(")", MaxExpressionDepth),
        repeated("a[", MaxExpressionDepth - 1) + "a" + repeated("]", MaxExpressionDepth - 1),
        repeated("-(", MaxExpressionBytes / 2),
    });
    auto codes = std::vector<std::optional<Code>> {};
    auto const ran = isoline::runtime::testing::runOnSmallStack(StackBytes, [&] {
        for (auto const& text: texts)
        {
            auto const tree = parseExpression(text);
            codes.push_back(tree ? std::nullopt : std::optional { tree.error().code });
        }
    });
    REQUIRE(ran.has_value());
    CHECK(codes
          == std::vector<std::optional<Code>> {
              Code::MixedBitwise, Code::TooDeep, std::nullopt, Code::TooDeep });
}

TEST_CASE("Expression.readsWhatPeopleWrite")
{
    checkReadings(std::to_array<ReadingRow>({
        { "a.b[3] > 5 && *p == 2", "((((a.b)[3]) > 5) && ((* p) == 2))" },
        { "i", "i" },
        { " \t\r\n i \n", "i" },
        { "this->x", "(this->x)" },
        { "(*it).y", "((* it).y)" },
        { "*it.y", "(* (it.y))" },
        { "**p", "(* (* p))" },
        { "a**b", "(a * (* b))" },
        { "a.b->c.d", "(((a.b)->c).d)" },
        { "argv[1][0] == 'x'", "(((argv[1])[0]) == 120)" },
        { "m[\"key\"].size > 0", "(((m[\"key\"]).size) > 0)" },
        { "m[(\"key\")]", "(m[\"key\"])" },
        { "name == \"main\"", "(name == \"main\")" },
        { "\"main\" != name", "(\"main\" != name)" },
        { "state == ns::State::Running", "(state == ns::State::Running)" },
        { "(flags & 4) == 0", "((flags & 4) == 0)" },
        { "flags & (4 == 0)", "(flags & (4 == 0))" },
        { "(a < b) == (c < d)", "((a < b) == (c < d))" },
        { "(a < b) < c", "((a < b) < c)" },
        { "!a && !b", "((! a) && (! b))" },
        { "!!a", "(! (! a))" },
        { "-a.b", "(- (a.b))" },
        { "a - -b", "(a - (- b))" },
        { "a-1", "(a - 1)" },
        { "a>-1", "(a > (- 1))" },
        { "a->b>-1", "((a->b) > (- 1))" },
        { "~a & 0xff", "((~ a) & 255)" },
        { "(a) - b", "(a - b)" },
        { "(a) * b", "(a * b)" },
        { "(a) & b", "(a & b)" },
        { "((a))", "a" },
        { "true || false", "(true || false)" },
        { "p != NULL", "(p != 0)" },
        { "p == null || p == nullptr", "((p == 0) || (p == 0))" },
        { "a.true", "(a.true)" },
        // A tuple's members, of which none is a number with a fraction.
        { "t.0", "(t.0)" },
        { "t.0.1", "((t.0).1)" },
        { "t.0.1.x[2].10 == 0.1", "((((((t.0).1).x)[2]).10) == 0.1)" },
        { "(*t).0.1 + 1.5", "((((* t).0).1) + 1.5)" },
        { "t . 0 . 1", "((t.0).1)" },
        { "t.0->x", "((t.0)->x)" },
        { "f.0 .5", "((f.0).5)" },
        // Only values know that a number has no members.
        { "9 .x", "((9).x)" },
        { "0.5 . 1", "((0.5).1)" },
        { "a.sizeof", "(a.sizeof)" },
        { "a.Base::x", "(a.Base::x)" },
        { "truex", "truex" },
        { "stra\u00dfe == 1", "(stra\u00dfe == 1)" },
        // Words that only explain errors are names of variables too.
        { "and + or + as + not + unsigned", "((((and + or) + as) + not) + unsigned)" },
    }));
}

TEST_CASE("Expression.readsNumbers")
{
    checkReadings(std::to_array<ReadingRow>({
        { "0", "0" },
        { "1'000_000", "1000000" },
        { "0xFf", "255" },
        { "0XfF", "255" },
        { "0x1f32", "7986" },
        { "0xe+1", "(14 + 1)" },
        { "0o17", "15" },
        { "0b1010'0101", "165" },
        { "0B11", "3" },
        { "5u", "5u" },
        { "5uLL", "5ull" },
        { "5LLU", "5ull" },
        { "5LL", "5ll" },
        // As wide as an address.
        { "5l", "0x5l" },
        { "5UL", "0x5ul" },
        { "5Lu", "0x5ul" },
        { "5usize", "0x5ul" },
        { "5isize", "0x5l" },
        { "5u8", "5" },
        { "5u16", "5" },
        { "5u32", "5u" },
        { "5u64", "5ull" },
        { "5i8", "5" },
        { "5i16", "5" },
        { "5i64", "5ll" },
        { "5i32", "5" },
        { "0b1u8", "1" },
        // The first of C's types that holds it.
        { "2147483647", "2147483647" },
        { "2147483648", "2147483648ll" },
        { "4294967295u", "4294967295u" },
        { "4294967296u", "4294967296ull" },
        { "0x80000000", "2147483648u" },
        { "0xffffffff", "4294967295u" },
        { "0x100000000", "4294967296ll" },
        { "9223372036854775807", "9223372036854775807ll" },
        { "9223372036854775808", "9223372036854775808ull" },
        { "0xffffffffffffffff", "18446744073709551615ull" },
        { "-9223372036854775808", "(-9223372036854775808)" },
        { "-(9223372036854775808)", "(-9223372036854775808)" },
        { "- -9223372036854775808", "(- (-9223372036854775808))" },
        { "-9223372036854775808u", "(- 9223372036854775808ull)" },
        { "9223372036854775808 - -1", "(9223372036854775808ull - (- 1))" },
        { "1.5", "1.5" },
        { "0.25", "0.25" },
        { "1'0.2_5", "10.25" },
        { "1e3", "1000.0" },
        { "1E+3", "1000.0" },
        { "25e-2", "0.25" },
        { "1.5f", "1.5" },
        { "1.5F", "1.5" },
        { "1e2f64", "100.0" },
        { "0.1", "0.1" },
        // The nearest float, which is what a variable of that type holds.
        { "0.1f", "0.10000000149011612" },
        { "0.1f32", "0.10000000149011612" },
        // FLT_MAX and f32::MAX, as they are written; and a little more, which rounds to them.
        { "3.40282347e+38F", "3.4028234663852886e+38" },
        { "3.4028235e38f32", "3.4028234663852886e+38" },
        { "3.40282355e38f", "3.4028234663852886e+38" },
    }));
}

TEST_CASE("Expression.integersHaveATypeOfC")
{
    using enum IntegerType;
    struct TypeRow
    {
        std::string_view text;
        IntegerType type;
        IntegerType wideType; ///< Where an address has 64 bits.
    };
    for (auto const& row: std::to_array<TypeRow>({
             { "0", Signed32, Signed32 },
             { "2147483647", Signed32, Signed32 },
             { "2147483648", Signed64, Signed64 },
             { "4294967295", Signed64, Signed64 },
             { "0x7fffffff", Signed32, Signed32 },
             { "0x80000000", Unsigned32, Unsigned32 },
             { "0o40000000000", Signed64, Signed64 },
             { "0x8000000000000000", Unsigned64, Unsigned64 },
             { "9223372036854775808", Unsigned64, Unsigned64 },
             { "-9223372036854775808", Signed64, Signed64 },
             { "4294967295u", Unsigned32, Unsigned32 },
             { "4294967296u", Unsigned64, Unsigned64 },
             { "1l", Signed32, Signed64 },
             { "2147483648l", Signed64, Signed64 },
             { "0x80000000l", Unsigned32, Signed64 },
             { "1ul", Unsigned32, Unsigned64 },
             { "4294967296ul", Unsigned64, Unsigned64 },
             { "1usize", Unsigned32, Unsigned64 },
             { "1isize", Signed32, Signed64 },
             { "1ll", Signed64, Signed64 },
             { "0x8000000000000000ll", Unsigned64, Unsigned64 },
             { "1ull", Unsigned64, Unsigned64 },
             { "1u16", Signed32, Signed32 },
             { "1u32", Unsigned32, Unsigned32 },
             { "'a'", Signed32, Signed32 },
             { "NULL", Signed32, Signed32 },
         }))
    {
        INFO("expression: " << row.text);
        auto const tree = parseExpression(row.text);
        REQUIRE(tree.has_value());
        auto const* const integer = std::get_if<IntegerNode>(&tree->nodes.back().content);
        REQUIRE(integer != nullptr);
        CHECK(integer->type == row.type);
        CHECK(integer->wideType == row.wideType);
    }
}

TEST_CASE("Expression.readsCharactersAndStrings")
{
    checkReadings(std::to_array<ReadingRow>({
        { "'A'", "65" },
        { "'\"'", "34" },
        { "'\u00e9'", "233" },
        { "'\U0001f418'", "128024" },
        { R"('\n')", "10" },
        { R"('\t')", "9" },
        { R"('\r')", "13" },
        { R"('\0')", "0" },
        { R"('\\')", "92" },
        { R"('\'')", "39" },
        { R"('\"')", "34" },
        { R"('\x7F')", "127" },
        { R"('\u{e9}')", "233" },
        { R"('\u{10FFFF}')", "1114111" },
        { R"(a == "")", R"((a == ""))" },
        { R"(a == "it's \"\\\x41\u{e9}")", "(a == \"it's \\\"\\\\A\u00e9\")" },
        { "a == \"\u00e9\"", "(a == \"\u00e9\")" },
        { R"(a == "\x1b[0m\x41g")", "(a == \"\x1b[0mAg\")" },
        { R"(a == "} ] ) // =")", R"((a == "} ] ) // ="))" },
    }));
    auto const tree = parseExpression(R"(a == "x\0y")");
    REQUIRE(tree.has_value());
    auto const* const string = std::get_if<StringNode>(&tree->nodes[1].content);
    REQUIRE(string != nullptr);
    CHECK(string->value == std::string { "x\0y", 3 });
}

TEST_CASE("Expression.bitwiseBesideAComparisonNamesBothReadings")
{
    checkRefusals(std::to_array<RefusalRow>({
        { "flags & 4 == 0", Code::MixedBitwise, "flags & 4", "`(flags & 4) == 0` or `flags & (4 == 0)`" },
        { "x == y | z", Code::MixedBitwise, "y | z", "`x == (y | z)` or `(x == y) | z`" },
        { "a|b&c<d^e|f", Code::MixedBitwise, "a|b&c", "`(a|b&c)<(d^e|f)` or `a|b&(c<d)^e|f`" },
        { "a + b & c != d", Code::MixedBitwise, "a + b & c", "`(a + b & c) != d` or `a + b & (c != d)`" },
        { "(a | b) & c == d",
          Code::MixedBitwise,
          "(a | b) & c",
          "`((a | b) & c) == d` or `(a | b) & (c == d)`" },
        { "q || a & 1\t== 0", Code::MixedBitwise, "a & 1", "`(a & 1) == 0` or `a & (1 == 0)`" },
    }));
}

TEST_CASE("Expression.refusesByName")
{
    checkRefusals(std::to_array<RefusalRow>({
        { "a = 3", Code::Assignment, "=", "`==` compares" },
        { "a += 3", Code::Assignment, "+=" },
        { "a >>= 3", Code::Assignment, ">>=" },
        { "a++", Code::Increment, "++" },
        { "--a", Code::Increment, "--", "for two signs write `- -`" },
        { "a ? b : c", Code::Conditional, "?" },
        { "a, b", Code::Comma, "," },
        { "f(x)", Code::Call, "f" },
        { "1 + v.size() > 3", Code::Call, "v.size" },
        { "(*f)(x)", Code::Call, "(*f)" },
        { "f[0](x)", Code::Call, "f[0]" },
        { "(int)x", Code::Cast, "(int)" },
        { "(int)3", Code::Cast, "(int)" },
        { "(int)(x)", Code::Cast, "(int)" },
        { "(char*)p", Code::Cast, "*" },
        { "(node&)x", Code::Cast, "&" },
        { "(unsigned int)x", Code::Cast, "unsigned" },
        { "(struct node*)p", Code::Cast, "struct" },
        { "x as i32", Code::Cast, "as" },
        { "static_cast<int>(x)", Code::Cast, "static_cast" },
        { "&x == p", Code::AddressOf, "&" },
        { "a == &x", Code::AddressOf, "&" },
        { "sizeof(x)", Code::UnsupportedWord, "sizeof" },
        { "sizeof x", Code::UnsupportedWord, "sizeof" },
        { "+x", Code::UnsupportedOperator, "+", "leave the sign out" },
        { "a === b", Code::UnsupportedOperator, "===", "write `==`" },
        { "a !== b", Code::UnsupportedOperator, "!==", "write `!=`" },
        { "a <=> b", Code::UnsupportedOperator, "<=>" },
        { "a : b", Code::UnsupportedOperator, ":" },
        { "ns::Type<int>::x", Code::TemplateArguments, "::" },
        { "std::vector<std::vector<int>>::x", Code::TemplateArguments, "::" },
        { "Vec::<T>", Code::TemplateArguments, "::" },
        { "max<int>(3)", Code::TemplateArguments, "max<int>(3)" },
        { "::x", Code::StrayScope, "::" },
        { "a > ::x", Code::StrayScope, "::" },
        { "a >= ::x", Code::StrayScope, "::" },
        { "p->::x", Code::StrayScope, "::" },
        { "a => 3", Code::UnsupportedOperator, "=>", "write `>=`" },
        { "a =< 3", Code::UnsupportedOperator, "=<", "write `<=`" },
        { "if (x == 3)", Code::UnsupportedWord, "if", "write the condition alone" },
        { "return x", Code::UnsupportedWord, "return", "write the value alone" },
        { "ns :: x", Code::StrayScope, "::" },
        { "a < b < c", Code::ChainedComparison, "a < b < c", "write `a < b && b < c`" },
        { "a == b == c", Code::ChainedComparison, "a == b == c", "write `a == b && b == c`" },
        { "\"x\"", Code::MisplacedString, "\"x\"" },
        { "a && \"x\"", Code::MisplacedString, "\"x\"" },
        { "\"x\" < a", Code::MisplacedString, "\"x\"" },
        { "!\"x\"", Code::MisplacedString, "\"x\"" },
        { "\"x\"[0]", Code::MisplacedString, "\"x\"" },
        { "(\"x\").a", Code::MisplacedString, "(\"x\")" },
    }));
}

TEST_CASE("Expression.notIsReadWhereOnlyItsTruthCounts")
{
    checkReadings(std::to_array<ReadingRow>({
        { "!a", "(! a)" },
        { "!!a", "(! (! a))" },
        { "!(a & 4)", "(! (a & 4))" },
        { "!a || !b && !(!c)", "((! a) || ((! b) && (! (! c))))" },
        // The evaluator refuses these unless the operand is a bool.
        { "a == !b", "(a == (! b))" },
        { "!a == b", "((! a) == b)" },
        { "!a < b", "((! a) < b)" },
    }));
    checkRefusals(std::to_array<RefusalRow>({
        { "flags & !4", Code::MisplacedNot, "!4", "write `~4` for its bits, or `(4 == 0)`" },
        { "(flags & !MASK) == 2",
          Code::MisplacedNot,
          "!MASK",
          "write `~MASK` for its bits, or `(MASK == 0)`" },
        { "a & (!b.c)", Code::MisplacedNot, "(!b.c)", "write `~b.c` for its bits, or `(b.c == 0)`" },
        { "!!(a & 4) + b", Code::MisplacedNot, "!!(a & 4)", "write `((a & 4) != 0)`" },
        { "~!a", Code::MisplacedNot, "!a", "write `~a` for its bits, or `(a == 0)`" },
        { "-!a", Code::MisplacedNot, "!a", "write `~a` for its bits, or `(a == 0)`" },
        { "*!a", Code::MisplacedNot, "!a", "write `~a` for its bits, or `(a == 0)`" },
        { "v[!a]", Code::MisplacedNot, "!a", "write `~a` for its bits, or `(a == 0)`" },
        { "(!a)[0]", Code::MisplacedNot, "(!a)", "write `~a` for its bits, or `(a == 0)`" },
        { "(!a).b", Code::MisplacedNot, "(!a)", "write `~a` for its bits, or `(a == 0)`" },
    }));
    // On either side of every infix operator but those that ask for a truth, or compare.
    for (auto const& row: Languages)
    {
        auto const isRead = isComparison(row) || row.text == "&&" || row.text == "||";
        for (auto const& text: { std::format("!a {} b", row.text), std::format("a {} !b", row.text) })
        {
            INFO("expression: " << text);
            CHECK(parseExpression(text).has_value() == isRead);
        }
    }
}

TEST_CASE("Expression.saysWhatIsMissing")
{
    checkRefusals(std::to_array<RefusalRow>({
        { "", Code::Empty, "" },
        { "  \n", Code::Empty, "" },
        { "a +", Code::MissingOperand, "", "behind `+`" },
        { "a + * ", Code::MissingOperand, "", "behind `*`" },
        { "== 3", Code::MissingOperand, "==" },
        { "a <> b", Code::MissingOperand, ">", "behind `<`" },
        { "()", Code::MissingOperand, ")", "behind `(`" },
        { "a[]", Code::MissingOperand, "]", "behind `[`" },
        { "a b", Code::MissingOperator, "b", "before `b`" },
        { "a 3", Code::MissingOperator, "3", "before `3`" },
        { "3(x)", Code::MissingOperator, "(", "before `(`" },
        { "true(x)", Code::MissingOperator, "(", "before `(`" },
        { "1.5(x)", Code::MissingOperator, "(", "before `(`" },
        { "a !b", Code::MissingOperator, "!", "before `!`" },
        { "a and b", Code::MissingOperator, "and", "write `&&`" },
        { "(a) or b", Code::MissingOperator, "or", "write `||`" },
        { "not a", Code::MissingOperator, "not", "write `!`" },
        { "L\"x\" == a", Code::MissingOperator, "\"x\"", "leave `L` out" },
        { "c == b'A'", Code::MissingOperator, "'A'", "leave `b` out" },
        { "b 'A'", Code::MissingOperator, "'A'", "before `'A'`" },
        { "1 000", Code::MissingOperator, "000", "a blank ends a number" },
        { "x == 1 234u", Code::MissingOperator, "234u", "a blank ends a number" },
        { "a.", Code::MissingName, "" },
        { "a.*b", Code::MissingName, "*" },
        { "a->[0]", Code::MissingName, "[" },
        { "p->0", Code::MissingName, "0" },
        { "t.0(x)", Code::Call, "t.0" },
        { "1 + (a * (b + 2)", Code::UnclosedBracket, "(" },
        { "a[1", Code::UnclosedBracket, "[" },
        { "a)", Code::UnopenedBracket, ")" },
        { "(a]", Code::UnopenedBracket, "]" },
    }));
}

TEST_CASE("Expression.refusesDamagedTokens")
{
    constexpr auto Behind = std::string_view { "write a digit behind the `.`" };
    constexpr auto Octal =
        std::string_view { "leave the leading `0` out, or write `0o` before an octal number" };
    constexpr auto TupleMember = std::string_view { "a member of a tuple has a plain number, as in `t.0`" };
    constexpr auto CodePoint = std::string_view { "write `\\u{41}`, with 1 to 6 hexadecimal digits" };
    checkRefusals(std::to_array<RefusalRow>({
        { "a $ b", Code::UnknownCharacter, "$", "`$`" },
        // Wherever a token may stand.
        { "$", Code::UnknownCharacter, "$", "`$`" },
        { "a + $", Code::UnknownCharacter, "$", "`$`" },
        { "-$", Code::UnknownCharacter, "$", "`$`" },
        { "a.$", Code::UnknownCharacter, "$", "`$`" },
        { "a.b$", Code::UnknownCharacter, "$", "`$`" },
        { "a[$", Code::UnknownCharacter, "$", "`$`" },
        { "(a)$", Code::UnknownCharacter, "$", "`$`" },
        { "a; b", Code::UnknownCharacter, ";", "`;`" },
        { "a # b", Code::UnknownCharacter, "#", "`#`" },
        { "\x01", Code::UnknownCharacter, "\x01", "`\\x01`" },
        { "010", Code::InvalidNumber, "010", Octal },
        { "0_1", Code::InvalidNumber, "0_1", Octal },
        { "01.5", Code::InvalidNumber, "01", Octal },
        { "0x", Code::InvalidNumber, "0x", "digits are missing behind the prefix" },
        { "0x_1", Code::InvalidNumber, "0x_1", "digits are missing behind the prefix" },
        { "0b12", Code::InvalidNumber, "0b12", "`2` cannot stand behind these digits" },
        { "0o8", Code::InvalidNumber, "0o8", "digits are missing behind the prefix" },
        { "12abc", Code::InvalidNumber, "12abc", "`abc` cannot stand behind these digits" },
        { "1f", Code::InvalidNumber, "1f", "write `1.0f`" },
        { "12f32", Code::InvalidNumber, "12f32", "write `12.0f32`" },
        { "0b1f32", Code::InvalidNumber, "0b1f32", "`f32` cannot stand behind these digits" },
        { "100_u32", Code::InvalidNumber, "100_u32", "`_` separates two digits and nothing else" },
        { "0x1.8p3", Code::InvalidNumber, "0x1.", "only a decimal number may have a fraction" },
        { "0x1.p3", Code::InvalidNumber, "0x1.", "only a decimal number may have a fraction" },
        { "0x1.8", Code::InvalidNumber, "0x1.", "only a decimal number may have a fraction" },
        { "1U8", Code::InvalidNumber, "1U8", "`U8` cannot stand behind these digits" },
        { "1__0", Code::InvalidNumber, "1__0", "`_` separates two digits and nothing else" },
        { "1' ", Code::InvalidNumber, "1'", "`'` separates two digits and nothing else" },
        { "1e", Code::InvalidNumber, "1e", "`e` cannot stand behind these digits" },
        { "1e+", Code::InvalidNumber, "1e", "`e` cannot stand behind these digits" },
        { "1.5x", Code::InvalidNumber, "1.5x", "`x` cannot stand behind these digits" },
        { "1.", Code::InvalidNumber, "1.", Behind },
        { "a[1..3]", Code::UnsupportedOperator, "..", "there are no ranges" },
        { "a[0x1..]", Code::UnsupportedOperator, "..", "there are no ranges" },
        { "x\u00a0== 3", Code::UnknownCharacter, "\u00a0", "this is a no-break space, write a blank" },
        { "x == 3\u00a0&& y", Code::UnknownCharacter, "\u00a0", "this is a no-break space, write a blank" },
        { "1.5\u00a0== x", Code::UnknownCharacter, "\u00a0", "this is a no-break space, write a blank" },
        { "t.0\u00a0== 3", Code::UnknownCharacter, "\u00a0", "this is a no-break space, write a blank" },
        { "a.\u200bb", Code::UnknownCharacter, "\u200b", "this is a zero-width space, leave it out" },
        { "t.00", Code::InvalidNumber, "00", TupleMember },
        { "t.0x1", Code::InvalidNumber, "0x1", TupleMember },
        { "t.1e5", Code::InvalidNumber, "1e5", TupleMember },
        { "t.0.1f", Code::InvalidNumber, "1f", TupleMember },
        { "t.1_0", Code::InvalidNumber, "1_0", TupleMember },
        { "a > .5", Code::InvalidNumber, ".", "write a digit before the `.`" },
        { "18446744073709551616", Code::NumberTooLarge, "18446744073709551616", "integers have 64 bits" },
        { "9223372036854775808i64",
          Code::NumberTooLarge,
          "9223372036854775808i64",
          "`i64` holds none above 9223372036854775807" },
        { "300u8", Code::NumberTooLarge, "300u8", "`u8` holds none above 255" },
        { "0xffffffffi32", Code::NumberTooLarge, "0xffffffffi32", "`i32` holds none above 2147483647" },
        { "-9223372036854775809", Code::NumberTooLarge, "-9223372036854775809", "integers have 64 bits" },
        { "1e999", Code::NumberTooLarge, "1e999" },
        { "1e39f", Code::NumberTooLarge, "1e39f" },
        { "3.4028236e38f", Code::NumberTooLarge, "3.4028236e38f" },
        { "''", Code::InvalidCharacter, "''", "a string stands in double quotes" },
        { "'ab'", Code::InvalidCharacter, "'ab'", "a string stands in double quotes" },
        { "'", Code::UnclosedQuote, "'" },
        { "'a", Code::UnclosedQuote, "'a" },
        { "'\\", Code::UnclosedQuote, "\\" },
        { "a == \"b", Code::UnclosedQuote, "\"" },
        { R"('\q')", Code::InvalidEscape, R"(\q)", R"(`\q`)" },
        { R"(a == "\q")", Code::InvalidEscape, R"(\q)", R"(`\q`)" },
        { "'\\\u00e9'", Code::InvalidEscape, "\\\u00e9", "`\\\u00e9`" },
        { R"('\x4')", Code::InvalidEscape, R"(\x)", R"(two hexadecimal digits follow `\x`)" },
        { R"('\xff')",
          Code::InvalidEscape,
          R"(\xff)",
          R"(for a character write `\u{ff}`, for a byte `0xff`)" },
        { R"('\012')", Code::InvalidEscape, R"(\01)", R"(write `\x` and two hexadecimal digits)" },
        { R"('\u0041')", Code::InvalidEscape, R"(\u)", CodePoint },
        { R"('\u{}')", Code::InvalidEscape, R"(\u{)", CodePoint },
        { R"('\u{0000041}')", Code::InvalidEscape, R"(\u{0000041)", CodePoint },
        { R"('\u{41')", Code::InvalidEscape, R"(\u{41)", CodePoint },
        { R"('\u{d800}')", Code::InvalidEscape, R"(\u{d800})", "Unicode has no such character" },
        { R"('\u{dfff}')", Code::InvalidEscape, R"(\u{dfff})", "Unicode has no such character" },
        { R"("\x0a1")", Code::InvalidEscape, R"(\x0a1)", R"(C reads more than two digits, write `\u{a}`)" },
        { R"('\u{110000}')", Code::InvalidEscape, R"(\u{110000})", "Unicode has no such character" },
        { "a\xff", Code::InvalidUtf8, "\xff" },
        { "\u00e9\x80", Code::InvalidUtf8, "\x80" },
        { "\"\xc3", Code::InvalidUtf8, "\xc3" },
    }));
}

TEST_CASE("Expression.isBounded")
{
    auto const codeOf = [](std::string const& text) -> std::optional<Code> {
        auto const tree = parseExpression(text);
        return tree ? std::nullopt : std::optional { tree.error().code };
    };
    auto const nested = [&](std::string_view open, std::size_t count, std::string_view close) {
        return repeated(open, count) + "a" + repeated(close, count);
    };
    auto const deepest = std::size_t { MaxExpressionDepth };

    CHECK(codeOf(std::string(MaxExpressionBytes, 'a')) == std::nullopt);
    CHECK(codeOf(std::string(MaxExpressionBytes + 1, 'a')) == Code::TooLong);

    CHECK(codeOf(nested("(", deepest, ")")) == std::nullopt);
    CHECK(codeOf(nested("(", deepest + 1, ")")) == Code::TooDeep);
    // The operand is a level of the tree itself.
    CHECK(codeOf(nested("!", deepest - 1, "")) == std::nullopt);
    CHECK(codeOf(nested("!", deepest, "")) == Code::TooDeep);
    CHECK(codeOf(nested("a[", deepest - 1, "]")) == std::nullopt);
    CHECK(codeOf(nested("a[", deepest, "]")) == Code::TooDeep);
    CHECK(codeOf("a" + repeated(".a", deepest - 1)) == std::nullopt);
    CHECK(codeOf("a" + repeated(".a", deepest)) == Code::TooDeep);
    CHECK(codeOf("a" + repeated("||a", deepest - 1)) == std::nullopt);
    CHECK(codeOf("a" + repeated("||a", deepest)) == Code::TooDeep);
    // Parentheses divide a long chain, as the error says.
    auto const half = "(a" + repeated("||a", deepest - 2) + ")";
    CHECK(codeOf(half + "||" + half) == std::nullopt);

    // Only what is open at the same time counts.
    for (auto const text: { "(a)+", "a[0]+", "-a+" })
        CHECK(codeOf(repeated("(" + repeated(text, 20) + "a)*", 4) + "a") == std::nullopt);

    // Texts of the greatest length, each of one token over and over.
    for (auto const& row: OperatorTable)
        CHECK(codeOf(repeated(row.text, MaxExpressionBytes / row.text.size())).has_value());
    for (auto const text: { "(",  ")",  "]",   "a[", "a(",    "(a", "-",  "- ", "a.", "'",  "\"",
                            "\\", "a<", "a::", "1'", "a&b==", "a&", "::", "0x", "1.", "!(", "(-" })
        CHECK(codeOf(repeated(text, MaxExpressionBytes / std::string_view { text }.size())).has_value());
}

TEST_CASE("Expression.inBracesEndsAtTheBrace")
{
    struct BracedRow
    {
        std::string_view text;
        std::string_view expression;
    };
    constexpr auto Read = std::to_array<BracedRow>({
        { .text = "x}", .expression = "x" },
        { .text = " x + 1 } of {y}", .expression = " x + 1 " },
        { .text = "a == \"}\"} b", .expression = "a == \"}\"" },
        { .text = "c == '}' }}", .expression = "c == '}' " },
        { .text = R"(c == '\u{41}'})", .expression = R"(c == '\u{41}')" },
        { .text = "1'000} it's", .expression = "1'000" },
        { .text = "t.0}", .expression = "t.0" },
        { .text = "x}\xff\"", .expression = "x" },
    });
    for (auto const& row: Read)
    {
        INFO("text: " << row.text);
        auto const expression = Expression::parseBraced(row.text);
        REQUIRE(expression.has_value());
        CHECK(expression->text() == row.expression);
        CHECK(row.text[expression->text().size()] == '}');
    }

    constexpr auto Refused = std::to_array<RefusalRow>({
        { "}", Code::Empty, "" },
        { "", Code::Empty, "" },
        { "x", Code::MissingBrace, "" },
        { "x +}", Code::MissingOperand, "", "behind `+`" },
        { "(x}", Code::UnclosedBracket, "(" },
        { "x y}", Code::MissingOperator, "y", "before `y`" },
        { "x:4}", Code::UnsupportedOperator, ":" },
        { "a == \"}", Code::UnclosedQuote, "\"" },
        { "x\xff}", Code::InvalidUtf8, "\xff" },
        { "(x \xff}", Code::InvalidUtf8, "\xff" },
        { "'\xc3", Code::InvalidUtf8, "\xc3" },
        { "x y \xff}", Code::MissingOperator, "y", "before `y`" },
    });
    for (auto const& row: Refused)
    {
        INFO("text: " << row.text);
        auto const expression = Expression::parseBraced(row.text);
        REQUIRE_FALSE(expression.has_value());
        auto const& error = expression.error();
        INFO("error: " << describe(error, row.text));
        CHECK(error.code == row.code);
        CHECK(row.text.substr(error.offset, error.length) == row.part);
        CHECK(error.detail == row.detail);
    }
    // Outside of braces, one is no part of an expression.
    CHECK(Expression::parse("x}").error().code == Code::UnknownCharacter);
}

TEST_CASE("Expression.inBracesIsBoundedByItself")
{
    auto const codeOf = [](std::string const& text) -> std::optional<Code> {
        auto const expression = Expression::parseBraced(text);
        return expression ? std::nullopt : std::optional { expression.error().code };
    };
    auto const longest = std::string(MaxExpressionBytes, 'a');
    CHECK(codeOf("a}" + repeated("\u00e9", MaxExpressionBytes)) == std::nullopt);
    CHECK(codeOf(longest + "}") == std::nullopt);
    CHECK(codeOf(longest + "} and more") == std::nullopt);
    CHECK(codeOf(longest) == Code::MissingBrace);
    CHECK(codeOf(longest + "a}") == Code::TooLong);
    CHECK(codeOf("(" + longest + ")}") == Code::TooLong);
    CHECK(codeOf("\"" + longest + "\"}") == Code::TooLong);
    CHECK(codeOf(longest + "\xff}") == Code::InvalidUtf8);
    CHECK(codeOf(longest + "a\xff}") == Code::TooLong);
    // The longest expression may end within a character.
    for (auto const letters: std::views::iota(std::size_t { 1 }, std::size_t { 5 }))
        CHECK(codeOf(std::string(MaxExpressionBytes - letters, 'a') + "\U0001f418\U0001f418}")
              == Code::TooLong);
}

TEST_CASE("Expression.errorsQuoteLittle")
{
    auto const name = std::string(200, 'a');
    auto const tree = parseExpression(name + " & 1 == 0");
    REQUIRE_FALSE(tree.has_value());
    CHECK(tree.error().detail == std::format("`({}…` or `{}…`", std::string(59, 'a'), std::string(60, 'a')));
    // A character is quoted whole or not at all.
    CHECK(inBackquotes(std::string(59, 'a') + "\u00e9b") == std::format("`{}…`", std::string(59, 'a')));
    CHECK(inBackquotes(std::string(58, 'a') + "\u00e9b") == std::format("`{}\u00e9…`", std::string(58, 'a')));
    CHECK(inBackquotes(std::string(60, 'a')) == std::format("`{}`", std::string(60, 'a')));
    CHECK(inBackquotes("a\n\tb\x7f") == "`a  b\\x7f`");
}

TEST_CASE("Expression.treeIsInOrder")
{
    constexpr auto Text = std::string_view { "(a.b[3] > 5) && *p == 2" };
    auto const tree = parseExpression(Text);
    REQUIRE(tree.has_value());
    CHECK(tree->text == Text);
    auto parts = std::vector<std::string_view> {};
    for (auto const& node: tree->nodes)
        parts.push_back(partOf(tree->text, node.range));
    CHECK(parts
          == std::vector<std::string_view> {
              "a", "a.b", "3", "a.b[3]", "5", "(a.b[3] > 5)", "p", "*p", "2", "*p == 2", Text });
    CHECK(tree->nodes.back().depth == 5);
}

TEST_CASE("Expression.isPublic")
{
    auto text = std::string { "a.b == 3" };
    auto expression = Expression::parse(text);
    REQUIRE(expression.has_value());
    text.assign("other");
    auto const copy = *expression;
    // Copies share the memory, which lives as long as the last of them.
    expression = Expression::parse("other");
    CHECK(copy.text() == "a.b == 3");

    auto const refused = Expression::parse("a = 3");
    REQUIRE_FALSE(refused.has_value());
    CHECK(
        refused.error()
        == ExpressionError { .code = Code::Assignment, .offset = 2, .length = 1, .detail = "`==` compares" });
    CHECK(describe(refused.error(), "a = 3") == "column 3: assignments are not supported: `==` compares");
    CHECK(describe(Expression::parse("f(1)").error(), "f(1)") == "column 1: calls are not supported");
    // A person counts characters.
    constexpr auto Text = std::string_view { "gr\u00f6\u00dfe = 3" };
    auto const behindUmlaut = Expression::parse(Text);
    REQUIRE_FALSE(behindUmlaut.has_value());
    CHECK(behindUmlaut.error().offset == 8);
    CHECK(describe(behindUmlaut.error(), Text) == "column 7: assignments are not supported: `==` compares");
}

TEST_CASE("Expression.tablesHaveNoRowTwice")
{
    auto texts = std::set<std::string_view> {};
    for (auto const& row: OperatorTable)
        texts.insert(row.text);
    // `-` and `*` are infix and prefix.
    CHECK(texts.size() == OperatorTable.size() - 2);
    for (auto const& row: RefusedOperators)
    {
        INFO("operator: " << row.text);
        CHECK(texts.insert(row.text).second);
        auto const refused = parseExpression(std::format("a {} b", row.text));
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == row.code);
    }
}
