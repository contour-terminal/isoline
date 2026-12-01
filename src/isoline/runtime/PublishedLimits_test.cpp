// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <initializer_list>
#include <istream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>

using isoline::runtime::LimitTable;
using isoline::runtime::PollSiteTable;
using isoline::runtime::StepChargeTable;
using isoline::runtime::StoreLimits;

namespace
{

/// The embedding guide, whose generated blocks the tables must match.
constexpr auto EmbeddingGuide = std::string_view { ISOLINE_SOURCE_DIR "/docs/embedding.md" };

/// The interpreter's guide, whose bounds block the interpreter's constants must match.
constexpr auto InterpreterGuide = std::string_view { ISOLINE_SOURCE_DIR "/docs/interpreter.md" };

/// The compiler's guide, whose generated block the compiler's published constants must match.
constexpr auto CompilerGuide = std::string_view { ISOLINE_SOURCE_DIR "/docs/compiler.md" };

/// The lines of @p stream, read line by line: slurped through an istreambuf_iterator instead, GCC 14's
/// release build reports a potential null dereference of the stream buffer.
/// @return Each line, without its line feed, or its carriage return where a checkout gave it one.
std::vector<std::string> linesOf(std::istream& stream)
{
    auto lines = std::vector<std::string> {};
    auto line = std::string {};
    while (std::getline(stream, line))
    {
        if (line.ends_with('\r'))
            line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

/// The lines between `<!-- name:begin -->` and `<!-- name:end -->` of @p lines.
/// @return Them; nothing unless both markers stand on lines of their own, once each, in that order.
std::optional<std::vector<std::string>> blockOf(std::vector<std::string> const& lines, std::string_view name)
{
    auto const begin = std::format("<!-- {}:begin -->", name);
    auto const end = std::format("<!-- {}:end -->", name);
    auto const first = std::ranges::find(lines, begin);
    auto const last = std::ranges::find(lines, end);
    if (first == lines.end() || last == lines.end() || last < first || std::ranges::count(lines, begin) != 1
        || std::ranges::count(lines, end) != 1)
        return std::nullopt;
    return std::vector<std::string>(std::next(first), last);
}

/// A limit's default as the guide reads it: the number and unit, or "unlimited" for the 2^64 - 1
/// that means no limit (StoreLimits::maxSteps).
std::string defaultOf(uint64_t value, std::string_view unit)
{
    if (value == std::numeric_limits<uint64_t>::max())
        return "unlimited";
    return std::format("{} {}", value, unit);
}

/// The limits block: one line per LimitTable row, with its default from StoreLimits {}.
std::vector<std::string> limitLines()
{
    auto lines = std::vector<std::string> {};
    auto const defaults = StoreLimits {};
    for (auto const& row: LimitTable)
        lines.push_back(
            std::format("- `{}` ({}): {}", row.field, row.name, defaultOf(row.value(defaults), row.unit)));
    return lines;
}

/// The poll-sites block: one line per PollSiteTable row, with what a poll there charges.
std::vector<std::string> pollSiteLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const& row: PollSiteTable)
        lines.push_back(std::format("- **{}** ({}): {}.",
                                    row.name,
                                    StepChargeTable[static_cast<std::size_t>(row.charge)].name,
                                    row.rule));
    return lines;
}

/// The compile-limits block: one line per api::CompileLimitTable row, with its unit.
std::vector<std::string> compileLimitLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const& row: isoline::api::CompileLimitTable)
        lines.push_back(std::format("- **{}** ({}): {}.", row.name, row.unit, row.rule));
    return lines;
}

/// The native-stack block: the compiled engine's x86-64 frame rule, the published reserves, and the stack
/// requiredNativeStack() asks of the default limits.
std::vector<std::string> nativeStackLines()
{
    auto const rule = isoline::compiler::x86_64::X64FrameRule;
    return {
        std::format("- `bytesPerStackValue` (x86-64): {} bytes per Wasm stack value",
                    rule.bytesPerStackValue),
        std::format("- `frameOverhead` (x86-64): {} bytes per call", rule.frameOverhead),
        std::format("- `StubReserve`: {} bytes", isoline::execution::StubReserve),
        std::format("- `NestedInvocationBytes`: {} bytes per nested invocation",
                    isoline::execution::NestedInvocationBytes),
        std::format("- `EntryOverheadBytes`: {} bytes", isoline::execution::EntryOverheadBytes),
        std::format("- `requiredNativeStack()` of the default limits (x86-64): {} bytes",
                    isoline::execution::requiredNativeStack(rule, StoreLimits {})),
    };
}

/// One published bound of the interpreter: its name, its value and its unit.
struct InterpreterBound
{
    std::string_view name; ///< The constant, as the code spells it.
    uint64_t value;        ///< Its value.
    std::string_view unit; ///< What it counts.
};

/// The interpreter's published bounds, in the order docs/interpreter.md lists them.
constexpr auto InterpreterBounds = std::to_array<InterpreterBound>({
    { "interpreter::MaxWordsPerBodyUnit",
      isoline::interpreter::MaxWordsPerBodyUnit,
      "code words per body unit" },
    { "interpreter::FunctionOverheadWords",
      isoline::interpreter::FunctionOverheadWords,
      "code words per function" },
    { "interpreter::BranchTableEntryWords",
      isoline::interpreter::BranchTableEntryWords,
      "code words per br_table label" },
    { "interpreter::WorkPerBodyUnit",
      isoline::interpreter::WorkPerBodyUnit,
      "stack entries of work per body unit" },
    { "interpreter::FirstChunkSlots", isoline::interpreter::FirstChunkSlots, "slots" },
    { "interpreter::MaximumGrownChunkSlots", isoline::interpreter::MaximumGrownChunkSlots, "slots" },
    { "interpreter::SlotBytesPerValue", isoline::interpreter::SlotBytesPerValue, "bytes per stack value" },
    { "api::LoadLimits::maxCompileBytes", isoline::api::LoadLimits {}.maxCompileBytes, "bytes by default" },
});

/// The interpreter's bounds block: one line per InterpreterBounds row.
std::vector<std::string> interpreterBoundLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const& row: InterpreterBounds)
        lines.push_back(std::format("- `{}`: {} {}", row.name, row.value, row.unit));
    return lines;
}

/// One published constant of the compiler: its name, its value and its unit, and what it bounds.
struct CompilerConstant
{
    std::string name;
    uint64_t value;
    std::string_view unit;
    std::string rule;
};

/// The compiler-constants block: one line per published constant of the compiler, with its value.
std::vector<std::string> compilerConstantLines()
{
    auto const limits = isoline::compiler::CompileLimits {};
    auto constants = std::vector<CompilerConstant> {};
    for (auto const& row: isoline::compiler::CompileWeights)
        for (auto const [column, architecture]:
             core::views::enumerate(isoline::compiler::CompileArchitectureNames))
            constants.push_back(CompilerConstant {
                .name = std::format("CompileWeights {} ({})", row.name, architecture),
                .value = row.bytesPerUnit[static_cast<std::size_t>(column)],
                .unit = "bytes per unit",
                .rule = std::format("the compile memory a unit of the class reserves, measured on {}",
                                    row.measuredBy) });
    for (auto const [column, architecture]:
         core::views::enumerate(isoline::compiler::CompileArchitectureNames))
        constants.push_back(CompilerConstant {
            .name = std::format("CompileFunctionOverheadBytes ({})", architecture),
            .value = isoline::compiler::CompileFunctionOverheadBytes[static_cast<std::size_t>(column)],
            .unit = "bytes",
            .rule = "what every function reserves besides, however small its body" });
    constants.insert(
        constants.end(),
        {
            { .name = "CompileLiveInEntryBytes",
              .value = isoline::compiler::CompileLiveInEntryBytes,
              .unit = "bytes per live-in entry",
              .rule =
                  "what each value live into a block reserves past its function's bound, as liveness finds "
                  "it" },
            { .name = "artifactBytesFloor",
              .value = limits.artifactBytesFloor,
              .unit = "bytes",
              .rule = "the code cap of the smallest function, its entry adapter included" },
            { .name = "artifactBytesCeiling",
              .value = limits.artifactBytesCeiling,
              .unit = "bytes",
              .rule = "the hard ceiling on a function's code cap, whatever its shape derives" },
        });
    for (auto const& row: isoline::compiler::ArtifactExpansionTable)
        for (auto const& [term, value, unit]:
             { std::tuple { "bytesPerUnit", uint64_t { row.bytesPerUnit }, "bytes per body unit" },
               std::tuple { "bytesPerLocal",
                            uint64_t { row.bytesPerLocal },
                            "bytes per parameter, result or local" } })
            constants.push_back(
                CompilerConstant { .name = std::format("ArtifactExpansionTable {} {}", row.name, term),
                                   .value = value,
                                   .unit = unit,
                                   .rule = "a function's code cap past the floor, per its shape" });
    auto lines = std::vector<std::string> {};
    for (auto const& constant: constants)
        lines.push_back(
            std::format("- `{}`: {} {}, {}.", constant.name, constant.value, constant.unit, constant.rule));
    return lines;
}

/// The lines as one text, for a failure's message: what to paste into the guide.
std::string joined(std::vector<std::string> const& lines)
{
    auto text = std::string {};
    for (auto const& line: lines)
        text += line + '\n';
    return text;
}

} // namespace

TEST_CASE("PublishedLimits.docsMatchTables")
{
    auto file = std::ifstream { std::string { EmbeddingGuide } };
    REQUIRE(file.is_open());
    auto const lines = linesOf(file);
    struct Block
    {
        std::string_view name;
        std::vector<std::string> expected;
    };
    for (auto const& [name, expected]: { Block { "limits", limitLines() },
                                         Block { "poll-sites", pollSiteLines() },
                                         Block { "compile-limits", compileLimitLines() },
                                         Block { "native-stack", nativeStackLines() } })
    {
        INFO("block " << name << " of " << EmbeddingGuide << " should read:\n" << joined(expected));
        auto const block = blockOf(lines, name);
        REQUIRE(block.has_value());
        CHECK(*block == expected);
    }
}

TEST_CASE("PublishedLimits.interpreterBoundsMatchDocs")
{
    auto file = std::ifstream { std::string { InterpreterGuide } };
    REQUIRE(file.is_open());
    auto const expected = interpreterBoundLines();
    INFO("block interpreter-bounds of " << InterpreterGuide << " should read:\n" << joined(expected));
    auto const block = blockOf(linesOf(file), "interpreter-bounds");
    REQUIRE(block.has_value());
    CHECK(*block == expected);
}

TEST_CASE("PublishedLimits.compilerConstantsMatchDocs")
{
    auto file = std::ifstream { std::string { CompilerGuide } };
    REQUIRE(file.is_open());
    auto const lines = linesOf(file);
    auto const expected = compilerConstantLines();
    INFO("block compiler-constants of " << CompilerGuide << " should read:\n" << joined(expected));
    auto const block = blockOf(lines, "compiler-constants");
    REQUIRE(block.has_value());
    CHECK(*block == expected);
}
