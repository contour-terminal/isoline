// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/compiler/CodeDump.hpp>
#include <isoline/compiler/CodeMap.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

using isoline::binary::NameAssoc;
using isoline::compiler::codeMapOf;
using isoline::compiler::CodeRegion;
using isoline::compiler::CodeRegionKind;
using isoline::compiler::CompiledCode;
using isoline::compiler::DumpFormat;
using isoline::compiler::DumpInput;
using isoline::compiler::findFunction;
using isoline::compiler::functionNamesOf;
using isoline::compiler::machine::OperatingSystemAbi;

namespace
{

/// A module with an import, named and unnamed functions, and a br_table, whose jump table is data in the
/// code.
constexpr auto Named = std::string_view { R"((module
  (import "host" "f" (func $host (param i32) (result i32)))
  (func $square (param i32) (result i32) (i32.mul (local.get 0) (local.get 0)))
  (func (result i32) (i32.const 7))
  (func $switch (param i32) (result i32)
    (block $c (block $b (block $a (br_table $a $b $c (local.get 0)))
      (return (i32.const 10))) (return (i32.const 20))) (i32.const 30)))
)" };

/// A compiled module and its function names.
struct Compiled
{
    CompiledCode code;
    std::vector<NameAssoc> names;
};

/// @p wat compiled for x86-64 under @p abi (the same on every host: a map does not run its code), with its
/// names.
[[nodiscard]] Compiled compiledOf(std::string_view wat, OperatingSystemAbi abi = OperatingSystemAbi::SystemV)
{
    auto const module = isoline::execution::testing::moduleOf(wat);
    auto config = isoline::execution::testing::configFor(
        isoline::compiler::machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
    config.target.abi = abi;
    auto const target = isoline::compiler::x86_64::X64Target::create(config.target);
    REQUIRE(target.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto compiled = isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(*module, {});
    REQUIRE(compiled.has_value());
    return Compiled { .code = std::move(*compiled), .names = functionNamesOf(module->module()) };
}

/// The kinds of @p map's regions, in its order.
[[nodiscard]] std::vector<CodeRegionKind> kindsOf(std::span<CodeRegion const> map)
{
    auto kinds = std::vector<CodeRegionKind> {};
    for (auto const& region: map)
        kinds.push_back(region.kind);
    return kinds;
}

} // namespace

TEST_CASE("CodeMap.coversTheCodeInOrder")
{
    auto const [code, names] = compiledOf(Named);
    auto const map = codeMapOf(code, names);
    using enum CodeRegionKind;
    CHECK(kindsOf(map)
          == std::vector { Pad,
                           Function,
                           Function,
                           Function,
                           Trampoline,
                           TrapExit,
                           EntryAdapter,
                           EntryAdapter,
                           EntryAdapter,
                           Pad,
                           TypedEntry,
                           Pad,
                           TypedEntry });
    // Adjacent, from the first byte to the last.
    auto next = uint32_t { 0 };
    for (auto const& region: map)
    {
        CHECK(region.offset == next);
        CHECK(region.size > 0);
        next = region.offset + region.size;
    }
    CHECK(next == code.code.size());
    // The artifact's own offsets, the imported function first in the index space.
    for (auto const codeIndex: std::views::iota(std::size_t { 0 }, code.functionOffsets.size()))
    {
        CHECK(map[1 + codeIndex].offset == code.functionOffsets[codeIndex]);
        CHECK(map[1 + codeIndex].functionIndex == codeIndex + 1);
        CHECK(map[6 + codeIndex].offset == code.adapterOffsets[codeIndex]);
        CHECK(map[6 + codeIndex].functionIndex == codeIndex + 1);
    }
    CHECK(map[4].offset == code.trampolineOffset);
    CHECK(map[5].offset == code.trapExitOffset);
    CHECK(code.trapExitOffset > code.trampolineOffset);
    // One typed entry per type, after its pad, named after the first function of the type: square's
    // (i32) -> i32, which switch shares, then func[2]'s () -> i32.
    CHECK(map[10].offset == code.typedEntryOffsets[0]);
    CHECK(map[10].offset == code.typedEntryOffsets[2]);
    CHECK(map[10].name == "square (typed entry)");
    CHECK(map[12].offset == code.typedEntryOffsets[1]);
    CHECK(map[12].name == "func[2] (typed entry)");
    CHECK(map[9].size < 2 * isoline::compiler::CallTargetAlignment);
}

TEST_CASE("CodeMap.coversTheCodeOfAModuleWithoutFunctions")
{
    // No function, no adapter and no typed entry: the pad ends where the trampoline starts, and the trap exit
    // runs to the end of the instructions.
    auto const [code, names] = compiledOf("(module)");
    REQUIRE(code.functionOffsets.empty());
    auto const map = codeMapOf(code, names);
    REQUIRE(kindsOf(map)
            == std::vector { CodeRegionKind::Pad, CodeRegionKind::Trampoline, CodeRegionKind::TrapExit });
    CHECK(map[0].offset == 0);
    CHECK(map[0].size == code.trampolineOffset);
    CHECK(map[1].offset == code.trampolineOffset);
    CHECK(map[2].offset == code.trapExitOffset);
    CHECK(map[2].offset + map[2].size == code.code.size());
}

TEST_CASE("CodeMap.endsWithTheUnwindTableWhereTheAbiHasOne")
{
    // Windows: the unwind table and the pad that aligns it follow the last typed entry, as data. A System V
    // module has none, and its last typed entry ends the code (CodeMap.coversTheCodeInOrder).
    auto const [code, names] = compiledOf(Named, OperatingSystemAbi::Windows);
    REQUIRE(code.unwindTableBytes > 0);
    auto const map = codeMapOf(code, names);
    REQUIRE(map.size() == 14);
    auto const& table = map.back();
    CHECK(table.kind == CodeRegionKind::UnwindTable);
    CHECK(table.name == "unwind table");
    CHECK(table.functionIndex == std::nullopt);
    CHECK(table.offset == map[12].offset + map[12].size); // right after the last typed entry
    CHECK(table.offset <= code.unwindTableOffset);
    CHECK(code.unwindTableOffset - table.offset < 16); // at most the alignment's pad before the table
    CHECK(table.offset + table.size == code.code.size());
    CHECK(code.unwindTableOffset + code.unwindTableBytes == code.code.size());
    // Its bytes are data: the dump decodes none of them, and a profiler names none.
    CHECK(isoline::compiler::contentOf(table.kind) == isoline::compiler::CodeRegionContent::Data);
    auto const selection = std::span { &table, 1 };
    auto const text = isoline::compiler::dumpText(
        DumpFormat::Assembly, DumpInput { .code = code, .map = map, .selection = selection });
    REQUIRE(text.has_value());
    INFO(*text);
    auto lines = std::vector<std::string_view> {};
    for (auto const line: std::views::split(std::string_view { *text }, '\n'))
        if (!line.empty())
            lines.emplace_back(line.begin(), line.end());
    REQUIRE(lines.size() > 1);
    CHECK(lines.front().starts_with("unwind table (unwind table, "));
    CHECK(std::ranges::all_of(lines | std::views::drop(1), [](std::string_view line) {
        return line.contains(" .long ") || line.contains(" .byte ");
    }));
}

TEST_CASE("CodeMap.namesFromTheNameSection")
{
    auto const [code, names] = compiledOf(Named);
    auto const map = codeMapOf(code, names);
    CHECK(map[0].name == "pad");
    CHECK(map[1].name == "square");
    CHECK(map[2].name == "func[2]"); // no name: its index
    CHECK(map[3].name == "switch");
    CHECK(map[4].name == "trampoline");
    CHECK(map[5].name == "trap exit");
    CHECK(map[6].name == "square (entry adapter)");
    CHECK(map[7].name == "func[2] (entry adapter)");
}

TEST_CASE("CodeMap.namesAreOneLine")
{
    auto const [code, ignored] = compiledOf(Named);
    // A name section may name a function with any UTF-8; a control character would break a perf map's line.
    auto const names =
        std::vector { NameAssoc { .index = 1, .name = "a\nb\tc\x7f" }, NameAssoc { .index = 3, .name = "" } };
    auto const map = codeMapOf(code, names);
    CHECK(map[1].name == "a?b?c?");
    CHECK(map[3].name == "func[3]"); // an empty name names nothing
}

TEST_CASE("CodeMap.aMalformedNameSectionNamesNothing")
{
    auto module = isoline::binary::Module {};
    CHECK(functionNamesOf(module).empty());
    module.customs.push_back(isoline::binary::CustomSection {
        .name = "name", .bytes = { std::byte { 0x01 }, std::byte { 0xff } } });
    CHECK(functionNamesOf(module).empty());
}

TEST_CASE("CodeMap.findsAFunctionByNameOrIndex")
{
    auto const [code, names] = compiledOf(Named);
    auto const map = codeMapOf(code, names);
    CHECK(findFunction(map, "square") == 1);
    CHECK(findFunction(map, "switch") == 3);
    CHECK(findFunction(map, "func[2]") == 2);
    CHECK(findFunction(map, "3") == 3);
    CHECK(findFunction(map, "0") == std::nullopt); // the import has no code
    CHECK(findFunction(map, "9") == std::nullopt);
    CHECK(findFunction(map, "3x") == std::nullopt);
    CHECK(findFunction(map, "+3") == std::nullopt);          // no sign
    CHECK(findFunction(map, "99999999999") == std::nullopt); // past a function index's 32 bits
    CHECK(findFunction(map, "") == std::nullopt);
    CHECK(findFunction(map, "trampoline") == std::nullopt); // a region, but no function
}

TEST_CASE("CodeMap.constantPoolsAreAligned")
{
    // A function's constant pool, at its end, starts at an 8-byte boundary, whatever its code before ends at:
    // its run of data (its constants, 8 bytes each) starts and ends on one.
    for (auto const adds: std::views::iota(0, 8))
    {
        INFO(adds << " additions");
        // The Spectre guard's clamp reads the pool's 0.
        auto wat = std::string { "(module (memory 1) (func (param i32) (result i32) (i32.load " };
        for ([[maybe_unused]] auto const add: std::views::iota(0, adds))
            wat.append("(i32.add ");
        wat.append("(local.get 0)");
        for ([[maybe_unused]] auto const add: std::views::iota(0, adds))
            wat.append(" (local.get 0))");
        wat.append(")))");
        auto const [code, names] = compiledOf(wat);
        REQUIRE_FALSE(code.dataRanges.empty());
        auto const& pool = code.dataRanges.back();
        CHECK(pool.offset % 8 == 0);
        CHECK(pool.size % 8 == 0);
    }
}

TEST_CASE("CodeMap.jumpTablesAreData")
{
    auto const [code, names] = compiledOf(Named);
    auto const map = codeMapOf(code, names);
    // One br_table of two labels and a default: its table holds an entry per label and the clamp's fallback
    // (the default's), each a 32-bit displacement, all within $switch.
    REQUIRE(code.dataRanges.size() == 1);
    auto const& table = code.dataRanges.front();
    CHECK(table.size == 3 * 4);
    CHECK(table.offset >= map[3].offset);
    CHECK(table.offset + table.size <= map[3].offset + map[3].size);
    // A module without a br_table has none.
    CHECK(compiledOf("(module (func (result i32) (i32.const 1)))").code.dataRanges.empty());
    // Under Windows the unwind table is data too: one more range, which its own region spans exactly.
    auto const [windows, windowsNames] = compiledOf(Named, OperatingSystemAbi::Windows);
    auto const windowsMap = codeMapOf(windows, windowsNames);
    REQUIRE(windows.dataRanges.size() == 2);
    CHECK(windows.dataRanges.front().size == table.size);
    CHECK(windows.dataRanges.back().offset == windowsMap.back().offset);
    CHECK(windows.dataRanges.back().size == windowsMap.back().size);
}

TEST_CASE("CodeDump.mapTextListsEveryRegion")
{
    auto const [code, names] = compiledOf(Named);
    auto const map = codeMapOf(code, names);
    auto const text = isoline::compiler::dumpText(DumpFormat::Map,
                                                  DumpInput { .code = code, .map = map, .selection = map });
    REQUIRE(text.has_value());
    CHECK(text->starts_with("offset    size      kind           index  name\n"
                            "00000000  16        pad            -      pad\n"));
    // A function's line names its function index, which --function=<index> selects it by: the import is 0.
    CHECK(text->contains(
        std::format("{:08x}  {:<8}  function       1      square\n", map[1].offset, map[1].size)));
    CHECK(text->contains("  function       2      func[2]\n"));
    CHECK(text->contains("  trap exit      -      trap exit\n"));
    CHECK(text->contains("  entry adapter  3      switch (entry adapter)\n"));
    for (auto const& region: map)
        if (region.functionIndex)
        {
            // The index a line shows selects that function (an adapter's, the function it enters).
            auto const found = findFunction(map, std::to_string(*region.functionIndex));
            REQUIRE(found.has_value());
            CHECK(map[*found].kind == CodeRegionKind::Function);
            CHECK(map[*found].functionIndex == region.functionIndex);
        }
    CHECK(std::ranges::count(*text, '\n') == static_cast<std::ptrdiff_t>(map.size() + 1));
}

TEST_CASE("CodeDump.hexTextShowsTheBytes")
{
    auto const [code, names] = compiledOf(Named);
    auto const map = codeMapOf(code, names);
    auto const selection = std::span { map }.subspan(0, 1); // the pad: sixteen zeros
    auto const text = isoline::compiler::dumpText(
        DumpFormat::Hex, DumpInput { .code = code, .map = map, .selection = selection });
    REQUIRE(text.has_value());
    CHECK(*text
          == "pad (pad, 0x0, 16 bytes):\n  00000000  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00\n");
    // A function's bytes, sixteen to a line, the last line short.
    auto const square = isoline::compiler::dumpText(
        DumpFormat::Hex,
        DumpInput { .code = code, .map = map, .selection = std::span { map }.subspan(1, 1) });
    REQUIRE(square.has_value());
    auto const lines = static_cast<std::size_t>(std::ranges::count(*square, '\n'));
    CHECK(lines == 1 + ((map[1].size + 15) / 16));
    CHECK(square->contains(std::format(
        "  {:08x}  {:02x} ", map[1].offset, std::to_integer<unsigned>(code.code[map[1].offset]))));
}

TEST_CASE("CodeDump.aCollectedDumpIsCapped")
{
    auto const [code, names] = compiledOf(Named);
    auto const map = codeMapOf(code, names);
    auto const input = DumpInput { .code = code, .map = map, .selection = map };
    auto const whole = isoline::compiler::dumpText(DumpFormat::Hex, input);
    REQUIRE(whole.has_value());
    // Exactly the text's bytes fit; one fewer refuses, the dump stopping at the line that would pass the cap.
    CHECK(isoline::compiler::dumpText(
              DumpFormat::Hex, input, isoline::compiler::DumpLimits { .maxBytes = whole->size() })
          == *whole);
    CHECK(isoline::compiler::dumpText(
              DumpFormat::Hex, input, isoline::compiler::DumpLimits { .maxBytes = whole->size() - 1 })
          == std::unexpected { isoline::compiler::DumpError::TooLarge });
    auto sink = isoline::compiler::StringDumpSink { isoline::compiler::DumpLimits { .maxBytes = 100 } };
    CHECK(isoline::compiler::dump(DumpFormat::Map, input, sink)
          == std::unexpected { isoline::compiler::DumpError::TooLarge });
    CHECK(sink.text().size() <= 100);
    CHECK(sink.text().ends_with('\n')); // whole lines only
}

namespace
{

/// A sink that refuses its @p refusing-th line.
class RefusingSink final: public isoline::compiler::IDumpSink
{
  public:
    explicit RefusingSink(std::size_t refusing) noexcept: _refusing { refusing } {}

    [[nodiscard]] std::expected<void, isoline::compiler::DumpError> write(std::string_view /*line*/) override
    {
        if (_lines++ == _refusing)
            return std::unexpected { isoline::compiler::DumpError::SinkRefused };
        return {};
    }

    [[nodiscard]] std::size_t lines() const noexcept { return _lines; }

  private:
    std::size_t _refusing;
    std::size_t _lines = 0;
};

} // namespace

TEST_CASE("CodeDump.aSinkRefusalStopsTheDump")
{
    auto const [code, names] = compiledOf(Named);
    auto const map = codeMapOf(code, names);
    auto const input = DumpInput { .code = code, .map = map, .selection = map };
    for (auto const& row: isoline::compiler::DumpFormats)
        for (auto const refusing: { std::size_t { 0 }, std::size_t { 1 }, std::size_t { 2 } })
        {
            INFO(row.name << " refusing line " << refusing);
            auto sink = RefusingSink { refusing };
            CHECK(isoline::compiler::dump(row.format, input, sink)
                  == std::unexpected { isoline::compiler::DumpError::SinkRefused });
            CHECK(sink.lines() == refusing + 1);
        }
}

TEST_CASE("CodeDump.formatsAreNamedByTheirRows")
{
    CHECK(isoline::compiler::describe(isoline::compiler::DumpError::TooLarge) == "the dump exceeds its cap");
    CHECK(isoline::compiler::dumpFormatNamed("map") == DumpFormat::Map);
    CHECK(isoline::compiler::dumpFormatNamed("hex") == DumpFormat::Hex);
    CHECK(isoline::compiler::dumpFormatNamed("elf") == std::nullopt);
}
