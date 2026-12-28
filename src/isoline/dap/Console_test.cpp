// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string_view>
#include <vector>

#include <isoline/dap/detail/Console.hpp>

using isoline::dap::detail::consoleHelp;
using isoline::dap::detail::ConsoleVerb;
using isoline::dap::detail::readConsoleLine;

TEST_CASE("dap.Console: a line is an expression, or a command that begins with a colon", "[dap]")
{
    struct Row
    {
        std::string_view line;
        ConsoleVerb verb;
        std::string_view expression;
    };
    for (auto const& row: std::vector<Row> {
             { .line = "a.b", .verb = ConsoleVerb::Show, .expression = "a.b" },
             { .line = " a", .verb = ConsoleVerb::Show, .expression = " a" },
             { .line = "", .verb = ConsoleVerb::Show, .expression = "" },
             { .line = "raw", .verb = ConsoleVerb::Show, .expression = "raw" },
             { .line = ":raw a.b", .verb = ConsoleVerb::Raw, .expression = "a.b" },
             { .line = "  :explain\ta", .verb = ConsoleVerb::Explain, .expression = "a" },
             { .line = ":help", .verb = ConsoleVerb::Help, .expression = "" },
             { .line = ":help \n", .verb = ConsoleVerb::Help, .expression = "" },
         })
    {
        CAPTURE(row.line);
        auto const read = readConsoleLine(row.line);
        REQUIRE(read.has_value());
        CHECK(read->verb == row.verb);
        CHECK(read->expression == row.expression);
    }
}

TEST_CASE("dap.Console: a command that is none, or wrong, says so", "[dap]")
{
    struct Row
    {
        std::string_view line;
        std::string_view error;
    };
    for (auto const& row: std::vector<Row> {
             { .line = ":rawa", .error = "there is no command `:rawa`; `:help` shows those there are" },
             { .line = ":", .error = "there is no command `:`; `:help` shows those there are" },
             { .line = ":a\x01", .error = "there is no command `:a?`; `:help` shows those there are" },
             { .line = ":raw  ", .error = "`:raw` needs an expression behind it" },
             { .line = ":help me", .error = "nothing goes behind `:help`" },
         })
    {
        CAPTURE(row.line);
        auto const read = readConsoleLine(row.line);
        REQUIRE(!read.has_value());
        CHECK(read.error() == row.error);
    }
}

TEST_CASE("dap.Console: the help has every command", "[dap]")
{
    CHECK(consoleHelp()
          == "EXPRESSION: shows what it is\n"
             ":explain EXPRESSION: tells which rule shows a value, and why another does not\n"
             ":raw EXPRESSION: shows a value as its language has it, without a rule\n"
             ":help: shows this");
}
