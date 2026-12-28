// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/VerbArguments.hpp>

using isoline::cli::parseVerbArguments;
using isoline::cli::VerbArguments;
using isoline::cli::verbOperand;
using isoline::cli::VerbOption;
using isoline::cli::VerbSyntax;

namespace
{

/// The options of `compile`.
constexpr auto CompileOptions = std::to_array<VerbOption>({ VerbOption::Output, VerbOption::Features });

/// The syntax of `compile`.
constexpr auto Compile = VerbSyntax { .verb = "compile", .options = CompileOptions };

/// The arguments of `compile <tokens>`, which must parse.
VerbArguments parsed(std::vector<std::string_view> const& tokens)
{
    auto arguments = parseVerbArguments(Compile, tokens);
    INFO((arguments.has_value() ? std::string {} : arguments.error()));
    REQUIRE(arguments.has_value());
    return std::move(*arguments);
}

/// What is wrong with `compile <tokens>`, which must not parse.
std::string refused(std::vector<std::string_view> const& tokens)
{
    auto const arguments = parseVerbArguments(Compile, tokens);
    REQUIRE_FALSE(arguments.has_value());
    return arguments.error();
}

} // namespace

TEST_CASE("VerbArguments.optionsAroundTheInput")
{
    auto const before = parsed({ "-o", "a.wasm", "a.wat" });
    CHECK(before.input == "a.wat");
    CHECK(before.option(VerbOption::Output) == "a.wasm");
    CHECK_FALSE(before.option(VerbOption::Features).has_value());
    auto const after = parsed({ "a.wat", "--output=a.wasm", "--features", "wasm3" });
    CHECK(after.input == "a.wat");
    CHECK(after.option(VerbOption::Output) == "a.wasm");
    CHECK(after.option(VerbOption::Features) == "wasm3");
    // The later wins.
    CHECK(parsed({ "--features", "all", "a.wat", "--features", "wasm3" }).option(VerbOption::Features)
          == "wasm3");
    // An option given before the input is kept when the part after gives another one.
    CHECK(parsed({ "--features", "all", "a.wat", "-o", "x" }).option(VerbOption::Features) == "all");
}

TEST_CASE("VerbArguments.emptyIsGiven")
{
    // An empty value is given, not "not given": --output= is refused by the verb, and --features= as a
    // value outside its choices.
    auto const empty = parsed({ "a.wat", "--output=" });
    CHECK(empty.option(VerbOption::Output) == "");
    CHECK(refused({ "a.wat", "-o", "a.wasm", "--features=" }) == "unknown feature set '' (all, wasm3)");
    CHECK(parsed({ "--output=", "a.wat" }).option(VerbOption::Output) == "");
    CHECK_FALSE(parsed({ "a.wat" }).option(VerbOption::Output).has_value());
}

TEST_CASE("VerbArguments.endOfOptions")
{
    SECTION("-- before the input stops the options")
    {
        CHECK(refused({ "-o", "x", "--", "a.wat", "--features", "wasm3" })
              == "Unexpected argument \"--features\" after the input.");
        CHECK(parsed({ "-o", "x", "--", "a.wat" }).input == "a.wat");
    }
    SECTION("an input named like an option follows --")
    {
        // ::core::cli reads a bare option name as the option (contour-terminal/core-cpp#106).
        for (auto const name: { "o", "output", "features" })
        {
            INFO(name);
            auto const arguments = parsed({ "-o", "x", "--", name });
            CHECK(arguments.input == name);
            CHECK(arguments.option(VerbOption::Output) == "x");
        }
        // Without --, a bare `o` is -o, and takes the next token as its value.
        auto const bare = parsed({ "o", "a.wasm", "a.wat" });
        CHECK(bare.input == "a.wat");
        CHECK(bare.option(VerbOption::Output) == "a.wasm");
        CHECK(verbOperand(Compile).helpText.contains("(o, output, features) follows --"));
    }
    SECTION("a -- that is an option's value ends nothing")
    {
        auto const arguments = parsed({ "-o", "--", "a.wat", "--features", "wasm3" });
        CHECK(arguments.option(VerbOption::Output) == "--");
        CHECK(arguments.input == "a.wat");
        CHECK(arguments.option(VerbOption::Features) == "wasm3");
        // And one after such a value still ends the options.
        CHECK(parsed({ "-o", "--", "--", "a.wat" }).input == "a.wat");
    }
}

TEST_CASE("VerbArguments.refused")
{
    CHECK(refused({}) == "no input given");
    CHECK(refused({ "-o", "x" }) == "no input given");
    CHECK(refused({ "--unknown", "a.wat" }).starts_with("Unknown option"));
    CHECK(refused({ "a.wat", "--unknown" }).starts_with("Unknown option"));
    CHECK(refused({ "a.wat", "b.wat" }).starts_with("Unexpected argument \"b.wat\""));
    CHECK(refused({ "a.wat", "-o" }).starts_with("Option \"output\" expects a value"));
    // After the input a bare option name is no option, as it is before it.
    CHECK(refused({ "a.wat", "features", "wasm3" }) == "Unexpected argument \"features\" after the input.");
    CHECK(refused({ "a.wat", "-o", "x", "o", "y" }) == "Unexpected argument \"o\" after the input.");
    // An unknown one-letter option after the input is refused, not taken to want the next token.
    CHECK(refused({ "a.wat", "-x" }).starts_with("Unknown option"));
    CHECK(refused({ "a.wat", "-x", "b.wat" }).starts_with("Unknown option"));
}

TEST_CASE("VerbArguments.valueAfterTheInput")
{
    // A value option after the input takes the next token as its value, however it is spelled.
    CHECK(parsed({ "a.wat", "-o", "-x" }).option(VerbOption::Output) == "-x");
    CHECK(parsed({ "a.wat", "--output", "--", "--features", "all" }).option(VerbOption::Features) == "all");
    CHECK(parsed({ "a.wat", "--output=y", "--features=all" }).option(VerbOption::Output) == "y");
}

TEST_CASE("VerbArguments.operandOfAVerbWithoutOptions")
{
    auto const operand = verbOperand(VerbSyntax { .verb = "plain", .options = {} });
    CHECK(operand.helpText == "The input; - is standard input. An input named like an option () follows --.");
}

TEST_CASE("VerbArguments.unknownOptionLeavesTheNextToken")
{
    // parseVerbArguments() refuses an unknown option before anything after it, so the split is asked
    // directly: only a value option of the verb takes the next token, an unknown one leaves it a
    // trailing argument (or, spelled like an option, the next option).
    using isoline::cli::detail::splitVerbTail;
    auto const split = [](std::vector<std::string_view> const& rest) {
        return splitVerbTail(Compile, rest);
    };
    auto const unknown = split({ "-x", "b.wat" });
    CHECK(unknown.options == std::vector<std::string_view> { "-x" });
    CHECK(unknown.trailing == std::vector<std::string_view> { "b.wat" });
    auto const unknownLong = split({ "--unknown", "b.wat" });
    CHECK(unknownLong.options == std::vector<std::string_view> { "--unknown" });
    CHECK(unknownLong.trailing == std::vector<std::string_view> { "b.wat" });
    // A -- after an unknown option still ends the options: it was nobody's value.
    auto const ended = split({ "-x", "--", "-o", "y" });
    CHECK(ended.options == std::vector<std::string_view> { "-x" });
    CHECK(ended.trailing == std::vector<std::string_view> { "-o", "y" });
    // A known value option takes the same token.
    auto const known = split({ "-o", "b.wat" });
    CHECK(known.options == std::vector<std::string_view> { "-o", "b.wat" });
    CHECK(known.trailing.empty());
}

TEST_CASE("VerbArguments.refusesANumberBelowItsRowsMinimum")
{
    // --cache-max-bytes 0 is refused by the generic validation, whichever verb takes the option.
    static constexpr auto Options =
        std::to_array<isoline::cli::VerbOption>({ isoline::cli::VerbOption::CacheMaxBytes });
    auto const syntax = isoline::cli::VerbSyntax { .verb = "x", .options = Options };
    auto const zero = std::to_array<std::string_view>({ "a.wasm", "--cache-max-bytes", "0" });
    auto const parsed = isoline::cli::parseVerbArguments(syntax, zero);
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().contains("cache-max-bytes"));
    auto const one = std::to_array<std::string_view>({ "a.wasm", "--cache-max-bytes", "1" });
    CHECK(isoline::cli::parseVerbArguments(syntax, one).has_value());
    // What is no number, or has text after it, is the verb's to refuse: the generic check leaves it be.
    auto const word = std::to_array<std::string_view>({ "a.wasm", "--cache-max-bytes", "lots" });
    CHECK(isoline::cli::parseVerbArguments(syntax, word).has_value());
    auto const trailing = std::to_array<std::string_view>({ "a.wasm", "--cache-max-bytes", "0x" });
    CHECK(isoline::cli::parseVerbArguments(syntax, trailing).has_value());
}

TEST_CASE("VerbArguments.repeatedOptionsKeepEveryValue")
{
    // `--dir` and `--env` may be given again, before and after the input, and every value is kept in order;
    // after the options end, they are trailing arguments like any token.
    static constexpr auto RepeatedOptions =
        std::to_array<VerbOption>({ VerbOption::Directory, VerbOption::Environment, VerbOption::NoCache });
    static constexpr auto Run = VerbSyntax { .verb = "run",
                                             .options = RepeatedOptions,
                                             .trailing = isoline::cli::TrailingArguments::Allowed };
    auto const tokens = std::vector<std::string_view> { "--dir",        "/a",         "--env=X=1", "app.wasm",
                                                        "--dir=/b::/c", "--no-cache", "--env",     "Y",
                                                        "arg",          "--dir",      "/d" };
    auto const arguments = parseVerbArguments(Run, tokens);
    REQUIRE(arguments.has_value());
    CHECK(arguments->input == "app.wasm");
    CHECK(arguments->values(VerbOption::Directory) == std::vector<std::string> { "/a", "/b::/c" });
    CHECK(arguments->values(VerbOption::Environment) == std::vector<std::string> { "X=1", "Y" });
    CHECK(arguments->isGiven(VerbOption::NoCache));
    CHECK(arguments->trailing == std::vector<std::string> { "arg", "--dir", "/d" });
    // One that is the last token has no value, and is refused as any other option without one.
    auto const cut = parseVerbArguments(Run, std::vector<std::string_view> { "app.wasm", "--dir" });
    REQUIRE_FALSE(cut.has_value());
    CHECK(cut.error() == "Option \"dir\" expects a value.");
    // A `--` ends the options before the input too.
    auto const ended =
        parseVerbArguments(Run, std::vector<std::string_view> { "--", "app.wasm", "--dir", "/x" });
    REQUIRE(ended.has_value());
    CHECK(ended->values(VerbOption::Directory).empty());
    CHECK(ended->trailing == std::vector<std::string> { "--dir", "/x" });
}

TEST_CASE("VerbArguments.aVerbWithoutAnInput")
{
    static constexpr auto Options = std::to_array<VerbOption>(
        { VerbOption::Features, VerbOption::NoCache, VerbOption::Directory, VerbOption::CacheMaxBytes });
    static constexpr auto Serve =
        VerbSyntax { .verb = "plain", .options = Options, .operand = isoline::cli::OperandRule::None };
    auto const parse = [](std::vector<std::string_view> const& tokens) {
        return parseVerbArguments(Serve, tokens);
    };
    CHECK_FALSE(isoline::cli::verbOperands(Serve).has_value());
    CHECK(isoline::cli::verbOperands(Compile).has_value());

    auto const none = parse({});
    REQUIRE(none.has_value());
    CHECK(none->input.empty());
    CHECK(none->trailing.empty());

    auto const options = parse({ "--dir", "/a", "--features=wasm3", "--no-cache", "--dir=/b" });
    REQUIRE(options.has_value());
    CHECK(options->input.empty());
    CHECK(options->option(VerbOption::Features) == "wasm3");
    CHECK(options->isGiven(VerbOption::NoCache));
    CHECK(options->values(VerbOption::Directory) == std::vector<std::string> { "/a", "/b" });

    // Any other token is refused by name, and the options' own rules hold as for any verb.
    for (auto const& tokens: std::vector<std::vector<std::string_view>> {
             { "a.wasm" }, { "--no-cache", "a.wasm" }, { "a.wasm", "--no-cache" }, { "--", "a.wasm" } })
    {
        auto const refused = parse(tokens);
        REQUIRE_FALSE(refused.has_value());
        CAPTURE(refused.error());
        CHECK_FALSE(refused.error().empty());
    }
    CHECK_FALSE(parse({ "--unknown" }).has_value());
    CHECK_FALSE(parse({ "--features", "wasm9" }).has_value());
    CHECK_FALSE(parse({ "--cache-max-bytes", "0" }).has_value());
}
