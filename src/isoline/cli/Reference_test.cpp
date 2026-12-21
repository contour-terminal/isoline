// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/IsolineApp.hpp>
#include <isoline/cli/Reference.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::cli::renderReferenceBlock;

namespace
{

/// The block @p name, which must exist.
/// @param name A name of ReferenceBlocks.
/// @return Its Markdown.
[[nodiscard]] std::string block(std::string_view name)
{
    auto rendered = renderReferenceBlock(name);
    REQUIRE(rendered.has_value());
    return *std::move(rendered);
}

/// @p text with every run of whitespace one space, so that text wrapped to a width compares with the same
/// text unwrapped.
/// @param text The text.
/// @return It, collapsed.
[[nodiscard]] std::string collapsed(std::string_view text)
{
    auto result = std::string {};
    for (auto const word: text | std::views::split(' '))
        for (auto const line: word | std::views::split('\n'))
            if (!std::string_view { line }.empty())
                result += std::format("{}{}", result.empty() ? "" : " ", std::string_view { line });
    return result;
}

/// An environment that holds no variable.
class EmptyEnvironment final: public core::Environment
{
  public:
    [[nodiscard]] std::optional<std::string> get(std::string_view) const override { return std::nullopt; }
};

/// What `isoline help` prints.
/// @return The help.
[[nodiscard]] std::string helpText()
{
    auto const environment = EmptyEnvironment {};
    auto files = isoline::cli::testing::MemoryFiles {};
    auto output = std::ostringstream {};
    auto diagnostics = std::ostringstream {};
    auto runtime = isoline::cli::ToolRuntime {};
    auto tool = isoline::cli::testing::ToolEnvironmentFixture {};
    auto app = isoline::cli::IsolineApp { environment,
                                          files,
                                          isoline::cli::IsolineApp::Streams { .output = output,
                                                                              .diagnostics = diagnostics },
                                          runtime,
                                          tool.environment,
                                          isoline::text::TextLimits {},
                                          isoline::cli::Verbs };
    auto arguments = std::vector<char const*> { "isoline", "help" };
    REQUIRE(app.run(static_cast<int>(arguments.size()), arguments.data()) == 0);
    return output.str();
}

} // namespace

TEST_CASE("Reference.everyVerbListed")
{
    auto const verbs = block("cli-verbs");
    for (auto const& verb: isoline::cli::Verbs)
    {
        CAPTURE(verb.name);
        CHECK(verbs.contains(std::format("| `{}` | {} |", verb.name, verb.help)));
        for (auto const option: verb.options)
            CHECK(verbs.contains(std::format("`--{}`", isoline::cli::rowOf(option).name)));
    }
}

TEST_CASE("Reference.everyOptionListed")
{
    auto const options = block("cli-options");
    for (auto const& row: isoline::cli::VerbOptions)
    {
        CAPTURE(row.name);
        CHECK(options.contains(std::format("`--{}", row.name)));
        CHECK(options.contains(row.help));
        for (auto const choice: row.choices)
            CHECK(options.contains(std::format("`{}`", choice)));
    }
    for (auto const& choice: isoline::cli::FeatureChoices)
        CHECK(options.contains(std::format("`{}`", choice.name)));
}

TEST_CASE("Reference.everyRowHasItsHeadersCells")
{
    // A `|` in a cell that is not escaped would split it: each row has as many cell edges as its header.
    auto const edgesOf = [](std::string_view line) {
        auto edges = 0;
        for (auto const index: std::views::iota(std::size_t { 0 }, line.size()))
            if (line[index] == '|' && (index == 0 || line[index - 1] != '\\'))
                ++edges;
        return edges;
    };
    for (auto const name: isoline::cli::ReferenceBlocks)
    {
        CAPTURE(name);
        auto const text = block(name);
        auto lines = text | std::views::split('\n')
                     | std::views::transform([](auto const& line) { return std::string_view { line }; })
                     | std::views::filter([](std::string_view line) { return !line.empty(); });
        auto const header = edgesOf(*lines.begin());
        for (auto const line: lines)
        {
            CAPTURE(line);
            CHECK(edgesOf(line) == header);
        }
    }
}

TEST_CASE("Reference.unknownBlockRefused")
{
    auto const rendered = renderReferenceBlock("cli-nothing");
    REQUIRE_FALSE(rendered.has_value());
    CHECK(rendered.error().contains("cli-nothing"));
}

TEST_CASE("Reference.everyBlockEndsInANewline")
{
    for (auto const name: isoline::cli::ReferenceBlocks)
    {
        CAPTURE(name);
        CHECK(block(name).ends_with('\n'));
    }
}

TEST_CASE("Reference.matchesHelp")
{
    auto const help = collapsed(helpText());
    for (auto const& verb: isoline::cli::Verbs)
    {
        CAPTURE(verb.name);
        CHECK(help.contains(collapsed(verb.help)));
    }
    for (auto const& row: isoline::cli::VerbOptions)
    {
        CAPTURE(row.name);
        CHECK(help.contains(collapsed(row.help)));
    }
}
