// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/Reference.hpp>

#include <algorithm>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include <isoline/cli/LaunchArguments.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>

namespace isoline::cli
{

namespace
{

    /// @p text as a Markdown table cell: a `|` would end the cell.
    /// @param text The text.
    /// @return It, each `|` escaped.
    [[nodiscard]] std::string cell(std::string_view text)
    {
        auto escaped = std::string {};
        for (auto const character: text)
        {
            if (character == '|')
                escaped += '\\';
            escaped += character;
        }
        return escaped;
    }

    /// How the reference spells @p row: its long name, its short one if it has one, and its value.
    /// @param row The option's row.
    /// @return `--name VALUE` or `-n`, `--name VALUE`, as code.
    [[nodiscard]] std::string spelling(VerbOptionRow const& row)
    {
        auto const value = row.placeholder.empty() ? std::string {} : std::format(" {}", row.placeholder);
        if (row.shortName == '\0')
            return std::format("`--{}{}`", row.name, value);
        return std::format("`-{}{}`, `--{}{}`", row.shortName, value, row.name, value);
    }

    /// The values @p row accepts, each as code, or "any" where its choices are open.
    /// @param row The option's row.
    /// @return The values.
    [[nodiscard]] std::string choices(VerbOptionRow const& row)
    {
        if (row.kind == OptionKind::Flag)
            return "none: a flag";
        if (row.choices.empty())
            return "any";
        auto text = std::string {};
        for (auto const choice: row.choices)
            text += std::format("{}`{}`", text.empty() ? "" : ", ", choice);
        return text;
    }

    /// One line per verb: its name, what it does, and the options it takes.
    /// @return The `cli-verbs` block.
    [[nodiscard]] std::string verbsBlock()
    {
        auto text = std::string { "| Verb | What it does | Options |\n| --- | --- | --- |\n" };
        for (auto const& verb: Verbs)
        {
            auto options = std::string {};
            for (auto const option: verb.options)
                options += std::format("{}`--{}`", options.empty() ? "" : ", ", rowOf(option).name);
            text += std::format("| `{}` | {} | {} |\n", verb.name, cell(verb.help), options);
        }
        return text;
    }

    /// One line per option: how it is spelled, the values it accepts, its default, the verbs that take it,
    /// and what it does.
    /// @return The `cli-options` block.
    [[nodiscard]] std::string optionsBlock()
    {
        auto text = std::string { "| Option | Values | Default | Verbs | What it does |\n"
                                  "| --- | --- | --- | --- | --- |\n" };
        for (auto const& row: VerbOptions)
        {
            auto verbs = std::string {};
            for (auto const& verb: Verbs)
                if (std::ranges::contains(verb.options, row.option))
                    verbs += std::format("{}`{}`", verbs.empty() ? "" : ", ", verb.name);
            auto const defaultValue =
                row.defaultValue.empty() ? std::string { "none" } : std::format("`{}`", row.defaultValue);
            text += std::format("| {} | {} | {} | {} | {} |\n",
                                cell(spelling(row)),
                                cell(choices(row)),
                                cell(defaultValue),
                                verbs,
                                cell(row.help));
        }
        return text;
    }

    /// One line per key of a launch of `debug`.
    /// @return The `launch-keys` block.
    [[nodiscard]] std::string launchKeysBlock()
    {
        auto text = std::string { "| Key | Value | Without it | What it means | Example |\n"
                                  "| --- | --- | --- | --- | --- |\n" };
        for (auto const& each: describeLaunchKeys())
            text += std::format("| `{}` | {} | {} | {} | `{}` |\n",
                                each.key,
                                cell(each.type),
                                cell(each.fallback),
                                cell(each.does),
                                cell(std::format("\"{}\": {}", each.key, each.example)));
        return text;
    }

    /// One row of ReferenceBlocks' renderers: a block's name and what writes it.
    struct ReferenceRenderer
    {
        std::string_view block;  ///< The block's name.
        std::string (*render)(); ///< What writes it.
    };

    /// What writes each block, in ReferenceBlocks' order.
    constexpr auto ReferenceRenderers = std::to_array<ReferenceRenderer>({
        { .block = "cli-verbs", .render = &verbsBlock },
        { .block = "cli-options", .render = &optionsBlock },
        { .block = "launch-keys", .render = &launchKeysBlock },
    });

    static_assert(std::ranges::equal(ReferenceRenderers, ReferenceBlocks, {}, &ReferenceRenderer::block),
                  "ReferenceRenderers must hold one row per name of ReferenceBlocks, in its order");

} // namespace

std::expected<std::string, std::string> renderReferenceBlock(std::string_view block)
{
    auto const renderer = std::ranges::find(ReferenceRenderers, block, &ReferenceRenderer::block);
    if (renderer == ReferenceRenderers.end())
        return std::unexpected { std::format("no reference block is named '{}'", block) };
    return renderer->render();
}

} // namespace isoline::cli
