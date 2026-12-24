// SPDX-License-Identifier: Apache-2.0
//
// isoline_doc_tables envelope | payload-sections | exit-codes
//
// Prints a table of docs/cache.md or docs/cli.md as markdown, generated from the rows the code reads:
// `envelope` the fixed fields of an object's envelope (cache::EnvelopeFields), `payload-sections` the
// sections of its payload (object::PayloadSections), `exit-codes` the tool's exit statuses (cli::Refusals).
// The `cache-doc-current` lint (tests/cache-doc/CheckDocs.cmake) runs it and diffs the output against the
// block of the document that carries the same name, so a row added to a table is a lint failure until the
// document says it.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <format>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/cache/Envelope.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/object/Sections.hpp>

namespace
{

/// What a table is called on the command line, and the function that prints it.
struct TableRow
{
    std::string_view name;  ///< The table's name, as the command line and the document's markers spell it.
    std::string (*print)(); ///< Its markdown, without the markers.
};

/// @return The envelope's fixed fields, one row each, in the order they lie in an object.
std::string envelopeTable()
{
    auto table = std::string { "| Offset | Bytes | Field | Holds |\n| --- | --- | --- | --- |\n" };
    for (auto const& row: isoline::cache::EnvelopeFields)
        table += std::format("| {} | {} | {} | {} |\n",
                             row.offset,
                             row.bytes,
                             row.name,
                             row.use == isoline::cache::EnvelopeFieldUse::Value ? "a value" : "zero");
    return table;
}

/// @return The payload's sections, one row each, by the id they carry on the wire.
std::string payloadSectionsTable()
{
    auto table = std::string { "| Id | Section |\n| --- | --- |\n" };
    for (auto const& row: isoline::object::PayloadSections)
        table += std::format("| {} | {} |\n", std::to_underlying(row.id), row.name);
    return table;
}

/// @return The exit statuses, one row per refusal and one for success: docs/cli.md's table, row for row.
std::string exitCodesTable()
{
    auto table =
        std::format("| Status | Refusal |\n| --- | --- |\n| 0 | {} |\n", isoline::cli::SuccessMeaning);
    for (auto const& row: isoline::cli::Refusals)
        table += std::format("| {} | {} |\n", static_cast<int>(row.exitCode), row.meaning);
    return table;
}

inline constexpr auto Tables =
    std::to_array<TableRow>({ { .name = "envelope", .print = envelopeTable },
                              { .name = "payload-sections", .print = payloadSectionsTable },
                              { .name = "exit-codes", .print = exitCodesTable } });

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) }.subspan(1);
    if (arguments.size() != 1)
    {
        std::println(stderr, "usage: isoline_doc_tables envelope | payload-sections | exit-codes");
        return 2;
    }
    auto const row = std::ranges::find(Tables, std::string_view { arguments[0] }, &TableRow::name);
    if (row == Tables.end())
    {
        std::println(stderr, "isoline_doc_tables: no table named '{}'", arguments[0]);
        return 2;
    }
    std::print("{}", row->print());
    return 0;
}
