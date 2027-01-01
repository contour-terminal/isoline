// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/RuleReader.hpp>
#include <isoline/symbols/detail/Rules.hpp>

using namespace isoline::symbols;

namespace
{

/// A file of one rule for `Box<*, *>` with one variant, whose first line is the part to look at.
[[nodiscard]] std::string fileOf(std::string_view variant)
{
    return std::format(R"({{ "version": 1, "rules": [ {{ "type": "Box<*, *>", "variants": [
{}
] }} ] }})",
                       variant);
}

/// What is wrong with a file.
[[nodiscard]] RuleError errorIn(std::string_view file)
{
    auto const rules = FormatterRules::read(file);
    REQUIRE_FALSE(rules.has_value());
    return rules.error();
}

} // namespace

TEST_CASE("FormatterRules.builtIn", "[symbols]")
{
    // The library holds the bytes as `char`, so they must be ASCII.
    auto const text = FormatterRules::builtInText();
    CHECK(std::ranges::all_of(text, [](char character) { return character > 0; }));
    auto const rules = FormatterRules::read(text);
    if (!rules.has_value())
        FAIL(std::format("{}:{}: {}", rules.error().line, rules.error().column, rules.error().message));
    CHECK(rules->size() > 20);
    CHECK(FormatterRules::builtIn().size() == rules->size());
    CHECK(FormatterRules {}.size() == 0);
}

TEST_CASE("FormatterRules.everyKindIsRead", "[symbols]")
{
    auto const variants = std::to_array<std::string_view>({
        R"({ "when": "a & 0x10", "items": { "data": "a.b", "size": 3 } })",
        R"({ "when": ["a < -1", "$1 >= $2"], "items": { "data": "a", "end": "b" } })",
        R"({ "items": { "array": ".", "text": "utf16", "textEnd": "zero" } })",
        R"({ "items": { "data": "a", "size": "n", "element": "$1", "capacity": "c" } })",
        R"({ "readOnly": false, "items": { "data": "größe", "size": "n" } })",
        R"({ "items": { "data": "a", "end": "e", "element": "N<$1, $2>" } })",
        R"({ "items": { "data": "a", "size": "n", "capacity": 8, "text": "utf8" } })",
        R"({ "list": { "first": "a", "next": "n", "node": "N<$1, $2>", "value": "v" } })",
        R"({ "tree": { "root": "a", "left": "l", "right": "r", "parent": "p", "header": "h",
                       "node": "N", "value": "v", "key": "k", "mapped": "m", "size": "$2" } })",
        R"({ "segments": { "blocks": "b", "start": "s", "size": "n", "blockBytes": 512 } })",
        R"({ "fields": { "members": [{ "name": "x", "path": "*p" }] } })",
        R"({ "fields": { "basesOf": "b", "value": "v" } })",
        R"({ "valid": "a is int", "choice": { "value": "v" } })",
        R"({ "choice": { "index": "i", "first": "f", "next": "n", "value": "v" } })",
        R"({ "choice": { "pointer": "p" } })",
        R"({ "summary": "{{{size}}} {a.b} {$1}", "choice": { "text": "nothing" } })",
        R"({ "comment": "why", "adapter": { "member": "c" } })",
    });
    for (auto const variant: variants)
    {
        CAPTURE(variant);
        auto const rules = FormatterRules::read(fileOf(variant));
        CHECK(rules.has_value());
        if (!rules.has_value())
            UNSCOPED_INFO(rules.error().message);
    }
}

TEST_CASE("FormatterRules.errorsOfAFile", "[symbols]")
{
    CHECK(errorIn("{") == RuleError { .line = 1, .column = 2, .message = "the text ends too early" });
    CHECK(errorIn("[]") == RuleError { 1, 1, "expected an object for the file, not an array" });
    CHECK(errorIn(R"({ "rules": [] })") == RuleError { 1, 1, "the file needs the key `version`" });
    CHECK(errorIn(R"({ "version": 2, "rules": [] })") == RuleError { 1, 14, "unknown version: expected 1" });
    CHECK(errorIn(R"({ "version": null, "rules": [] })")
          == RuleError { 1, 14, "unknown version: expected 1" });
    CHECK(errorIn(R"({ "version": 1, "rules": 7 })")
          == RuleError { 1, 26, "expected an array of rules, not a number" });
    CHECK(errorIn("{ \"version\": 1,\n  \"rule\": [] }")
          == RuleError {
              2, 3, "unknown key `rule` in the file: expected one of `comment`, `version`, `rules`" });
    CHECK(errorIn(R"({ "version": 1, "rules": [ { "variants": [] } ] })")
          == RuleError { 1, 28, "a rule needs the key `type`" });
    CHECK(errorIn(R"({ "version": 1, "rules": [ { "type": "A", "variants": 1 } ] })").message
          == "expected an array of variants, not a number");
    CHECK(errorIn(R"({ "version": 1, "rules": [ { "type": [], "variants": [] } ] })").message
          == "expected at least one type's name");
    CHECK(errorIn(R"({ "version": 1, "rules": [ { "type": "*", "variants": [] } ] })").message
          == "`*` alone describes every type: expected a name");
    CHECK(errorIn(R"({ "version": 1, "rules": [ { "type": "A<**, int>", "variants": [] } ] })")
          == RuleError { 1, 38, "`**` must be the last argument in `A<**, int>`" });
    CHECK(errorIn(R"({ "version": 1, "rules": [ { "type": "A", "language": "ada", "variants": [] } ] })")
          == RuleError { 1, 55, "unknown language `ada`: expected one of `c`, `rust`" });
}

TEST_CASE("FormatterRules.slicesOfRustLookLikeReferences", "[symbols]")
{
    auto const fileFor = [](std::string_view pattern) {
        return std::format(R"({{ "version": 1, "rules": [ {{ "type": "{}", "variants": [] }} ] }})", pattern);
    };
    for (auto const* const pattern: { "&str", "&mut str", "&[*]", "&mut [*]", "&[u8]", "Box<[*], **>" })
    {
        CAPTURE(pattern);
        CHECK(FormatterRules::read(fileFor(pattern)).has_value());
    }
    for (auto const* const pattern: { "&i32", "&mut i32", "&strs", "&[i32; 2]", "&&str" })
    {
        CAPTURE(pattern);
        CHECK(errorIn(fileFor(pattern)).message.contains("pointers and references are shown as such"));
    }
    // A slice alone is no type that a value has.
    for (auto const* const pattern: { "[*]", "[**]", "[u8]" })
    {
        CAPTURE(pattern);
        CHECK(
            errorIn(fileFor(pattern)).message
            == std::format("no rule applies to `{}`: a slice is always behind a reference or in a box, as in "
                           "`&[*]`",
                           pattern));
    }
}

TEST_CASE("FormatterRules.aRuleOfAnotherLanguageIsPassedOver", "[symbols]")
{
    auto read = detail::readRules(R"({ "version": 1, "rules": [
        { "type": "A<*>", "variants": [{ "choice": { "text": "any" } }] },
        { "type": "A<int>", "language": "rust", "variants": [{ "choice": { "text": "rust" } }] },
        { "type": "B", "language": "c", "variants": [{ "choice": { "text": "c" } }] } ] })");
    REQUIRE(read.has_value());
    auto const rules = detail::RuleSet { *std::move(read) };
    auto const wordFor = [&](std::string_view name, SourceLanguage language) {
        auto const match = rules.find(name, language);
        return match.has_value() ? std::get<detail::ChoiceKind>(match->rule->variants.front().kind).text
                                 : std::string { "none" };
    };
    CHECK(wordFor("A<int>", SourceLanguage::Rust) == "rust");
    CHECK(wordFor("A<int>", SourceLanguage::C) == "any");
    CHECK(wordFor("A<int>", SourceLanguage::Unknown) == "any");
    CHECK(wordFor("B", SourceLanguage::C) == "c");
    CHECK(wordFor("B", SourceLanguage::Rust) == "none");
    CHECK(wordFor("B", SourceLanguage::Unknown) == "none");
}

TEST_CASE("FormatterRules.errorsOfAVariant", "[symbols]")
{
    struct Row
    {
        std::string_view variant; ///< It begins on line 2 of the file.
        uint32_t column;
        std::string_view message; ///< A part of it.
    };
    auto const rows = std::to_array<Row>({
        { R"({})", 1, "a variant needs one of `items`, `list`, `tree`, `segments`, `fields`, `choice`" },
        { R"({ "itens": {} })", 3, "unknown key `itens` in a variant: expected one of `comment`, `when`" },
        { R"({ "adapter": { "member": "c" }, "choice": { "text": "t" } })",
          14,
          "a variant has both `choice` and `adapter`: expected one of them" },
        { R"({ "adapter": "c" })", 14, "expected an object for `adapter`, not a text" },
        { R"({ "items": { "size": 1 } })", 12, "`items` needs one of `data`, `array`" },
        { R"({ "items": { "data": "a" } })", 22, "`data` in `items` needs `size`, `end` beside it" },
        { R"({ "items": { "data": "a", "size": 1, "end": "b" } })", 45, "`items` has both `size` and `end`" },
        { R"({ "items": { "data": "a", "lenght": 1 } })", 27, "unknown key `lenght` in `items`" },
        { R"({ "items": { "data": "a..b", "size": 1 } })",
          22,
          "bad path `a..b`: expected names of members joined by `.`" },
        { R"({ "items": { "data": "", "size": 1 } })", 22, "empty path: expected names" },
        { R"({ "items": { "data": "a b", "size": 1 } })", 22, "bad path `a b`" },
        { R"({ "items": { "data": "a", "size": 1, "element": "$3" } })",
          49,
          "there is no `$3`: the type's pattern has 2 `*`" },
        { R"({ "items": { "data": "a", "size": 1, "element": " " } })", 49, "a type's name is empty" },
        { R"({ "items": { "data": "a", "size": 1, "element": 1 } })", 49, "expected a type's name" },
        { R"({ "items": { "array": "a", "element": "$1" } })", 39, "`element` in `items` needs `data`" },
        { R"({ "items": { "array": "a", "capacity": 1 } })", 40, "`capacity` in `items` needs `data`" },
        { R"({ "items": { "data": "a", "size": 1, "text": "utf8", "element": "$1" } })",
          65,
          "`items` has both `text` and `element`: expected one of them" },
        { R"({ "items": { "data": "a", "size": "$3" } })",
          35,
          "there is no `$3`: the type's pattern has 2 `*`" },
        { R"({ "items": { "data": "a", "size": "$0" } })", 35, "bad argument `$0`" },
        { R"({ "items": { "data": "a", "size": -1 } })", 35, "expected a path, `$N` or a whole number" },
        { R"({ "items": { "data": "a", "size": "1x" } })", 35, "bad number `1x`" },
        { R"({ "items": { "array": "a", "text": "ascii" } })", 36, "unknown encoding `ascii`" },
        { R"({ "items": { "array": "a", "textEnd": "zero" } })", 39, "`textEnd` in `items` needs `text`" },
        { R"({ "list": { "first": "f", "next": "n", "node": "N<$3>", "value": "v" } })",
          48,
          "there is no `$3`" },
        { R"({ "list": { "first": "f", "node": "N", "value": "v" } })", 11, "`list` needs the key `next`" },
        { R"({ "list": { "first": "f", "next": "n", "node": "N", "value": "v", "key": "k" } })",
          74,
          "`key` in `list` needs `mapped` beside it" },
        { R"({ "segments": { "blocks": "b", "start": "s", "size": "n", "blockBytes": 0 } })",
          73,
          "expected a whole number from 1" },
        { R"({ "fields": { "members": [{ "name": "x" }] } })",
          27,
          "a member of `fields` needs the key `path`" },
        { R"({ "choice": { "index": "i", "value": "v" } })",
          24,
          "`index` in `choice` needs `first` beside it" },
        { R"({ "when": "a = 1", "choice": { "text": "t" } })",
          11,
          "bad condition `a = 1`: expected a path, one of `==`, `!=`" },
        { R"({ "when": ["a == 1", "b == "], "choice": { "text": "t" } })", 22, "empty path: expected names" },
        { R"({ "when": "a is B<**, *>", "choice": { "text": "t" } })", 11, "`**` must be the last" },
        { R"({ "summary": "{a", "choice": { "text": "t" } })", 14, "a single `{` in `{a`" },
        { R"({ "summary": "a}", "choice": { "text": "t" } })", 14, "a single `}` in `a}`" },
        { R"({ "summary": "{$3}", "choice": { "text": "t" } })", 14, "there is no `$3`" },
        { R"({ "summary": "{a b}", "choice": { "text": "t" } })", 14, "bad path `a b`" },
        { R"({ "when": "a..b == 1", "choice": { "text": "t" } })", 11, "bad path `a..b" },
        { R"({ "when": "1 is int", "choice": { "text": "t" } })", 11, "bad path `1`" },
        { R"({ "when": [true], "choice": { "text": "t" } })", 12, "not a boolean" },
        { R"({ "when": null, "choice": { "text": "t" } })", 11, "a condition or an array of them, not null" },
        { R"({ "adapter": { "member": {} } })", 26, "expected a path, not an object" },
        { R"({ "fields": { "members": "a" } })", 26, "expected an array of members" },
        { R"({ "items": { "array": "a", "text": "utf8", "textEnd": "nil" } })", 55, "unknown end `nil`" },
        { R"({ "list": { "first": "f", "next": "n", "node": " ", "value": "v" } })", 48, "name is empty" },
        // What is never in the name that a pattern is compared with.
        { R"({ "when": "a is const int", "choice": { "text": "t" } })", 11, "expected `int`" },
        { R"({ "when": "a is const char[*]", "choice": { "text": "t" } })", 11, "expected `char const[*]`" },
        { R"({ "when": "a is A const", "choice": { "text": "t" } })", 11, "expected `A`" },
        { R"({ "when": "exists A<$3>", "choice": { "text": "t" } })", 11, "there is no `$3`" },
        { R"({ "when": "exists A", "choice": { "text": "t" } })", 11, "types with template arguments" },
        { R"({ "when": "exists struct A<*>", "choice": { "text": "t" } })", 11, "expected `A<*>`" },
        { R"({ "when": "a == 1 && b == 2", "choice": { "text": "t" } })", 11, "an array of texts" },
        { R"({ "when": "a == 1 || b == 2", "choice": { "text": "t" } })", 11, "an array of texts" },
        { R"({ "readOnly": 1, "choice": { "text": "t" } })", 15, "expected `true` or `false`, not a number" },
        { R"({ "comment": 1, "choice": { "text": "t" } })", 14, "expected a text, not a number" },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.variant);
        auto const error = errorIn(fileOf(row.variant));
        CAPTURE(error.message);
        CHECK(error.line == 2);
        CHECK(error.column == row.column);
        CHECK(error.message.contains(row.message));
    }
}

TEST_CASE("FormatterRules.patternsThatDescribeNothing", "[symbols]")
{
    struct Row
    {
        std::string_view pattern;
        std::string_view message;
    };
    auto const rows = std::to_array<Row>({
        { "app::*", "no rule applies to `app::*`" },
        { "app::Small*", "no rule applies to `app::Small*`" },
        { "app::*Small", "no rule applies to `app::*Small`" },
        { "app::Json&", "no rule applies to `app::Json&`" },
        { "Box<*>*", "`*` stands for a whole template argument" },
        { "const app::Json", "expected `app::Json`" },
        { "app::Json const", "expected `app::Json`" },
        { "const char[4]", "expected `char const[4]`" },
        // A bracket that opens nowhere.
        { "const ]", "not in pairs in `]`" },
        { "const app::Json]", "not in pairs in `app::Json]`" },
        { "app::Json] const", "not in pairs in `app::Json]`" },
        { "app::Json]", "not in pairs in `app::Json]`" },
        { "app::Json volatile", "expected `app::Json`" },
        { "struct app::Json", "without `struct`: expected `app::Json`" },
        { "::app::Json", "expected `app::Json`" },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.pattern);
        CHECK(errorIn(std::format(R"({{ "version": 1, "rules": [ {{ "type": "{}", "variants": [] }} ] }})",
                                  row.pattern))
                  .message.contains(row.message));
    }
}

TEST_CASE("FormatterRules.limits", "[symbols]")
{
    auto const repeated = [](std::string_view part, std::size_t count) {
        auto result = std::string {};
        for ([[maybe_unused]] auto const step: std::views::iota(std::size_t { 0 }, count))
            result += part;
        return result;
    };
    auto const withPath = [&](std::size_t count) {
        return fileOf(std::format(R"({{ "adapter": {{ "member": "{}a" }} }})", repeated("a.", count - 1)));
    };
    CHECK(FormatterRules::read(withPath(64)).has_value());
    CHECK(errorIn(withPath(65)).message == "a path of more than 64 names");
    auto const withSummary = [&](std::size_t count) {
        return fileOf(
            std::format(R"({{ "summary": "{}", "choice": {{ "text": "t" }} }})", repeated("{size}", count)));
    };
    CHECK(FormatterRules::read(withSummary(64)).has_value());
    CHECK(errorIn(withSummary(65)).message == "a summary of more than 64 parts");
    auto const large =
        std::format(R"({{ "version": 1, "comment": "{}", "rules": [] }})", repeated("x", 1U << 20U));
    CHECK(errorIn(large).message == "text too large");
    // Another version may have other keys, so it is looked at first.
    CHECK(errorIn(R"({ "patterns": [], "rules": 1, "version": 2 })").message
          == "unknown version: expected 1");
    CHECK(detail::parseNumber("-9223372036854775808").has_value());
    CHECK_FALSE(detail::parseNumber("-9223372036854775809").has_value());
}

TEST_CASE("FormatterRules.eachPatternMustHaveTheArguments", "[symbols]")
{
    auto const error = errorIn(R"({ "version": 1, "rules": [ { "type": ["A<*, *>", "B<*>"],
"variants": [{ "items": { "data": "a", "size": "$2" } }] } ] })");
    CHECK(error == RuleError { 2, 48, "there is no `$2`: the type's pattern has 1 `*`" });
}

TEST_CASE("FormatterRules.theMostExactPatternWinsThenTheLaterOne", "[symbols]")
{
    auto read = detail::readRules(R"({ "version": 1, "rules": [
        { "type": "A<int>", "variants": [{ "choice": { "text": "int" } }] },
        { "type": "A<*>", "variants": [{ "choice": { "text": "first" } }] },
        { "type": ["B", "A<*>"], "variants": [{ "choice": { "text": "second" } }] },
        { "type": "A<**>", "variants": [{ "choice": { "text": "any" } }] },
        { "type": "A<C<*, *>>", "variants": [{ "choice": { "text": "inner" } }] },
        { "type": "A<C<**>>", "variants": [{ "choice": { "text": "inner any" } }] },
        { "type": "A<*>", "variants": [{ "choice": { "text": "last" } }] } ] })");
    REQUIRE(read.has_value());
    auto const rules = detail::RuleSet { *std::move(read) };
    auto const wordFor = [&](std::string_view name) -> std::optional<std::string> {
        auto const match = rules.find(name, SourceLanguage::Unknown);
        if (!match.has_value())
            return std::nullopt;
        return std::get<detail::ChoiceKind>(match->rule->variants.front().kind).text;
    };
    CHECK(wordFor("A<int>") == "int");
    CHECK(wordFor("A<char>") == "last");
    // What a pattern names counts first, however many `*` stand beside it, and wherever its rule is.
    CHECK(wordFor("A<C<int, char>>") == "inner");
    CHECK(wordFor("A<C<int>>") == "inner any");
    CHECK(wordFor("B") == "second");
    CHECK(wordFor("A<int, char>") == "any");
    CHECK(wordFor("A") == std::nullopt);
    CHECK(wordFor("C<int>") == std::nullopt);
}

TEST_CASE("FormatterRules.everySeedOfTheFuzzTargetIsAFileOfRules", "[symbols]")
{
    // One that is refused would show no variable (tests/fuzz/DebugFuzzTargets.hpp).
    auto const seeds =
        std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "fuzz" / "seeds" / "formatter_rules";
    for (auto const& seed: std::filesystem::directory_iterator { seeds })
    {
        CAPTURE(seed.path().string());
        auto const input = core::platform::NativeFileSystem::instance().readFile(seed.path());
        REQUIRE(input.has_value());
        auto const rules = FormatterRules::read(std::string_view { *input }.substr(0, input->find('\0')));
        INFO((rules.has_value() ? std::string {} : rules.error().message));
        CHECK(rules.has_value());
    }
}
