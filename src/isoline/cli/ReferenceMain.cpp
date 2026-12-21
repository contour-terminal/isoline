// SPDX-License-Identifier: Apache-2.0
//
// isoline_cli_reference <block>: prints one block of the tool's reference
// (isoline::cli::renderReferenceBlock), for scripts/check-generated-blocks.py, which holds docs/cli.md's
// blocks to it. Built with the tool, never installed.

#include <cstdio>
#include <cstdlib>
#include <print>
#include <span>
#include <string_view>

#include <isoline/cli/Reference.hpp>

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) }.subspan(1);
    if (arguments.size() != 1)
    {
        std::println(stderr, "usage: isoline_cli_reference <block>");
        return EXIT_FAILURE;
    }
    auto const block = isoline::cli::renderReferenceBlock(std::string_view { arguments[0] });
    if (!block)
    {
        std::println(stderr, "isoline_cli_reference: {}", block.error());
        return EXIT_FAILURE;
    }
    std::print("{}", *block);
    return EXIT_SUCCESS;
}
