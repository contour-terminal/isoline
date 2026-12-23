// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

using namespace isoline::dwarf;
using namespace isoline::dwarf::testing;

namespace
{

constexpr auto Statement = LineFlags::IsStatement;
constexpr auto DeadAddress = uint64_t { 0xffff'ffff };

/// The opcodes of a line program, written one after another. The special ones are those of HeaderOptions:
/// from 13 on, 14 lines from -5 on.
class Program
{
  public:
    Program& special(uint8_t addressAdvance, int lineAdvance)
    {
        _bytes.u8(static_cast<uint8_t>(13 + (14 * addressAdvance) + lineAdvance + 5));
        return *this;
    }
    Program& copy() { return op(1); }
    Program& advancePc(uint64_t count) { return op(2, count); }
    Program& advanceLine(int64_t distance)
    {
        _bytes.u8(3).sleb(distance);
        return *this;
    }
    Program& setFile(uint64_t file) { return op(4, file); }
    Program& setColumn(uint64_t column) { return op(5, column); }
    Program& negateStatement() { return op(6); }
    Program& setBasicBlock() { return op(7); }
    Program& constAddPc() { return op(8); }
    Program& fixedAdvancePc(uint16_t distance)
    {
        _bytes.u8(9).u16(distance);
        return *this;
    }
    Program& setPrologueEnd() { return op(10); }
    Program& setEpilogueBegin() { return op(11); }
    Program& setIsa(uint64_t isa) { return op(12, isa); }
    Program& endSequence() { return extended(1); }
    Program& setAddress(uint64_t address, std::size_t size = 4)
    {
        return extended(2, Bytes {}.word(address, size));
    }
    Program& extended(uint8_t opcode, Bytes const& operands = {})
    {
        _bytes.u8(0).uleb(operands.size() + 1).u8(opcode).append(operands);
        return *this;
    }
    Program& raw(std::initializer_list<uint8_t> bytes)
    {
        _bytes.raw(bytes);
        return *this;
    }

    [[nodiscard]] Bytes const& bytes() const noexcept { return _bytes; }

  private:
    Program& op(uint8_t opcode)
    {
        _bytes.u8(opcode);
        return *this;
    }
    Program& op(uint8_t opcode, uint64_t operand)
    {
        _bytes.u8(opcode).uleb(operand);
        return *this;
    }

    Bytes _bytes;
};

/// What a line table's header says.
struct HeaderOptions
{
    uint16_t version = 5;
    std::optional<uint16_t> unitVersion {}; ///< That of the unit, if it is another.
    uint8_t addressSize = 4;
    uint8_t segmentSize = 0;
    uint8_t instructionLength = 1;
    uint8_t operationsPerInstruction = 1;
    uint8_t defaultIsStatement = 1;
    int8_t lineBase = -5;
    uint8_t lineRange = 14;
    std::vector<uint8_t> operandCounts { 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1 };
    std::optional<uint8_t> opcodeBase {}; ///< Else one more than operandCounts has.
    int lengthError = 0;                  ///< Added to the length of the whole table.
    int headerLengthError = 0;            ///< Added to the length of the header.
};

/// The tables of version 5: one directory, /build, and one file, main.c.
[[nodiscard]] Bytes defaultTables()
{
    auto tables = Bytes {};
    tables.u8(1).uleb(1).uleb(std::to_underlying(Form::String)).uleb(1).string("/build");
    tables.u8(2).uleb(1).uleb(std::to_underlying(Form::String));
    tables.uleb(2).uleb(std::to_underlying(Form::Udata));
    return tables.uleb(1).string("main.c").uleb(0);
}

/// The tables of version 4: a directory, include, and the files main.c, a.h in include and /abs/b.h.
[[nodiscard]] Bytes legacyTables()
{
    auto tables = Bytes {};
    tables.string("include").u8(0);
    tables.string("main.c").uleb(0).uleb(0).uleb(0);
    tables.string("a.h").uleb(1).uleb(1234).uleb(99);
    return tables.string("/abs/b.h").uleb(1).uleb(0).uleb(0).u8(0);
}

/// Writes a line table into .debug_line.
void writeTable(SectionBuilder& builder,
                HeaderOptions const& options,
                Bytes const& tables,
                Bytes const& program)
{
    auto header = Bytes {};
    header.u8(options.instructionLength).u8(options.operationsPerInstruction).u8(options.defaultIsStatement);
    header.u8(static_cast<uint8_t>(options.lineBase)).u8(options.lineRange);
    header.u8(options.opcodeBase.value_or(static_cast<uint8_t>(options.operandCounts.size() + 1)));
    for (auto const count: options.operandCounts)
        header.u8(count);
    header.append(tables);

    auto content = Bytes {};
    content.u16(options.version);
    if (options.version >= 5)
        content.u8(options.addressSize).u8(options.segmentSize);
    content.u32(static_cast<uint64_t>(int64_t { header.size() } + options.headerLengthError));
    content.append(header).append(program);
    builder.section(SectionId::Line)
        .u32(static_cast<uint64_t>(int64_t { content.size() } + options.lengthError))
        .append(content);
}

/// The debug information of one unit with one line table.
class Fixture
{
  public:
    Fixture(HeaderOptions const& options,
            Bytes const& tables,
            Program const& program,
            Limits const& limits = {}):
        _info { open(options, tables, program.bytes(), limits) }
    {
    }

    /// The unit's line table.
    [[nodiscard]] Expected<LineTable> table() const { return LineTable::of(_info->units().front()); }

    [[nodiscard]] DebugInfo const& info() const { return *_info; }

  private:
    [[nodiscard]] Expected<DebugInfo> open(HeaderOptions const& options,
                                           Bytes const& tables,
                                           Bytes const& program,
                                           Limits const& limits)
    {
        _builder.abbreviation(1,
                              Tag::CompileUnit,
                              HasChildren::No,
                              { { .name = At::StmtList, .form = Form::SecOffset },
                                { .name = At::CompDir, .form = Form::String } });
        _builder.unit(
            { .version = options.unitVersion.value_or(options.version), .addressSize = options.addressSize });
        _builder.entry(1, Bytes {}.u32(0).string("/work"));
        writeTable(_builder, options, tables, program);
        return DebugInfo::of(_builder.sections(), limits);
    }

    SectionBuilder _builder;
    Expected<DebugInfo> _info;
};

/// All rows up to the end or a failure.
struct Rows
{
    std::vector<LineRow> rows;
    std::optional<Error> error {};
};

[[nodiscard]] Rows collect(LineCursor cursor)
{
    auto result = Rows {};
    while (true)
    {
        auto const row = cursor.next();
        if (!row.has_value())
        {
            result.error = row.error();
            // It stays with its failure.
            auto const again = cursor.next();
            CHECK((!again.has_value() && again.error() == row.error()));
            return result;
        }
        if (!row->has_value())
        {
            CHECK(cursor.next() == Expected<std::optional<LineRow>> { std::nullopt });
            return result;
        }
        result.rows.push_back(**row);
    }
}

/// The rows of @p program below the default header.
[[nodiscard]] Rows run(Program const& program, HeaderOptions const& options = {})
{
    auto const fixture = Fixture { options, defaultTables(), program };
    auto const table = fixture.table();
    REQUIRE(table.has_value());
    return collect(table->rows());
}

/// The rows of @p program, which must end well.
[[nodiscard]] std::vector<LineRow> rowsOf(Program const& program, HeaderOptions const& options = {})
{
    auto result = run(program, options);
    CHECK(result.error == std::nullopt);
    return std::move(result.rows);
}

/// Why the header of a table cannot be read.
[[nodiscard]] std::optional<ErrorCode> refusal(HeaderOptions const& options,
                                               Bytes const& tables = defaultTables(),
                                               Limits const& limits = {})
{
    auto const fixture = Fixture { options, tables, Program {}.copy().endSequence(), limits };
    auto const table = fixture.table();
    return table.has_value() ? std::nullopt : std::optional { table.error().code };
}

using List = std::vector<LineRow>;

} // namespace

TEST_CASE("DwarfLines.standardOpcodes", "[dwarf]")
{
    auto const rows = rowsOf(Program {}
                                 .setAddress(0x100)
                                 .setFile(3)
                                 .setColumn(7)
                                 .advanceLine(41)
                                 .copy()
                                 .advancePc(200)
                                 .advanceLine(-2)
                                 .negateStatement()
                                 .setBasicBlock()
                                 .setPrologueEnd()
                                 .setEpilogueBegin()
                                 .setIsa(300)
                                 .copy()
                                 .constAddPc()
                                 .copy()
                                 .fixedAdvancePc(0x1234)
                                 .negateStatement()
                                 .endSequence());
    auto const all = LineFlags::BasicBlock | LineFlags::PrologueEnd | LineFlags::EpilogueBegin;
    CHECK(rows
          == List {
              { .address = 0x100, .file = 3, .line = 42, .column = 7, .flags = Statement },
              { .address = 0x1c8, .file = 3, .line = 40, .column = 7, .flags = all },
              // (255 - 13) / 14 on; the marks held for one row.
              { .address = 0x1d9, .file = 3, .line = 40, .column = 7, .flags = LineFlags::None },
              { .address = 0x140d,
                .file = 3,
                .line = 40,
                .column = 7,
                .flags = Statement | LineFlags::EndSequence },
          });
}

TEST_CASE("DwarfLines.specialOpcodesMoveAddressAndLine", "[dwarf]")
{
    auto const rows = rowsOf(
        Program {}.setAddress(16).advanceLine(9).special(0, 0).special(3, -5).special(16, 8).endSequence());
    CHECK(rows
          == List {
              { .address = 16, .file = 1, .line = 10, .flags = Statement },
              { .address = 19, .file = 1, .line = 5, .flags = Statement },
              { .address = 35, .file = 1, .line = 13, .flags = Statement },
              { .address = 35, .file = 1, .line = 13, .flags = Statement | LineFlags::EndSequence },
          });
}

TEST_CASE("DwarfLines.instructionLengthScalesAllButTheFixedAdvance", "[dwarf]")
{
    auto const rows = rowsOf(
        Program {}.setAddress(0).advancePc(2).special(1, 0).constAddPc().fixedAdvancePc(1).endSequence(),
        { .instructionLength = 4 });
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].address == 12);
    CHECK(rows[1].address == 12 + (17 * 4) + 1);

    auto const still =
        rowsOf(Program {}.setAddress(5).advancePc(~0ULL).endSequence(), { .instructionLength = 0 });
    REQUIRE(still.size() == 1);
    CHECK(still[0].address == 5);
}

TEST_CASE("DwarfLines.aSequenceBeginsAnew", "[dwarf]")
{
    auto const rows = rowsOf(Program {}
                                 .setAddress(50)
                                 .setFile(2)
                                 .setColumn(3)
                                 .advanceLine(5)
                                 .negateStatement()
                                 .setPrologueEnd()
                                 .endSequence()
                                 .copy()
                                 .endSequence(),
                             { .defaultIsStatement = 0 });
    CHECK(rows
          == List {
              { .address = 50,
                .file = 2,
                .line = 6,
                .column = 3,
                .flags = Statement | LineFlags::PrologueEnd | LineFlags::EndSequence },
              { .address = 0, .file = 1, .line = 1 },
              { .address = 0, .file = 1, .line = 1, .flags = LineFlags::EndSequence },
          });
}

TEST_CASE("DwarfLines.unknownOpcodesAreSteppedOver", "[dwarf]")
{
    SECTION("extended ones by their length, those without one, and known ones without use")
    {
        auto const program = Program {}
                                 .setAddress(1)
                                 .extended(0x80, Bytes {}.raw({ 1, 1, 1 }))
                                 .extended(4, Bytes {}.uleb(500))
                                 .extended(3, Bytes {}.string("late.c").uleb(0).uleb(0).uleb(0))
                                 .raw({ 0, 0 })
                                 .extended(1, Bytes {}.raw({ 1, 1 }));
        CHECK(
            rowsOf(program)
            == List { { .address = 1, .file = 1, .line = 1, .flags = Statement | LineFlags::EndSequence } });
    }
    SECTION("standard ones by the operands their header counts")
    {
        // Opcode 13 has two operands, 14 none.
        auto const options = HeaderOptions { .operandCounts = { 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1, 2, 0 } };
        auto const program = Program {}.raw({ 13, 0x81, 1, 1, 14, 15 + 5 }).endSequence();
        auto const rows = rowsOf(program, options);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0] == LineRow { .address = 0, .file = 1, .line = 1, .flags = Statement });
    }
    SECTION("a header with fewer standard opcodes makes the rest special")
    {
        auto const options = HeaderOptions { .operandCounts = { 0, 1 } };
        // 3 is the first special opcode: line -5 + 7.
        auto const rows = rowsOf(Program {}.raw({ 3 + 7 }).endSequence(), options);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].line == 3);
    }
}

TEST_CASE("DwarfLines.deadSequencesAreLeftOutWhole", "[dwarf]")
{
    auto const live =
        List { { .address = 9, .file = 1, .line = 1, .flags = Statement },
               { .address = 9, .file = 1, .line = 1, .flags = Statement | LineFlags::EndSequence } };
    for (auto const dead: { DeadAddress, DeadAddress - 1 })
    {
        auto const program = Program {}
                                 .setAddress(dead)
                                 // Past 32 bits, where a sum cut to them would be live code.
                                 .advancePc(20)
                                 .copy()
                                 .setAddress(5)
                                 .copy()
                                 .endSequence()
                                 .setAddress(9)
                                 .copy()
                                 .endSequence();
        CHECK(rowsOf(program) == live);
    }
    SECTION("all ones of 32 bits are an address like any other in 64")
    {
        auto const program =
            Program {}.setAddress(DeadAddress, 8).endSequence().setAddress(~0ULL, 8).endSequence();
        auto const rows = rowsOf(program, { .addressSize = 8 });
        REQUIRE(rows.size() == 1);
        CHECK(rows[0].address == DeadAddress);
    }
    SECTION("the last one needs no end")
    {
        CHECK(rowsOf(Program {}.setAddress(DeadAddress).copy()).empty());
    }
}

TEST_CASE("DwarfLines.aSequenceThatDiesLaterEndsThere", "[dwarf]")
{
    auto const program = Program {}
                             .setAddress(4)
                             .copy()
                             .advancePc(3)
                             .setAddress(DeadAddress)
                             .copy()
                             .endSequence()
                             .copy()
                             .endSequence();
    auto const rows = rowsOf(program);
    REQUIRE(rows.size() == 4);
    CHECK(rows[0].address == 4);
    CHECK(rows[1] == LineRow { .address = 7, .file = 1, .line = 1, .flags = LineFlags::EndSequence });
    CHECK(rows[2].address == 0);
}

TEST_CASE("DwarfLines.addressesNeverWrap", "[dwarf]")
{
    SECTION("not to 32 bits")
    {
        auto const rows = rowsOf(Program {}.setAddress(0xffff'fff0).copy().advancePc(32).endSequence());
        REQUIRE(rows.size() == 2);
        CHECK(rows[1].address == 0x1'0000'0010);
    }
    SECTION("not to 64 bits, where the sequence ends or is left out")
    {
        auto const program = Program {}
                                 .setAddress(16, 8)
                                 .copy()
                                 .advancePc(~0ULL)
                                 .copy()
                                 .endSequence()
                                 .setAddress(~0ULL - 8, 8)
                                 .fixedAdvancePc(9)
                                 .copy()
                                 .endSequence();
        auto const rows = rowsOf(program, { .addressSize = 8 });
        REQUIRE(rows.size() == 2);
        CHECK(rows[1] == LineRow { .address = 16, .file = 1, .line = 1, .flags = LineFlags::EndSequence });
    }
    SECTION("nor when the instruction length multiplies them")
    {
        auto const program = Program {}.advancePc(~0ULL / 2).copy().endSequence();
        CHECK(rowsOf(program, { .instructionLength = 4 }).empty());
    }
}

TEST_CASE("DwarfLines.aSpecialOpcodeEndsASequenceThatPasses64Bits", "[dwarf]")
{
    auto const program = Program {}
                             .setAddress(~0ULL - 12, 8)
                             .copy()
                             .special(16, 1)
                             .endSequence()
                             .setAddress(40, 8)
                             .copy()
                             .endSequence();
    auto const rows = rowsOf(program, { .addressSize = 8 });
    REQUIRE(rows.size() == 4);
    CHECK(rows[0].address == ~0ULL - 12);
    CHECK(rows[1].address == ~0ULL - 12);
    CHECK(rows[1].flags == LineFlags::EndSequence);
    CHECK(rows[2] == LineRow { .address = 40, .file = 1, .line = 1, .flags = Statement });
    CHECK(rows[3].address == 40);

    // One less is the last address there is.
    auto const last =
        rowsOf(Program {}.setAddress(~0ULL - 12, 8).copy().advancePc(12).endSequence(), { .addressSize = 8 });
    REQUIRE(last.size() == 2);
    CHECK(last[1].address == ~0ULL);
}

TEST_CASE("DwarfLines.constAddPcAdvancesAsOpcode255", "[dwarf]")
{
    // With one line a step, each special opcode has an advance of its own. Any number but 0 is a statement.
    auto const rows =
        rowsOf(Program {}.constAddPc().endSequence(), { .defaultIsStatement = 2, .lineRange = 1 });
    CHECK(rows
          == List {
              { .address = 255 - 13, .file = 1, .line = 1, .flags = Statement | LineFlags::EndSequence } });
}

TEST_CASE("DwarfLines.rowsMayGoBackwards", "[dwarf]")
{
    auto const rows = rowsOf(Program {}.setAddress(40).copy().setAddress(20).copy().endSequence());
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].address == 40);
    CHECK(rows[1].address == 20);
}

TEST_CASE("DwarfLines.numbersOutOfRangeAreNotCutShort", "[dwarf]")
{
    auto const rows = rowsOf(Program {}
                                 .advanceLine(-10)
                                 .setFile(0x1'0000'0001)
                                 .setColumn(0x1'0000'0002)
                                 .copy()
                                 .advanceLine(12)
                                 .endSequence());
    REQUIRE(rows.size() == 2);
    CHECK(rows[0] == LineRow { .file = LineRow::NoFile, .line = 0, .column = 0, .flags = Statement });
    CHECK(rows[1].line == 3);
}

TEST_CASE("DwarfLines.aProgramThatBreaksOffFails", "[dwarf]")
{
    SECTION("without the end of a sequence, behind good rows")
    {
        auto const result = run(Program {}.setAddress(8).copy());
        CHECK(result.rows.size() == 1);
        REQUIRE(result.error.has_value());
        CHECK(result.error->code == ErrorCode::Truncated);
        CHECK(result.error->section == SectionId::Line);
    }
    SECTION("without a row there is nothing to end")
    {
        CHECK(rowsOf(Program {}).empty());
        CHECK(rowsOf(Program {}.setAddress(8)).empty());
    }
    SECTION("inside an opcode")
    {
        for (auto const& program: { Program {}.raw({ 0 }),
                                    Program {}.raw({ 0, 9, 1 }),
                                    Program {}.raw({ 0, 0x80 }),
                                    Program {}.raw({ 2 }),
                                    Program {}.raw({ 3, 0x80 }),
                                    Program {}.raw({ 9, 1 }),
                                    Program {}.raw({ 12 }) })
        {
            auto const result = run(program);
            CHECK(result.rows.empty());
            REQUIRE(result.error.has_value());
            CHECK(result.error->code == ErrorCode::Truncated);
        }
    }
    SECTION("at an address of another size")
    {
        auto const result = run(Program {}.copy().setAddress(8, 8).copy().endSequence());
        CHECK(result.rows.size() == 1);
        REQUIRE(result.error.has_value());
        CHECK(result.error->code == ErrorCode::BadForm);
    }
}

TEST_CASE("DwarfLines.aCopiedCursorGoesOnFromItsRow", "[dwarf]")
{
    auto const fixture =
        Fixture { {},
                  defaultTables(),
                  Program {}.setAddress(1).copy().endSequence().setAddress(2).special(0, 4).endSequence() };
    auto cursor = std::optional<LineCursor> {};
    {
        // The table itself may go.
        auto const table = fixture.table();
        REQUIRE(table.has_value());
        cursor = table->rows();
    }
    REQUIRE(cursor->next().has_value());
    REQUIRE(cursor->next().has_value());
    auto const second = *cursor;
    auto const rows = collect(*cursor).rows;
    REQUIRE(rows.size() == 2);
    CHECK(rows[0] == LineRow { .address = 2, .file = 1, .line = 5, .flags = Statement });
    CHECK(collect(second).rows == rows);
}

TEST_CASE("DwarfLines.workIsBoundedByTheProgram", "[dwarf]")
{
    // Every opcode costs its bytes once, however far it moves the address, and those of a dropped sequence
    // too.
    auto program = Program {}.setAddress(DeadAddress);
    for ([[maybe_unused]] auto const index: std::views::iota(0, 10'000))
        program.advancePc(~0ULL).constAddPc().copy();
    auto const fixture = Fixture { {}, defaultTables(), program };
    auto const table = fixture.table();
    REQUIRE(table.has_value());
    auto const before = fixture.info().counters()[SectionId::Line];
    CHECK(collect(table->rows()).rows.empty());
    CHECK(fixture.info().counters()[SectionId::Line] - before == program.bytes().size());
}

TEST_CASE("DwarfLines.filesOfVersion4", "[dwarf]")
{
    auto const fixture = Fixture { { .version = 4 },
                                   legacyTables(),
                                   Program {}.setAddress(3).setFile(2).copy().endSequence() };
    auto const table = fixture.table();
    REQUIRE(table.has_value());
    REQUIRE(table->files().size() == 3);
    CHECK(table->file(0) == nullptr);
    CHECK(table->file(4) == nullptr);
    CHECK(table->file(LineRow::NoFile) == nullptr);
    CHECK(table->file(1)->number == 1);
    CHECK(table->file(1)->name == "main.c");
    CHECK(table->file(1)->directory.empty());
    CHECK(table->pathOf(*table->file(1)) == Expected<std::string> { "/work/main.c" });
    CHECK(table->file(2)->directory == "include");
    CHECK(table->pathOf(*table->file(2)) == Expected<std::string> { "/work/include/a.h" });
    CHECK(table->pathOf(*table->file(3)) == Expected<std::string> { "/abs/b.h" });
    CHECK(collect(table->rows()).rows.size() == 2);
}

TEST_CASE("DwarfLines.filesOfVersion5", "[dwarf]")
{
    SECTION("by the forms compilers use, with a checksum and an unknown field")
    {
        auto tables = Bytes {};
        tables.u8(1).uleb(1).uleb(std::to_underlying(Form::LineStrp)).uleb(3).u32(0).u32(7).u32(11);
        tables.u8(5).uleb(1).uleb(std::to_underlying(Form::LineStrp));
        tables.uleb(2).uleb(std::to_underlying(Form::Udata));
        tables.uleb(5).uleb(std::to_underlying(Form::Data16));
        tables.uleb(0x2001).uleb(std::to_underlying(Form::String));
        tables.uleb(3).uleb(std::to_underlying(Form::Block));
        tables.uleb(3);
        tables.u32(20).uleb(0).u64(1).u64(2).string("source").uleb(2).u16(0);
        tables.u32(20).uleb(1).u64(1).u64(2).string("").uleb(0);
        tables.u32(27).uleb(2).u64(1).u64(2).string("").uleb(0);
        auto builder = SectionBuilder {};
        CHECK(builder.string("/build", SectionId::LineStr) == 0);
        CHECK(builder.string("sub", SectionId::LineStr) == 7);
        CHECK(builder.string("C:\\inc\\", SectionId::LineStr) == 11);
        builder.string("", SectionId::LineStr);
        CHECK(builder.string("main.c", SectionId::LineStr) == 20);
        CHECK(builder.string("x.h", SectionId::LineStr) == 27);
        builder.abbreviation(
            1, Tag::CompileUnit, HasChildren::No, { { .name = At::StmtList, .form = Form::SecOffset } });
        builder.unit();
        builder.entry(1, Bytes {}.u32(0));
        writeTable(builder, {}, tables, Program {}.copy().endSequence().bytes());
        auto const sections = builder.sections();
        auto const info = DebugInfo::of(sections);
        REQUIRE(info.has_value());
        auto const table = LineTable::of(info->units().front());
        REQUIRE(table.has_value());
        REQUIRE(table->files().size() == 3);
        CHECK(table->file(3) == nullptr);
        CHECK(table->file(0)->number == 0);
        CHECK(table->pathOf(*table->file(0)) == Expected<std::string> { "/build/main.c" });
        CHECK(table->pathOf(*table->file(1)) == Expected<std::string> { "/build/sub/main.c" });
        CHECK(table->pathOf(*table->file(2)) == Expected<std::string> { "C:\\inc\\x.h" });
        // A view into the section, not a copy.
        CHECK(std::as_bytes(std::span { table->file(0)->name }).data()
              == sections[SectionId::LineStr].subspan(20).data());
        CHECK(collect(table->rows()).rows.size() == 2);
    }
    SECTION("without a directory, from that of the unit")
    {
        auto tables = Bytes {};
        tables.u8(0).uleb(0);
        tables.u8(1).uleb(1).uleb(std::to_underlying(Form::String)).uleb(1).string("a.c");
        auto const fixture = Fixture { {}, tables, Program {} };
        auto const table = fixture.table();
        REQUIRE(table.has_value());
        CHECK(table->pathOf(*table->file(0)) == Expected<std::string> { "/work/a.c" });
    }
}

TEST_CASE("DwarfLines.theTablesVersionCountsAndNotTheUnits", "[dwarf]")
{
    auto const program = Program {}.copy().endSequence();
    auto const older = Fixture { { .version = 4, .unitVersion = 5 }, legacyTables(), program };
    auto const four = older.table();
    REQUIRE(four.has_value());
    CHECK(four->files().size() == 3);
    CHECK(four->files().front().number == 1);
    CHECK(four->pathOf(four->files().front()) == Expected<std::string> { "/work/main.c" });

    auto const newer = Fixture { { .version = 5, .unitVersion = 4 }, defaultTables(), program };
    auto const five = newer.table();
    REQUIRE(five.has_value());
    CHECK(five->files().size() == 1);
    CHECK(five->files().front().number == 0);
    CHECK(five->pathOf(five->files().front()) == Expected<std::string> { "/build/main.c" });
}

TEST_CASE("DwarfLines.aFileThatIsNotKnownInFullCostsNoOther", "[dwarf]")
{
    using Path = Expected<std::string>;
    auto const string = std::to_underlying(Form::String);
    auto const number = std::to_underlying(Form::Udata);
    // How a file fares: its path, or the code of the failure; and the code of its problem.
    auto const pathOf = [](LineTable const& table, uint32_t file) {
        return table.pathOf(*table.file(file));
    };
    auto const problemOf = [](LineTable const& table, uint32_t file) {
        return table.file(file)->problem.transform([](Error const& error) { return error.code; });
    };

    SECTION("in a directory that is not there")
    {
        auto files = Bytes {}.u8(0);
        files.string("a.c").uleb(0).uleb(0).uleb(0).string("b.h").uleb(9).uleb(0).uleb(0);
        files.string("/c.h").uleb(9).uleb(0).uleb(0).u8(0);
        auto const four = Fixture { { .version = 4 }, files, Program {}.copy().endSequence() };
        auto const table = four.table();
        REQUIRE(table.has_value());
        CHECK(pathOf(*table, 1) == Path { "/work/a.c" });
        CHECK(problemOf(*table, 1) == std::nullopt);
        CHECK(pathOf(*table, 2) == Path { "b.h" });
        CHECK(problemOf(*table, 2) == ErrorCode::BadOffset);
        CHECK(pathOf(*table, 3) == Path { "/c.h" });
        CHECK(problemOf(*table, 3) == std::nullopt);
        CHECK(collect(table->rows()).rows.size() == 2);

        auto entries = Bytes {}.u8(0).uleb(0).u8(2).uleb(1).uleb(string).uleb(2).uleb(number);
        entries.uleb(1).string("a.c").uleb(1);
        auto const five = Fixture { {}, entries, Program {} };
        auto const newer = five.table();
        REQUIRE(newer.has_value());
        CHECK(pathOf(*newer, 0) == Path { "a.c" });
        CHECK(problemOf(*newer, 0) == ErrorCode::BadOffset);
    }
    SECTION("with a name beyond the limit, inline in version 4")
    {
        auto const longest =
            std::string(Limits {}.pathLength - 1, 'n'); // "/" more makes a path of the limit.
        auto tables = Bytes {}.string(longest + "dd").string("/").u8(0);
        tables.string("x.h").uleb(1).uleb(0).uleb(0).string(longest + "nn").uleb(0).uleb(0).uleb(0);
        tables.string(longest).uleb(2).uleb(0).uleb(0).string(longest).uleb(0).uleb(0).uleb(0).u8(0);
        auto const fixture = Fixture { { .version = 4 }, tables, Program {}.copy().endSequence() };
        auto const table = fixture.table();
        REQUIRE(table.has_value());
        REQUIRE(table->files().size() == 4);
        CHECK(pathOf(*table, 1) == Path { "x.h" });
        CHECK(problemOf(*table, 1) == ErrorCode::LimitReached);
        CHECK(table->file(2)->name.empty());
        CHECK(problemOf(*table, 2) == ErrorCode::LimitReached);
        CHECK(pathOf(*table, 2).error() == table->file(2)->problem);
        CHECK(pathOf(*table, 3) == Path { "/" + longest });
        // Each part is within the limit, and the path is not.
        CHECK(problemOf(*table, 4) == std::nullopt);
        REQUIRE(!pathOf(*table, 4).has_value());
        CHECK(pathOf(*table, 4).error().code == ErrorCode::LimitReached);
        CHECK(collect(table->rows()).rows.size() == 2);
    }
    SECTION("with a name beyond the limit, or none, in version 5")
    {
        auto const limits = Limits { .pathLength = 5 };
        auto tables = Bytes {}.u8(1).uleb(1).uleb(string).uleb(1).string("/");
        tables.u8(1).uleb(1).uleb(string).uleb(3).string("123456").string("1234").string("12345");
        auto const fixture = Fixture { {}, tables, Program {}, limits };
        auto const table = fixture.table();
        REQUIRE(table.has_value());
        CHECK(problemOf(*table, 0) == ErrorCode::LimitReached);
        CHECK(pathOf(*table, 1) == Path { "/1234" });
        CHECK(table->file(2)->name == "12345");
        CHECK(!pathOf(*table, 2).has_value());

        auto absent = Bytes {}.u8(0).uleb(0).u8(1).uleb(1);
        absent.uleb(std::to_underlying(Form::LineStrp)).uleb(1).u32(0);
        auto const without = Fixture { {}, absent, Program {} };
        auto const unnamed = without.table();
        REQUIRE(unnamed.has_value());
        CHECK(problemOf(*unnamed, 0) == ErrorCode::NoSection);
    }
    SECTION("of two names in one entry the last counts")
    {
        auto tables = Bytes {}.u8(0).uleb(0).u8(2).uleb(1).uleb(string).uleb(1).uleb(string);
        tables.uleb(1).string("first").string("/last");
        auto const fixture = Fixture { {}, tables, Program {} };
        auto const table = fixture.table();
        REQUIRE(table.has_value());
        CHECK(pathOf(*table, 0) == Path { "/last" });
    }
}

TEST_CASE("DwarfLines.aStringIsNotReadBeyondWhatItsReaderTakes", "[dwarf]")
{
    // Each of the forms a name may have, over one long string.
    for (auto const form: { Form::Strp, Form::LineStrp, Form::Strx1, Form::String })
    {
        auto builder = SectionBuilder {};
        auto const text = std::string(100, 't');
        builder.string(text);
        builder.string(text, SectionId::LineStr);
        auto const base = builder.stringOffsets({ 0 });
        builder.abbreviation(
            1,
            Tag::CompileUnit,
            HasChildren::No,
            { { .name = At::StrOffsetsBase, .form = Form::SecOffset }, { .name = At::Name, .form = form } });
        builder.unit();
        auto values = Bytes {}.u32(base);
        if (form == Form::String)
            values.string(text);
        else
            values.word(0, form == Form::Strx1 ? 1 : 4);
        builder.entry(1, values);
        auto const info = DebugInfo::of(builder.sections());
        REQUIRE(info.has_value());
        auto const root = info->units().front().root();
        REQUIRE(root.has_value());
        auto const name = root->attribute(At::Name);
        REQUIRE((name.has_value() && name->has_value()));
        CHECK((*name)->asString() == Expected<std::string_view> { text });
        CHECK((*name)->asString(100) == Expected<std::string_view> { text });
        auto const refused = (*name)->asString(99);
        REQUIRE(!refused.has_value());
        CHECK(refused.error().code == ErrorCode::LimitReached);
    }
}

TEST_CASE("DwarfLines.badHeadersAreRefused", "[dwarf]")
{
    CHECK(refusal({}) == std::nullopt);
    CHECK(refusal({ .version = 4 }, legacyTables()) == std::nullopt);
    CHECK(refusal({ .segmentSize = 4 }) == ErrorCode::UnsupportedUnit);
    CHECK(refusal({ .operationsPerInstruction = 2 }) == ErrorCode::UnsupportedUnit);
    CHECK(refusal({ .operationsPerInstruction = 0 }) == std::nullopt);
    CHECK(refusal({ .lineRange = 0 }) == ErrorCode::BadForm);
    CHECK(refusal({ .opcodeBase = 0 }) == ErrorCode::BadForm);
    CHECK(refusal({ .opcodeBase = 255 }) == ErrorCode::Truncated);
    // Longer than the section, longer than the table, and too short for its files.
    CHECK(refusal({ .lengthError = 1 }) == ErrorCode::Truncated);
    CHECK(refusal({ .headerLengthError = 100 }) == ErrorCode::Truncated);
    CHECK(refusal({ .headerLengthError = -1 }) == ErrorCode::Truncated);
    CHECK(refusal({ .version = 4, .headerLengthError = -1 }, legacyTables()) == ErrorCode::Truncated);

    auto const string = std::to_underlying(Form::String);
    SECTION("files without a name")
    {
        auto unnamed = Bytes {};
        unnamed.u8(0).uleb(0).u8(1).uleb(2).uleb(std::to_underlying(Form::Udata)).uleb(1).uleb(0);
        CHECK(refusal({}, unnamed) == ErrorCode::BadForm);
    }
    SECTION("entries that take no byte, however many")
    {
        CHECK(refusal({}, Bytes {}.u8(0).uleb(60'000)) == ErrorCode::BadForm);
        for (auto const form: { Form::FlagPresent, Form::ImplicitConst })
            CHECK(refusal({}, Bytes {}.u8(1).uleb(1).uleb(std::to_underlying(form)).uleb(60'000))
                  == ErrorCode::BadForm);
    }
    SECTION("a field that takes no byte behind one that does")
    {
        auto tables = Bytes {}.u8(0).uleb(0).u8(2).uleb(1).uleb(string);
        tables.uleb(9).uleb(std::to_underlying(Form::FlagPresent)).uleb(1).string("a.c");
        CHECK(refusal({}, tables) == ErrorCode::BadForm);
    }
    SECTION("forms that are not known")
    {
        CHECK(refusal({}, Bytes {}.u8(1).uleb(1).uleb(0x7f).uleb(1).u8(0)) == ErrorCode::BadForm);
        CHECK(refusal({}, Bytes {}.u8(1).uleb(1).uleb(0x1'0008).uleb(1).u8(0)) == ErrorCode::BadForm);
    }
    SECTION("more entries than the limit")
    {
        auto const limits = Limits { .lineFiles = 2 };
        CHECK(refusal({}, Bytes {}.u8(1).uleb(1).uleb(string).uleb(~0ULL)) == ErrorCode::LimitReached);
        CHECK(refusal(
                  {}, Bytes {}.u8(1).uleb(1).uleb(string).uleb(3).string("a").string("b").string("c"), limits)
              == ErrorCode::LimitReached);
        CHECK(refusal({ .version = 4 }, legacyTables(), limits) == ErrorCode::LimitReached);
        CHECK(refusal({},
                      Bytes {}.u8(0).uleb(0).u8(1).uleb(1).uleb(string).uleb(2).string("a").string("b"),
                      limits)
              == std::nullopt);
        // The directories of version 4 alone, which are one more with the compilation's.
        auto const directories =
            Bytes {}.string("a").string("b").u8(0).string("c").uleb(0).uleb(0).uleb(0).u8(0);
        CHECK(refusal({ .version = 4 }, directories, limits) == ErrorCode::LimitReached);
        CHECK(refusal({ .version = 4 }, directories, { .lineFiles = 3 }) == std::nullopt);
    }
}

TEST_CASE("DwarfLines.aHeaderMayBeLongerThanItsTables", "[dwarf]")
{
    // The program begins where the header says, not where the tables end.
    auto tables = defaultTables();
    tables.raw({ 1, 1, 1 });
    auto const fixture = Fixture { {}, tables, Program {}.setAddress(6).endSequence() };
    auto const table = fixture.table();
    REQUIRE(table.has_value());
    auto const rows = collect(table->rows()).rows;
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].address == 6);
}

TEST_CASE("DwarfLines.aTableCutAnywhereFails", "[dwarf]")
{
    for (auto const version: { uint16_t { 4 }, uint16_t { 5 } })
    {
        auto whole = SectionBuilder {};
        writeTable(whole, { .version = version }, version == 4 ? legacyTables() : defaultTables(), {});
        auto const size = whole.section(SectionId::Line).size();
        for (auto const cut: std::views::iota(uint32_t { 0 }, size))
        {
            INFO("version " << version << ", " << cut << " of " << size << " bytes");
            auto builder = SectionBuilder {};
            builder.abbreviation(
                1, Tag::CompileUnit, HasChildren::No, { { .name = At::StmtList, .form = Form::SecOffset } });
            builder.unit({ .version = version });
            builder.entry(1, Bytes {}.u32(0));
            auto& line = builder.section(SectionId::Line);
            line.append(whole.section(SectionId::Line));
            line.truncate(cut);
            // The lengths agree with the cut, so that what is inside is read up to it.
            auto const headerLengthAt = version == 4 ? uint32_t { 6 } : uint32_t { 8 };
            if (cut >= 4)
                line.patch(0, cut - 4, 4);
            if (cut >= headerLengthAt + 4)
                line.patch(headerLengthAt, cut - headerLengthAt - 4, 4);
            auto const info = DebugInfo::of(builder.sections());
            REQUIRE(info.has_value());
            auto const table = LineTable::of(info->units().front());
            REQUIRE(!table.has_value());
            CHECK(table.error().code == (cut == 0 ? ErrorCode::NoSection : ErrorCode::Truncated));
        }
    }
}

TEST_CASE("DwarfLines.theCompilationDirectoryMayBeMissing", "[dwarf]")
{
    auto const open = [](std::initializer_list<Specification> attributes, Bytes const& values) {
        auto builder = SectionBuilder {};
        builder.abbreviation(1, Tag::CompileUnit, HasChildren::No, attributes);
        builder.unit({ .version = 4 });
        builder.entry(1, values);
        writeTable(builder, { .version = 4 }, legacyTables(), {});
        auto const info = DebugInfo::of(builder.sections());
        REQUIRE(info.has_value());
        auto const table = LineTable::of(info->units().front());
        REQUIRE(table.has_value());
        return std::pair { table->pathOf(*table->file(2)), table->file(2)->problem };
    };
    auto const place = Specification { .name = At::StmtList, .form = Form::SecOffset };
    using Path = Expected<std::string>;
    CHECK(open({ place }, Bytes {}.u32(0)) == std::pair { Path { "include/a.h" }, std::optional<Error> {} });
    // One that cannot be read is told, and leaves the path as it is known.
    auto const [path, problem] =
        open({ place, { .name = At::CompDir, .form = Form::Strp } }, Bytes {}.u32(0).u32(9));
    CHECK(path == Path { "include/a.h" });
    REQUIRE(problem.has_value());
    CHECK(problem->code == ErrorCode::NoSection);
}

TEST_CASE("DwarfLines.otherVersionsAndFormatsAreRefused", "[dwarf]")
{
    auto const open = [](Bytes const& line, std::optional<uint32_t> place) {
        auto builder = SectionBuilder {};
        builder.section(SectionId::Line).append(line);
        if (place.has_value())
            builder.abbreviation(
                1, Tag::CompileUnit, HasChildren::No, { { .name = At::StmtList, .form = Form::SecOffset } });
        else
            builder.abbreviation(1, Tag::CompileUnit, HasChildren::No);
        builder.unit();
        builder.entry(1, place.has_value() ? Bytes {}.u32(*place) : Bytes {});
        auto const info = DebugInfo::of(builder.sections());
        REQUIRE(info.has_value());
        auto const table = LineTable::of(info->units().front());
        REQUIRE(!table.has_value());
        return table.error().code;
    };
    CHECK(open(Bytes {}.u32(2).u16(3), 0) == ErrorCode::UnsupportedVersion);
    CHECK(open(Bytes {}.u32(2).u16(6), 0) == ErrorCode::UnsupportedVersion);
    CHECK(open(Bytes {}.u32(4).u16(5).u8(8).u8(0), 0) == ErrorCode::UnsupportedUnit);
    CHECK(open(Bytes {}.u32(0xffff'ffff).u64(2).u16(5), 0) == ErrorCode::UnsupportedUnit);
    CHECK(open(Bytes {}.u32(0), 0) == ErrorCode::Truncated);
    CHECK(open(Bytes {}.u32(0), 5) == ErrorCode::BadOffset);
    CHECK(open(Bytes {}, 0) == ErrorCode::NoSection);
    CHECK(open(Bytes {}.u32(0), std::nullopt) == ErrorCode::NoSection);

    auto unread = SectionBuilder {};
    unread.unit({ .version = 3 });
    auto const info = DebugInfo::of(unread.sections());
    REQUIRE(info.has_value());
    auto const table = LineTable::of(info->units().front());
    REQUIRE(!table.has_value());
    CHECK(table.error() == info->units().front().problem());
}
