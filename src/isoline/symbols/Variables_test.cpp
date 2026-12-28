// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/FrameBaseLocal.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>
#include <isoline/symbols/detail/VariableSource.hpp>
#include <isoline/symbols/detail/Variables.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>
#include <isoline/symbols/testing/FakeStack.hpp>
#include <isoline/symbols/testing/Stopped.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using namespace isoline::symbols::detail;
namespace debug = isoline::debug;
namespace dwarf = isoline::dwarf;
using dwarf::At;
using dwarf::Form;
using dwarf::Op;
using dwarf::Tag;
using dwarf::testing::Bytes;

namespace
{

/// `DW_OP_fbreg offset`.
[[nodiscard]] Given onFrame(int64_t offset)
{
    return expression(At::Location, Bytes {}.u8(std::to_underlying(Op::Fbreg)).sleb(offset));
}

/// The value of a local.
[[nodiscard]] Bytes valueOfLocal(uint32_t index)
{
    return Bytes {}
        .u8(std::to_underlying(Op::WASMLocation))
        .u8(0)
        .uleb(index)
        .u8(std::to_underlying(Op::StackValue));
}

/// The code an entry has.
[[nodiscard]] Given from(uint32_t address)
{
    return { .name = At::LowPc, .form = Form::Addr, .value = Bytes {}.u32(address) };
}
[[nodiscard]] Given length(uint32_t bytes)
{
    return { .name = At::HighPc, .form = Form::Data4, .value = Bytes {}.u32(bytes) };
}

/// `name = text` for each value.
[[nodiscard]] std::vector<std::string> shownAll(Children const& page)
{
    auto result = std::vector<std::string> {};
    for (auto const& value: page.values)
        result.push_back(value.name() + " = " + shown(value));
    return result;
}

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("Variables.scopes", "[symbols]")
{
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const declared = [&](std::string_view name, int64_t offset, uint64_t line) {
        made.add(Tag::Variable,
                 { named(name),
                   ofType(integer),
                   onFrame(offset),
                   number(At::DeclFile, 1),
                   number(At::DeclLine, line) });
    };
    auto const function = made.begin(
        Tag::Subprogram,
        { named("shadowed"), from(0x100), length(0x100), expression(At::FrameBase, valueOfLocal(2)) });
    made.add(
        Tag::FormalParameter,
        { named("value"), ofType(integer), onFrame(0), number(At::DeclFile, 1), number(At::DeclLine, 99) });
    made.add(Tag::FormalParameter, { named("this"), ofType(integer), onFrame(4), flag(At::Artificial) });
    declared("result", 8, 3);
    made.begin(Tag::LexicalBlock, { from(0x120), length(0x40) });
    declared("value", 12, 5);
    made.begin(Tag::LexicalBlock, { from(0x130), length(0x10) });
    declared("value", 16, 7);
    made.add(Tag::Variable, { named("__range"), ofType(integer), onFrame(4), flag(At::Artificial) });
    made.end();
    made.begin(Tag::LexicalBlock, { from(0x140), length(0x10) });
    declared("elsewhere", 16, 7);
    made.end();
    declared("behind", 20, 6);
    made.end();
    // What a copy of another function and a structure hold is not this function's.
    made.begin(Tag::InlinedSubroutine, { from(0x130), length(0x10) });
    made.add(Tag::Variable, { named("copied"), ofType(integer), onFrame(4) });
    made.end();
    made.begin(Tag::StructureType, { named("Local") });
    made.add(Tag::Variable, { named("member"), ofType(integer), onFrame(4) });
    made.end();
    declared("late", 24, 20);
    made.add(Tag::Variable, { named("fixed"), ofType(integer), negative(At::ConstValue, 12) });
    made.add(Tag::Variable, { named("dropped"), ofType(integer), number(At::DeclLine, 4) });
    made.end();
    made.add(Tag::Variable, { named("outside"), ofType(integer), onFrame(4) });
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    guest.setLocal(2, 0x80, 4);
    for (auto const index: std::views::iota(0U, 8U))
        guest.put(0x80 + (4 * uint64_t { index }), index + 1, 4);

    auto const entry = stopped.info.entryAt(function).value();
    auto view = FrameView { .scope = entry, .function = entry, .pc = 0x134, .line = 8, .files = { 0, 1 } };
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto const read = [&] {
        auto const found = variablesOf(view);
        auto reader = VariableReader { stopped.context, lists, view };
        auto texts = shownAll(reader.page(found.arguments, 0, 100));
        for (auto& text: shownAll(reader.page(found.locals, 0, 100)))
            texts.push_back(std::move(text));
        return texts;
    };
    CHECK(read()
          == Texts { "value = 1",
                     "this = 2",
                     "value = 5",
                     "value = 4",
                     "behind = 6",
                     "result = 3",
                     "late = not yet declared",
                     "fixed = 12",
                     "dropped = not available" });
    // One that is not declared yet has a type, and nothing else.
    auto const late = VariableReader { stopped.context, lists, view }.valueOf(variablesOf(view).locals.at(4));
    CHECK(late.text() == "not yet declared");
    CHECK(late.typeName() == "int");
    CHECK(late.childCount() == 0U);
    CHECK(late.children(0, 1).values.empty());
    CHECK(late.raw().text() == late.text());
    CHECK(late.write("1").error().code == SymbolErrorCode::NotWritable);
    // Behind the blocks, and on a line behind the last declaration.
    view.pc = 0x190;
    view.line = 21;
    CHECK(read()
          == Texts {
              "value = 1", "this = 2", "result = 3", "late = 7", "fixed = 12", "dropped = not available" });
    // In another file, or on an unknown line, nobody can say what comes later.
    view.line = 2;
    view.files = { 3 };
    CHECK(read().at(3) == "late = 7");
    view.files = { 1 };
    view.line = 0;
    CHECK(read().at(3) == "late = 7");
    // In the prologue the frame base is not set.
    view.frameBase = FrameBase::NotSet;
    CHECK(read()
          == Texts { "value = not available",
                     "this = not available",
                     "result = not available",
                     "late = not available",
                     "fixed = 12",
                     "dropped = not available" });

    // In pages.
    view.frameBase = FrameBase::Set;
    auto const found = variablesOf(view);
    auto reader = VariableReader { stopped.context, lists, view };
    auto const page = reader.page(found.locals, 1, 2);
    CHECK(shownAll(page) == Texts { "late = 7", "fixed = 12" });
    CHECK(page.end == WalkEnd::PageFull);
    CHECK(reader.page(found.locals, 2, 2).end == WalkEnd::Complete);
    CHECK(reader.page(found.locals, 4, 2).values.empty());
    CHECK(reader.page(found.locals, 0, 1).values.at(0).write("9").has_value());
    CHECK(guest.get(0x88, 4) == 9);
}

TEST_CASE("Variables.inlinedCopy", "[symbols]")
{
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const origin = made.begin(Tag::Subprogram, { named("middle"), number(At::Inline, 1) });
    auto const argument = [&](std::string_view name) {
        return made.add(Tag::FormalParameter,
                        { named(name), ofType(integer), number(At::DeclFile, 1), number(At::DeclLine, 5) });
    };
    argument("first");
    auto const second = argument("second");
    argument("third");
    auto const inner = made.add(
        Tag::Variable, { named("inner"), ofType(integer), number(At::DeclFile, 1), number(At::DeclLine, 7) });
    made.add(Tag::Variable, { named("gone"), ofType(integer) });
    // Blocks of the origin: the copy has a variable of the first, where the frame does not stand, and says
    // nothing of the second.
    made.begin(Tag::LexicalBlock, {});
    auto const inBlock = made.add(Tag::Variable, { named("inBlock"), ofType(integer) });
    made.add(Tag::Variable, { named("inner"), ofType(integer) }); // Hides the other one there.
    made.end();
    made.begin(Tag::LexicalBlock, {});
    made.add(Tag::Variable, { named("goneInBlock"), ofType(integer) });
    made.end();
    made.end();
    // A list of places: from 0x10 to 0x20 in local 1.
    auto const list = made.builder().section(dwarf::SectionId::Loc).size();
    auto const inLocal = valueOfLocal(1);
    made.builder()
        .section(dwarf::SectionId::Loc)
        .u32(0x10)
        .u32(0x20)
        .u16(inLocal.size())
        .append(inLocal)
        .u32(0)
        .u32(0);
    auto const outer = made.begin(Tag::Subprogram, { named("outer"), from(0), length(0x40) });
    auto const copy =
        made.begin(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, origin), from(0x10), length(0x20) });
    made.add(Tag::Variable,
             { refers(At::AbstractOrigin, inner),
               Given { .name = At::Location, .form = Form::SecOffset, .value = Bytes {}.u32(list) } });
    made.begin(Tag::LexicalBlock, { from(0x28), length(4) });
    made.add(Tag::Variable,
             { refers(At::AbstractOrigin, inBlock), expression(At::Location, valueOfLocal(0)) });
    made.end();
    made.add(Tag::FormalParameter,
             { refers(At::AbstractOrigin, second), expression(At::Location, valueOfLocal(0)) });
    made.end();
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.setLocal(0, 4, 4);
    stopped.guest.setLocal(1, 5, 4);
    auto view = FrameView { .scope = stopped.info.entryAt(copy).value(),
                            .function = stopped.info.entryAt(outer).value(),
                            .pc = 0x14,
                            .line = 6,
                            .files = { 1 } };
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto const found = variablesOf(view);
    auto reader = VariableReader { stopped.context, lists, view };
    CHECK(shownAll(reader.page(found.arguments, 0, 100))
          == Texts { "first = not available", "second = 4", "third = not available" });
    // One with a list says itself where it is not: its line does not count.
    CHECK(shownAll(reader.page(found.locals, 0, 100))
          == Texts {
              "inner = 5", "inner = not available", "goneInBlock = not available", "gone = not available" });
    view.pc = 0x24;
    auto later = VariableReader { stopped.context, lists, view };
    CHECK(later.valueOf(found.locals.at(0)).text() == "not available");
    CHECK(later.valueOf(found.locals.at(0)).typeName() == "int");
}

TEST_CASE("Variables.scopesEndByTheirDepth", "[symbols]")
{
    // What stands behind a scope, at the scope's own depth, is not in it, whatever its tag is.
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const local = [&](std::string_view name) {
        return made.add(Tag::Variable,
                        { named(name), ofType(integer), expression(At::Location, valueOfLocal(0)) });
    };
    auto const origin = made.add(Tag::Subprogram, { named("inlined"), number(At::Inline, 1) });
    auto const function = made.begin(Tag::Subprogram, { named("f"), from(0), length(0x40) });
    auto const copy =
        made.begin(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, origin), from(0x10), length(0x10) });
    local("inCopy");
    made.end();
    made.begin(Tag::LexicalBlock, { from(0x10), length(0x30) });
    local("inBlock");
    made.begin(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, origin), from(0x20), length(0x10) });
    local("inCopyInBlock");
    made.end();
    made.end();
    made.begin(Tag::LexicalBlock, { from(0x30), length(0x10) });
    local("elsewhere");
    made.end();
    made.begin(Tag::StructureType, { named("Local"), number(At::ByteSize, 1) });
    made.end();
    local("behind");
    made.end();
    // A namespace, a structure and a function, each followed by what is not in it.
    made.begin(Tag::Namespace, { named("space") });
    made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 1) });
    made.end();
    auto const inSpace = made.add(Tag::Typedef, { named("InSpace"), ofType(integer) });
    made.end();
    auto const outside = made.add(Tag::Typedef, { named("Outside"), ofType(integer) });
    local("statical");
    auto stopped = Stopped { made };
    stopped.guest.setLocal(0, 1, 4);
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto const localsOf = [&](uint32_t scope, uint64_t pc) {
        auto const view = FrameView { .scope = stopped.info.entryAt(scope).value(),
                                      .function = stopped.info.entryAt(function).value(),
                                      .pc = pc };
        auto reader = VariableReader { stopped.context, lists, view };
        return shownAll(reader.page(variablesOf(view).locals, 0, 100));
    };
    CHECK(localsOf(function, 0x18) == Texts { "inBlock = 1", "behind = 1" });
    CHECK(localsOf(copy, 0x18) == Texts { "inCopy = 1" });
    CHECK(stopped.names.typeName(stopped.info.entryAt(inSpace).value()) == "space::InSpace");
    CHECK(stopped.names.typeName(stopped.info.entryAt(outside).value()) == "Outside");
    auto const index = stopped.names.indexOf(stopped.info.units().front());
    REQUIRE(index->statics().size() == 1);
    CHECK(stopped.names.variableName(stopped.info.entryAt(index->statics().front()).value()) == "statical");
}

TEST_CASE("Variables.inAnOverwrittenLocal", "[symbols]")
{
    // Local 3 has the frame base from the prologue on, until something else is written to it.
    using enum isoline::binary::Opcode;
    auto code = isoline::binary::Function {};
    code.body = { { .opcode = LocalSet, .a = 3 },
                  { .opcode = LocalSet, .a = 1 },
                  { .opcode = LocalSet, .a = 3 },
                  { .opcode = Nop },
                  { .opcode = End } };
    code.instructionOffsets = { 0x100, 0x110, 0x118, 0x120, 0x130 };

    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const in = [&](std::string_view name, Bytes const& where) {
        made.add(Tag::Variable, { named(name), ofType(integer), expression(At::Location, where) });
    };
    auto const pair = made.begin(Tag::StructureType, { named("Pair"), number(At::ByteSize, 8) });
    made.member("first", integer, 0);
    made.member("second", integer, 4);
    made.end();
    auto const reference = made.leading(Tag::ReferenceType, integer);
    auto const function =
        made.begin(Tag::Subprogram,
                   { named("f"), from(0x100), length(0x40), expression(At::FrameBase, valueOfLocal(3)) });
    in("inIt", valueOfLocal(1));
    in("inAnother", valueOfLocal(2));
    made.add(Tag::Variable, { named("onFrame"), ofType(integer), onFrame(4) });
    auto const local = [](uint32_t index) {
        return Bytes {}.u8(std::to_underlying(Op::WASMLocation)).u8(0).uleb(index);
    };
    in("behindIt", local(1).u8(std::to_underlying(Op::PlusUconst)).uleb(4));
    in("computed",
       local(1).u8(std::to_underlying(Op::PlusUconst)).uleb(4).u8(std::to_underlying(Op::StackValue)));
    made.add(Tag::Variable,
             { named("inTwo"),
               ofType(pair),
               expression(At::Location,
                          local(1)
                              .u8(std::to_underlying(Op::StackValue))
                              .u8(std::to_underlying(Op::Piece))
                              .uleb(4)
                              .append(local(2))
                              .u8(std::to_underlying(Op::StackValue))
                              .u8(std::to_underlying(Op::Piece))
                              .uleb(4)) });
    made.add(Tag::Variable,
             { named("referred"), ofType(reference), expression(At::Location, valueOfLocal(1)) });
    // In a block that begins behind the write, the local has the variable of the block.
    made.begin(Tag::LexicalBlock, { from(0x120), length(0x20) });
    in("later", valueOfLocal(1));
    made.end();
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.setLocal(1, 0x80, 4);
    stopped.guest.setLocal(2, 5, 4);
    stopped.guest.setLocal(3, 0x80, 4);
    stopped.guest.put(0x80, 6, 4);
    stopped.guest.put(0x84, 7, 4);

    auto mostBytes = uint64_t { 1000 };
    auto const entry = stopped.info.entryAt(function).value();
    auto view =
        FrameView { .scope = entry, .function = entry, .pc = 0x110, .writes = [&] {
                       return std::make_shared<LocalWrites const>(LocalWrites::of(code, 0, mostBytes));
                   } };
    view.frameBaseLocal = [&](uint32_t index) {
        return frameBaseLocalAt(code, 0, index, view.pc);
    };
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto const formats = std::make_shared<FormatContext>(Formatters {});
    auto const locals = [&] {
        return VariableReader { stopped.context, lists, view, formats }.page(
            variablesOf(view).locals, 0, 100);
    };
    CHECK(shownAll(locals())
          == Texts { "inIt = 128",
                     "inAnother = 5",
                     "onFrame = 7",
                     "behindIt = 7",
                     "computed = 132",
                     "inTwo = { first = 128, second = 5 }",
                     "referred = 6" });
    view.pc = 0x120;
    auto const behind = locals();
    CHECK(shownAll(behind)
          == Texts { "later = 128",
                     "inIt = not available",
                     "inAnother = 5",
                     "onFrame = not available",
                     "behindIt = not available",
                     "computed = not available",
                     "inTwo = { first = not available, second = 5 }",
                     "referred = not available" });
    CHECK(behind.values.at(1).explanation().contains("may have been overwritten"));
    CHECK_FALSE(behind.values.at(2).explanation().contains("may have been overwritten"));
    CHECK(
        behind.values.at(6).children(0, 1).values.at(0).explanation().contains("may have been overwritten"));
    CHECK(behind.values.at(7).explanation().contains("may have been overwritten"));
    CHECK(behind.values.at(3).explanation().contains("stack frame"));
    auto const refusedOnFrame = behind.values.at(3).write("1");
    REQUIRE_FALSE(refusedOnFrame.has_value());
    CHECK(refusedOnFrame.error().code == SymbolErrorCode::NotWritable);
    CHECK(refusedOnFrame.error().detail.contains("stack frame"));
    // It is not the variable's any more. Nor is what a reference in it refers to that of the variable.
    for (auto const index: { 1U, 7U })
    {
        auto const refused = behind.values.at(index).write("1");
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == SymbolErrorCode::NotWritable);
        CHECK(refused.error().detail.contains("may have been overwritten"));
    }
    // Where the writes are too many to look at, nobody can tell, and it says so.
    mostBytes = 1;
    auto const unjudged = locals();
    CHECK(shownAll(unjudged).at(1) == "inIt = not available");
    CHECK(shownAll(unjudged).at(2) == "inAnother = not available");
    CHECK(unjudged.values.at(1).explanation().contains("memoryBudget"));
    CHECK(unjudged.values.at(1).write("1").error().detail.contains("memoryBudget"));
    // Who does not know the writes shows what the debug information says.
    view.writes = nullptr;
    view.frameBaseLocal = nullptr;
    CHECK(shownAll(locals()).at(1) == "inIt = 128");
    CHECK(shownAll(locals()).at(3) == "onFrame = 7");
}

TEST_CASE("Variables.onAFrameWhoseAddressWasOverwritten", "[symbols]")
{
    // As clang compiles a function with an array and a branch that ends in a call of abort(): the branch
    // needs the frame no more, and computes something else in the local that had its address.
    auto const body = std::vector<uint8_t> {
        0x41, 0x80, 0x01, // 3: i32.const 128
        0x21, 0x00,       // 6: local.set 0
        0x02, 0x40,       // 8: block
        0x20, 0x00,       // 10: local.get 0
        0x0D, 0x00,       // 12: br_if 0
        0x41, 0x90, 0x01, // 14: i32.const 144
        0x21, 0x00,       // 17: local.set 0
        0x01,             // 19: nop, for the call
        0x00,             // 20: unreachable
        0x0B,             // 21: end
        0x01,             // 22: nop
    };
    auto const module = isoline::binary::testing::ModuleBuilder {}
                            .type(isoline::binary::FuncType {})
                            .function(0, { isoline::binary::I32 }, body)
                            .build();
    auto const map = codeMapOf(std::as_bytes(std::span { module }));
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const begin = static_cast<uint32_t>(addressOf(map, 0, 0));
    made.begin(Tag::Subprogram,
               { named("f"), from(begin), length(24), expression(At::FrameBase, valueOfLocal(0)) });
    made.add(Tag::Variable, { named("onFrame"), ofType(integer), onFrame(4) });
    made.end();
    made.end();
    auto const symbols = DwarfSymbols::createFrom(map, made.builder().sections()).value();
    auto guest = FakeGuest { 0x200 };
    guest.setLocal(0, 0x80, 4);
    guest.put(0x84, 7, 4);
    auto const frameAt = [&](uint32_t byte) {
        auto const offset = static_cast<uint32_t>(addressOf(map, 0, byte)) + map.codeSectionOffset();
        auto stack = FakeStack { { debug::CodeLocation { .function = 0, .offset = offset } } };
        return symbols->stack(stack).front();
    };
    auto const localsAt = [&](uint32_t byte) {
        return symbols->variables(frameAt(byte), { .kind = ScopeKind::Locals }, guest, 0, 100);
    };
    // A watch and a condition ask by name.
    auto const namedAt = [&](uint32_t byte) {
        return symbols->lookup(frameAt(byte), "onFrame", guest);
    };
    CHECK(namedAt(17).value.value().text() == "7");
    CHECK(namedAt(22).value.value().text() == "7");
    CHECK(shownAll(localsAt(8)) == Texts { "onFrame = 7" });
    CHECK(shownAll(localsAt(17)) == Texts { "onFrame = 7" });
    // The way behind the branch does not come through it.
    CHECK(shownAll(localsAt(22)) == Texts { "onFrame = 7" });
    guest.setLocal(0, 0x90, 4);
    auto const lost = localsAt(19);
    REQUIRE(shownAll(lost) == Texts { "onFrame = not available" });
    CHECK(lost.values.front().explanation().contains("stack frame"));
    CHECK_FALSE(lost.values.front().write("1").has_value());
    auto const named = namedAt(19);
    REQUIRE(named.value.has_value());
    CHECK(named.certainty == Certainty::Certain);
    CHECK(named.value->text() == "not available");
    CHECK_FALSE(named.value->number().has_value());
    CHECK(named.value->explanation().contains("stack frame"));
    CHECK(named.value->write("1").error().detail.contains("stack frame"));
    // What it would be written to if it was counted from what the local has now.
    auto there = std::array<std::byte, 1> {};
    REQUIRE(guest.readMemory(0x94, there).has_value());
    CHECK(there.front() == std::byte { 0 });
    // Nor is a condition false for it, which would pass over the stop without a word.
    auto const compared = Expression::parse("onFrame == 7").value().evaluate(*symbols, frameAt(19), guest);
    REQUIRE_FALSE(compared.has_value());
    CHECK(compared.error().code == ExpressionErrorCode::NoNumber);
}

TEST_CASE("Variables.piecesOfOverwrittenLocals", "[symbols]")
{
    // Instructions of 0x10 bytes each from 0x100 on, of which the one at 0x120 writes local 1.
    using enum isoline::binary::Opcode;
    auto code = isoline::binary::Function {};
    for (auto const index: std::views::iota(0U, 9U))
    {
        code.body.push_back({ .opcode = index == 2 ? LocalSet : Nop, .a = 1 });
        code.instructionOffsets.push_back(0x100 + (0x10 * index));
    }
    code.body.back().opcode = End;
    // A structure whose two members are each in a local, or nowhere.
    auto const in = [](std::optional<uint32_t> first, std::optional<uint32_t> second) {
        auto result = Bytes {};
        for (auto const& local: { first, second })
        {
            if (local.has_value())
                result.append(valueOfLocal(*local));
            result.u8(std::to_underlying(Op::Piece)).uleb(4);
        }
        return result;
    };
    /// Parts of a structure, each a local, a size in bytes and the first of these in the local.
    using Part = std::array<uint32_t, 3>;
    auto const cut = [](std::vector<Part> const& parts) {
        auto result = Bytes {};
        for (auto const& [local, size, first]: parts)
            result.append(valueOfLocal(local))
                .u8(std::to_underlying(Op::BitPiece))
                .uleb(uint64_t { 8 } * size)
                .uleb(uint64_t { 8 } * first);
        return result;
    };
    /// A list, and what is shown at 0x130 or where it says.
    struct Row
    {
        std::string_view what;
        std::vector<Description::ListRow> list;
        std::string_view shown;
        std::string_view why {}; ///< What is said of the one that is hidden.
        uint64_t pc = 0x130;
    };
    constexpr auto Overwritten = std::string_view { "it was overwritten" };
    constexpr auto Maybe = std::string_view { "it may have been overwritten" };
    auto const rows = std::vector<Row> {
        { "the entry before the write has the piece, too",
          { { 0x100, 0x130, in(2, 1) }, { 0x130, 0x180, in(3, 1) } },
          "{ first = 13, second = not available }",
          Maybe },
        { "over several entries",
          { { 0x100, 0x110, in(2, 1) }, { 0x110, 0x130, in(4, 1) }, { 0x130, 0x180, in(3, 1) } },
          "{ first = 13, second = not available }",
          Maybe },
        { "over an entry behind the write",
          { { 0x100, 0x128, in(2, 1) }, { 0x128, 0x130, in(4, 1) }, { 0x130, 0x180, in(3, 1) } },
          "{ first = 13, second = not available }",
          Maybe },
        // The entry begins right behind the write, which is of the first piece's new value.
        { "for the write",
          { { 0x100, 0x122, in(2, 1) }, { 0x122, 0x180, in(1, 1) } },
          "{ first = 11, second = not available }",
          Overwritten },
        { "two entries behind the write",
          { { 0x100, 0x122, in(2, 1) }, { 0x122, 0x128, in(1, 1) }, { 0x128, 0x180, in(3, 1) } },
          "{ first = 13, second = not available }",
          Overwritten },
        // As a hash permutes its state: the write is of the piece's own next value, and right.
        { "permuted in place, with an entry for another piece",
          { { 0x100, 0x118, in(2, 1) }, { 0x118, 0x180, in(3, 1) } },
          "{ first = 13, second = not available }",
          Maybe },
        { "with a gap",
          { { 0x100, 0x120, in(2, 1) }, { 0x130, 0x180, in(3, 1) } },
          "{ first = 13, second = 11 }" },
        { "it was elsewhere in between, and came back",
          { { 0x100, 0x110, in(2, 1) }, { 0x110, 0x130, in(2, 4) }, { 0x130, 0x180, in(2, 1) } },
          "{ first = 12, second = 11 }" },
        { "it was nowhere in between",
          { { 0x100, 0x110, in(2, 1) }, { 0x110, 0x130, in(2, {}) }, { 0x130, 0x180, in(2, 1) } },
          "{ first = 12, second = 11 }" },
        { "the entry begins behind the write",
          { { 0x100, 0x130, in(2, 4) }, { 0x130, 0x180, in(2, 1) } },
          "{ first = 12, second = 11 }" },
        { "the entry begins at the write",
          { { 0x100, 0x120, in(2, 4) }, { 0x120, 0x180, in(2, 1) } },
          "{ first = 12, second = not available }",
          Maybe },
        { "at the write, which has not run",
          { { 0x100, 0x120, in(2, 1) }, { 0x120, 0x180, in(3, 1) } },
          "{ first = 13, second = 11 }",
          {},
          0x120 },
        { "the same local for another piece",
          { { 0x100, 0x130, in(1, 2) }, { 0x130, 0x180, in(2, 1) } },
          "{ first = 12, second = 11 }" },
        { "a whole variable, then pieces",
          { { 0x100, 0x130, valueOfLocal(1) }, { 0x130, 0x180, in(1, 2) } },
          "{ first = not available, second = 12 }",
          Maybe },
        { "pieces, then a whole variable",
          { { 0x100, 0x130, in(1, 2) }, { 0x130, 0x180, valueOfLocal(1) } },
          "not available",
          Maybe },
        { "a whole variable, then its other half from the local's beginning",
          { { 0x100, 0x130, valueOfLocal(1) }, { 0x130, 0x180, in(2, 1) } },
          "{ first = 12, second = 11 }" },
        { "cut otherwise",
          { { 0x100, 0x130, cut({ { 1, 4, 0 }, { 1, 4, 4 } }) },
            { 0x130, 0x180, cut({ { 1, 2, 0 }, { 1, 6, 2 } }) } },
          "not available",
          Maybe },
        { "cut otherwise, and one half moved",
          { { 0x100, 0x130, cut({ { 1, 4, 0 }, { 2, 4, 4 } }) },
            { 0x130, 0x180, cut({ { 2, 4, 0 }, { 2, 2, 4 }, { 1, 2, 6 } }) } },
          "{ first = 12, second = 0 }" },
        // Nobody knows where the pieces of one with a jump end: it is judged as a whole.
        { "with a jump",
          { { 0x100, 0x130, Bytes {}.u8(std::to_underlying(Op::Skip)).u16(0).append(in(2, 1)) },
            { 0x130, 0x180, Bytes {}.u8(std::to_underlying(Op::Skip)).u16(0).append(in(2, 1)) } },
          "{ first = 12, second = not available }",
          Maybe },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto made = Description { { .version = 4 } };
        auto const integer = made.integer();
        auto const pair = made.begin(Tag::StructureType, { named("Pair"), number(At::ByteSize, 8) });
        made.member("first", integer, 0);
        made.member("second", integer, 4);
        made.end();
        auto const function = made.begin(Tag::Subprogram, { named("f"), from(0x100), length(0x80) });
        made.add(Tag::Variable, { named("pair"), ofType(pair), made.listed(row.list) });
        made.end();
        auto stopped = Stopped { made };
        for (auto const local: std::views::iota(1U, 5U))
            stopped.guest.setLocal(local, 10 + local, 8);
        auto const entry = stopped.info.entryAt(function).value();
        auto const view =
            FrameView { .scope = entry, .function = entry, .pc = row.pc, .writes = [&] {
                           return std::make_shared<LocalWrites const>(LocalWrites::of(code, 0, 1000));
                       } };
        auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
        auto reader = VariableReader { stopped.context, lists, view };
        CHECK(shownAll(reader.page(variablesOf(view).locals, 0, 1))
              == Texts { std::format("pair = {}", row.shown) });
        auto const formats = std::make_shared<FormatContext>(Formatters {});
        // Each member that is hidden says why, and so does a write that is refused.
        auto const pairs =
            VariableReader { stopped.context, lists, view, formats }.page(variablesOf(view).locals, 0, 1);
        for (auto const& member: pairs.values.at(0).children(0, 2).values)
        {
            auto const explanation = member.explanation();
            auto const isHidden = member.text() == "not available";
            CHECK(explanation.contains("overwritten") == isHidden);
            if (!isHidden)
                continue;
            CHECK(explanation.starts_with(row.why));
            auto const written = member.write("1");
            REQUIRE_FALSE(written.has_value());
            CHECK(written.error().code == SymbolErrorCode::NotWritable);
            CHECK(written.error().detail == explanation);
        }
        // Without a budget for the lists nothing is shown, and nothing is wrong.
        auto none = LocationLists { stopped.info.counters(), 1 };
        CHECK(shownAll(VariableReader { stopped.context, none, view }.page(variablesOf(view).locals, 0, 1))
              == Texts { "pair = not available" });
        // Nor where it ends between the two looks at a list, which says so.
        auto one = LocationLists { stopped.info.counters(), 12 };
        auto const untraced =
            VariableReader { stopped.context, one, view, formats }.page(variablesOf(view).locals, 0, 1);
        for (auto const& member: untraced.values.at(0).children(0, 2).values)
            CHECK(member.explanation().contains("locationBudget"));
    }
}

TEST_CASE("Variables.limbsOfOneOverwrittenLocal", "[symbols]")
{
    // As clang has the limbs of an ed25519 field element: three pieces of one entry are masked from local 1,
    // the first of them new, the others from before.
    using enum isoline::binary::Opcode;
    auto code = isoline::binary::Function {};
    code.body = { { .opcode = Nop }, { .opcode = LocalSet, .a = 1 }, { .opcode = Nop }, { .opcode = End } };
    code.instructionOffsets = { 0x100, 0x110, 0x112, 0x140 };
    auto const masked = [](uint8_t mask) {
        return Bytes {}
            .u8(std::to_underlying(Op::WASMLocation))
            .u8(0)
            .uleb(1)
            .u8(std::to_underlying(Op::Const1u))
            .u8(mask)
            .u8(std::to_underlying(Op::And))
            .u8(std::to_underlying(Op::StackValue))
            .u8(std::to_underlying(Op::Piece))
            .uleb(4);
    };
    auto const nothing = Bytes {}.u8(std::to_underlying(Op::Piece)).uleb(4);
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const limbs = made.array(integer, { 3 });
    auto const function = made.begin(Tag::Subprogram, { named("f"), from(0x100), length(0x40) });
    made.add(
        Tag::Variable,
        { named("t"),
          ofType(limbs),
          made.listed({ { 0x100, 0x112, Bytes {}.append(nothing).append(masked(0x0f)).append(masked(0x3f)) },
                        { 0x112,
                          0x140,
                          Bytes {}.append(masked(0x7f)).append(masked(0x0f)).append(masked(0x3f)) } }) });
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.setLocal(1, 0x55, 4);
    auto const entry = stopped.info.entryAt(function).value();
    auto const view =
        FrameView { .scope = entry, .function = entry, .pc = 0x112, .writes = [&] {
                       return std::make_shared<LocalWrites const>(LocalWrites::of(code, 0, 1000));
                   } };
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto const page =
        VariableReader { stopped.context, lists, view, std::make_shared<FormatContext>(Formatters {}) }.page(
            variablesOf(view).locals, 0, 1);
    auto const limb = page.values.at(0).children(0, 3);
    CHECK(shownAll(limb) == Texts { "[0] = 85", "[1] = not available", "[2] = not available" });
    CHECK(limb.values.at(1).explanation().starts_with("it was overwritten"));
    CHECK(limb.values.at(2).explanation().starts_with("it was overwritten"));
}

TEST_CASE("Variables.statics", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const at = [](uint32_t address) {
        return expression(At::Location, Bytes {}.u8(std::to_underlying(Op::Addr)).u32(address));
    };
    made.begin(Tag::Namespace, { named("geometry") });
    auto const point = made.begin(Tag::StructureType, { named("Point"), number(At::ByteSize, 1) });
    auto const count = made.add(Tag::Variable, { named("count"), ofType(integer), flag(At::Declaration) });
    auto const older =
        made.add(Tag::Member, { named("older"), ofType(integer), flag(At::Declaration), flag(At::External) });
    auto const table =
        made.add(Tag::Member, { named("__clang_vtable"), flag(At::Declaration), flag(At::Artificial) });
    made.end();
    made.add(Tag::Variable, { named("scale"), ofType(integer), at(0x44) });
    made.end();
    static_cast<void>(point);
    made.add(Tag::Variable, { refers(At::Specification, count), at(0x40) });
    made.add(Tag::Variable, { refers(At::Specification, older), at(0x44) });
    made.add(Tag::Variable, { refers(At::Specification, table), at(0x44) });
    made.add(Tag::Variable, { ofType(integer), at(0x40) }); // A string literal has no name.
    made.begin(Tag::Subprogram, { named("counted") });
    made.add(Tag::Variable, { named("calls"), ofType(integer), at(0x40) });
    made.end();
    made.add(Tag::Variable, { named("declared"), ofType(integer), flag(At::Declaration) });
    made.add(Tag::Variable, { named("dropped"), ofType(integer), at(0xffff'ffff) });
    auto stopped = Stopped { made };
    stopped.guest.put(0x40, 2, 4);
    stopped.guest.put(0x44, 3, 4);
    auto const& unit = stopped.info.units().front();
    auto const index = stopped.names.indexOf(unit);
    REQUIRE(index != nullptr);
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto reader = VariableReader { stopped.context, lists };
    CHECK(shownAll(reader.page(unit, index->statics(), 0, 100))
          == Texts { "geometry::scale = 3",
                     "geometry::Point::count = 2",
                     "geometry::Point::older = 3",
                     "dropped = not available" });
    CHECK(shownAll(reader.page(unit, index->statics(), 1, 1)) == Texts { "geometry::Point::count = 2" });
}

TEST_CASE("Variables.pagesRenewTheirShare", "[symbols]")
{
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const large = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 4) });
    for ([[maybe_unused]] auto const index: std::views::iota(0U, 3000U))
        made.member("m", integer, 0);
    made.end();
    made.add(Tag::Variable,
             { named("large"),
               ofType(large),
               expression(At::Location, Bytes {}.u8(std::to_underlying(Op::Addr)).u32(0x40)) });
    auto stopped = Stopped { made };
    auto const& unit = stopped.info.units().front();
    auto const places = stopped.names.indexOf(unit)->statics();
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto reader = VariableReader { stopped.context, lists };
    stopped.context->types.beginPage(0);
    CHECK(reader.page(unit, places, 0, 1).values.at(0).childCount() == 3000U);
    // The other kind of page, of the entries themselves; the list of members is one that was not kept.
    auto const fresh = Stopped { made };
    auto const entry = stopped.info.entryAt(places.front()).value();
    auto other = VariableReader { fresh.context, lists };
    fresh.context->types.beginPage(0);
    CHECK(other.page(std::span { &entry, 1 }, 0, 1).values.at(0).childCount() == 3000U);
}

TEST_CASE("Variables.longLists", "[symbols]")
{
    // Many variables that name one long list do not read it over and over.
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto& section = made.builder().section(dwarf::SectionId::Loc);
    for ([[maybe_unused]] auto const row: std::views::iota(0, 10'000))
        section.u32(1).u32(2).u16(0);
    section.u32(0).u32(0);
    auto const function = made.begin(Tag::Subprogram, { named("f"), from(0), length(0x40) });
    for ([[maybe_unused]] auto const variable: std::views::iota(0, 100))
        made.add(Tag::Variable,
                 { named("x"),
                   ofType(integer),
                   Given { .name = At::Location, .form = Form::SecOffset, .value = Bytes {}.u32(0) } });
    made.end();
    auto stopped = Stopped { made };
    auto const entry = stopped.info.entryAt(function).value();
    auto const view = FrameView { .scope = entry, .function = entry, .pc = 0x10 };
    auto lists = LocationLists { stopped.info.counters(), 250'000 };
    auto const found = variablesOf(view);
    auto reader = VariableReader { stopped.context, lists, view };
    auto const page = reader.page(found.locals, 0, 100);
    CHECK(page.values.size() == 100);
    CHECK(page.values.back().text() == "not available");
    CHECK(stopped.info.counters()[dwarf::SectionId::Loc] < 400'000);
}

TEST_CASE("Variables.locationListsAreCountedAnewWithEachStack", "[symbols]")
{
    auto const map = guestMap("loops-o2-v5");
    // A stop in an optimised function, whose variables have lists of locations.
    auto const symbols = DwarfSymbols::create(map, { .locationBudget = 2'000 }).value();
    auto const source = dwarf::testing::readGuestFile("loops.c");
    auto const last = 1 + static_cast<uint32_t>(std::ranges::count(source, '\n'));
    auto guest = FakeGuest { 0x2'0000 };
    for (auto const index: std::views::iota(0U, 32U))
        guest.setLocal(index, 1, 4);
    auto refused = 0;
    auto const lines = symbols->linesWithCode("/guest/loops.c", 1, last).value();
    for (auto const& position: lines)
    {
        auto const places = symbols->placesOf("/guest/loops.c", std::span { &position.line, 1 }).front();
        REQUIRE(places.has_value());
        CAPTURE(position.line);
        auto stack = FakeStack { { places->places.front().location } };
        auto const readAll = [&] {
            auto texts = Texts {};
            auto const frame = symbols->stack(stack).front();
            for (auto const& scope: symbols->scopes(frame))
                if (scope.kind != ScopeKind::Statics)
                    std::ranges::move(shownAll(symbols->variables(frame, scope, guest, 0, 100)),
                                      std::back_inserter(texts));
            return texts;
        };
        auto const first = readAll();
        auto const frame = symbols->stack(stack).front();
        auto const readLocals = [&] {
            return shownAll(symbols->variables(frame, { .kind = ScopeKind::Locals }, guest, 0, 100));
        };
        auto const before = readLocals();
        auto after = before;
        for ([[maybe_unused]] auto const turn: std::views::iota(0, 200))
            after = readLocals();
        // The lists of one stop are spent, and those of the next one are not.
        refused += after != before ? 1 : 0;
        CHECK(readAll() == first);
    }
    CHECK(refused > 0);
}

TEST_CASE("Variables.languageOfAnInlinedFunction", "[symbols]")
{
    // As linked with optimisation across languages: each function has the other one inlined.
    auto const language = [](uint64_t code) {
        return number(At::Language, code);
    };
    constexpr auto C11 = 0x1d;
    constexpr auto Rust = 0x1c;
    auto made = Description { {}, { language(C11) } };
    auto const functionOfC = made.add(Tag::Subprogram, { named("add") });
    auto const caller = made.begin(Tag::Subprogram, { named("caller"), from(0x100), length(0x40) });
    auto const copyOfRust = made.begin(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, 0) });
    auto const copyInCopy = made.add(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, functionOfC) });
    made.end();
    made.end();
    made.unit({ language(Rust) });
    auto const functionOfRust = made.add(Tag::Subprogram, { named("twice") });
    auto const callerOfRust = made.begin(Tag::Subprogram, { named("main"), from(0x200), length(0x40) });
    auto const copyOfC = made.add(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, functionOfC) });
    made.end();
    made.unit();
    auto const withoutLanguage = made.add(Tag::Subprogram, { named("unknown") });
    made.retarget(copyOfRust, functionOfRust);
    made.close();
    auto const map = guestMap("scalars-o0-v4");
    auto const symbols = DwarfSymbols::createFrom(map, made.builder().sections()).value();
    auto const languageAt = [&](uint32_t scope, uint32_t function) {
        return symbols->languageOf({ .token = tokenOf({ .scope = scope, .function = function }) });
    };
    CHECK(languageAt(caller, caller) == SourceLanguage::C);
    CHECK(languageAt(copyOfRust, caller) == SourceLanguage::Rust);
    CHECK(languageAt(copyInCopy, caller) == SourceLanguage::C);
    CHECK(languageAt(callerOfRust, callerOfRust) == SourceLanguage::Rust);
    CHECK(languageAt(copyOfC, callerOfRust) == SourceLanguage::C);
    CHECK(languageAt(withoutLanguage, withoutLanguage) == SourceLanguage::Unknown);
    CHECK(languageAt(0xffff'fff0, caller) == SourceLanguage::Unknown);
}

TEST_CASE("Variables.source", "[symbols]")
{
    // The whole way of a client: a frame's scopes, and their variables, in debug guests whose memory is that
    // of a program that has not run.
    auto const map = guestMap("scalars-o0-v4");
    auto const symbols = DwarfSymbols::create(map).value();
    auto const source = dwarf::testing::readGuestFile("scalars.c");
    auto const stop = source.find("// stop: shadowed-inner");
    REQUIRE(stop != std::string::npos);
    auto const line = 1 + static_cast<uint32_t>(std::ranges::count(source.substr(0, stop), '\n'));
    auto const places = symbols->placesOf("/guest/scalars.c", std::span { &line, 1 }).front();
    REQUIRE(places.has_value());
    auto stack = FakeStack { { places->places.front().location } };
    auto frame = symbols->stack(stack).front();
    CHECK(frame.function == "shadowed");
    CHECK(frame.position.value().line == line);
    auto const place = placeOf(frame.token).value();
    CHECK(place.pc == places->places.front().location.offset - map.codeSectionOffset());
    CHECK(place.scope == place.function);
    CHECK(tokenOf(place) == frame.token);
    auto guest = FakeGuest { 0x2'0000 };
    for (auto const index: std::views::iota(0U, 16U))
        guest.setLocal(index, 0x1000, 4);
    auto const scopes = symbols->scopes(frame);
    REQUIRE(scopes.size() == 3);
    CHECK(scopes[0].kind == ScopeKind::Arguments);
    CHECK(scopes[1].kind == ScopeKind::Locals);
    CHECK(scopes[2].kind == ScopeKind::Statics);
    auto const read = [&](Scope const& scope) {
        return shownAll(symbols->variables(frame, scope, guest, 0, 100));
    };
    CHECK(read(scopes[0]) == Texts { "value = 0" });
    CHECK(read(scopes[1]) == Texts { "value = 0", "value = 0", "result = 0", "late = not yet declared" });
    CHECK(read(scopes[2]).size() == 7);
    CHECK(symbols->variables(frame, scopes[2], guest, 2, 3).end == WalkEnd::PageFull);
    // The same through rules of the embedder.
    auto rules = FormatterRules::read(R"({ "version": 1, "rules": [
        { "type": "int", "variants": [ { "when": ". > -1", "choice": { "text": "not negative" } } ] } ] })");
    REQUIRE(rules.has_value());
    auto const formatting =
        DwarfSymbols::create(map, { .formatters = { .embedder = { *std::move(rules) } } }).value();
    CHECK(shownAll(formatting->variables(frame, scopes[0], guest, 0, 100))
          == Texts { "value = not negative" });
    // A line of another file says nothing about what is declared later.
    frame.position->path = "/elsewhere.c";
    CHECK(read(scopes[1]).back() == "late = 0");
    CHECK(symbols->keptBytes() <= SymbolOptions {}.memoryBudget);
    // A frame without source has none.
    CHECK(symbols->variables(frame, { .kind = ScopeKind::Other }, guest, 0, 100).values.empty());
    auto damaged = LogicalFrame { .token = { .first = 1, .second = 1 } };
    CHECK(symbols->scopes(damaged).empty());
    CHECK(symbols->variables(damaged, scopes[1], guest, 0, 100).values.empty());
    CHECK(symbols->scopes({}).empty());
    CHECK(symbols->variables({}, scopes[1], guest, 0, 100).values.empty());
}

TEST_CASE("Variables.functionPointersAreNamedAsFramesAre", "[symbols]")
{
    auto const map = guestMap("shapes-o0-v4");
    auto const symbols = DwarfSymbols::create(map).value();
    // Another source looks the places up, so that this one names a function that it has not seen.
    auto const others = DwarfSymbols::create(map).value();
    auto const placeIn = [&](std::string_view function) {
        return others->placesOfFunction(function).value().places.front().location;
    };
    auto stack = FakeStack { { placeIn("run") } };
    auto const frame = symbols->stack(stack).front();
    auto guest = FakeGuest { 0x2'0000 };
    // All bytes are alike, and so are those of the pointer.
    constexpr auto Pointer = uint64_t { 0x0101'0101 };
    std::ranges::fill(guest.memory, std::byte { 1 });
    auto const pointer = [&] {
        for (auto const& value:
             symbols->variables(frame, { .kind = ScopeKind::Statics }, guest, 0, 100).values)
            if (value.name() == "globalOperation")
                return value.text();
        return std::string {};
    };
    CHECK(pointer() == "0x1010101");
    guest.functions[Pointer] = placeIn("weighted").offset - map.codeSectionOffset();
    CHECK(pointer() == "&geometry::weighted");
    auto weighted = FakeStack { { placeIn("weighted") } };
    CHECK(symbols->stack(weighted).front().function == "geometry::weighted");
    CHECK(pointer() == "&geometry::weighted");
    // An address of no code.
    for (auto const address: { 0xffff'ffffU, 0x00ff'ffffU })
    {
        guest.functions[Pointer] = address;
        CHECK(pointer() == "0x1010101");
    }
}

TEST_CASE("Variables.areNotAvailableInAPrologue", "[symbols]")
{
    auto const map = guestMap("scalars-o0-v4");
    auto const symbols = DwarfSymbols::create(map).value();
    auto const behind = symbols->placesOfFunction("shadowed").value().places.front().location;
    auto const first = map.locationOf(behind.function, 0).value();
    REQUIRE(symbols->prologueAt(first).has_value());
    auto guest = FakeGuest { 0x2'0000 };
    for (auto const index: std::views::iota(0U, 16U))
        guest.setLocal(index, 0x1000, 4);
    auto const argumentAt = [&](debug::CodeLocation const& where) {
        auto stack = FakeStack { { where } };
        return shownAll(symbols->variables(
            symbols->stack(stack).front(), { .kind = ScopeKind::Arguments }, guest, 0, 100));
    };
    CHECK(argumentAt(first) == Texts { "value = not available" });
    CHECK(argumentAt(behind) == Texts { "value = 0" });
}

TEST_CASE("Variables.sayWhyTheirPlaceCouldNotBeRead", "[symbols]")
{
    // The place itself is in memory: DW_OP_addr, DW_OP_deref.
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const function = made.begin(Tag::Subprogram, { named("f"), from(0), length(0x40) });
    made.add(
        Tag::Variable,
        { named("far"), ofType(integer), expression(At::Location, Bytes {}.u8(3).u32(0xffff'fff0).u8(6)) });
    made.end();
    auto stopped = Stopped { made };
    auto const entry = stopped.info.entryAt(function).value();
    auto const view = FrameView { .scope = entry, .function = entry, .pc = 0x10 };
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto reader = VariableReader { stopped.context, lists, view };
    auto const locals = variablesOf(view).locals;
    CHECK(shownAll(reader.page(locals, 0, 100)) == Texts { "far = outside of the memory" });
    stopped.guest.memory.clear();
    CHECK(shownAll(reader.page(locals, 0, 100)) == Texts { "far = no memory" });
}

TEST_CASE("Variables.sizeTellsTheWidth", "[symbols]")
{
    // Before DWARF 5 some expressions have a value only for who says how large the variable is.
    auto made = Description { { .version = 4, .addressSize = 8 } };
    auto const wide = made.base("long long", dwarf::Encoding::Signed, 8);
    auto const code = [](dwarf::At at, uint64_t value, std::size_t bytes) {
        return Given { .name = at,
                       .form = bytes == 8 ? Form::Addr : Form::Data4,
                       .value = Bytes {}.word(value, bytes) };
    };
    auto const function = made.begin(
        Tag::Subprogram,
        { code(At::LowPc, 0, 8), code(At::HighPc, 0x40, 4), expression(At::FrameBase, quotientOfLocal(1)) });
    made.add(Tag::Variable, { named("part"), ofType(wide), expression(At::Location, quotientOfLocal(0)) });
    made.add(Tag::Variable, { named("onFrame"), ofType(wide), onFrame(0x108 - 200'000'000'000) });
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.setLocal(0, 600'000'000'000, 8);
    stopped.guest.setLocal(1, static_cast<uint64_t>(-600'000'000'000), 8);
    stopped.guest.put(0x108, 42, 8);
    auto const entry = stopped.info.entryAt(function).value();
    auto const view = FrameView { .scope = entry, .function = entry, .pc = 0x10 };
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto reader = VariableReader { stopped.context, lists, view };
    CHECK(shownAll(reader.page(variablesOf(view).locals, 0, 100))
          == Texts { "part = -200000000000", "onFrame = 42" });
}

TEST_CASE("Variables.declaredInAnotherUnit", "[symbols]")
{
    // The numbers of files are a unit's own: a declaration in another one says nothing about this line.
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const declaration = made.add(Tag::Variable,
                                      { named("moved\xff"),
                                        ofType(integer),
                                        flag(At::Declaration),
                                        number(At::DeclFile, 1),
                                        number(At::DeclLine, 50) });
    made.unit();
    auto const function = made.begin(Tag::Subprogram, { named("f"), from(0), length(0x40) });
    made.add(Tag::Variable,
             { refers(At::Specification, declaration), expression(At::Location, valueOfLocal(0)) });
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.setLocal(0, 3, 4);
    auto const entry = stopped.info.entryAt(function).value();
    auto const view = FrameView { .scope = entry, .function = entry, .pc = 0x10, .line = 10, .files = { 1 } };
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto reader = VariableReader { stopped.context, lists, view };
    CHECK(shownAll(reader.page(variablesOf(view).locals, 0, 100)) == Texts { "moved\\xff = 3" });
}

TEST_CASE("Variables.whoseEntriesSayTooLittle", "[symbols]")
{
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    auto const function = made.begin(Tag::Subprogram, { named("f"), from(0), length(0x40) });
    // A line without its file does not say that the variable comes later.
    made.add(Tag::Variable,
             { named("somewhere"),
               ofType(integer),
               number(At::DeclLine, 99),
               expression(At::Location, valueOfLocal(0)) });
    // Behind a form that nobody knows there is nothing to read, a place least of all.
    made.add(Tag::Variable,
             { named("lost"),
               ofType(integer),
               Given { .name = At::Location, .form = static_cast<Form>(0x99), .value = {} } });
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.setLocal(0, 3, 4);
    auto const entry = stopped.info.entryAt(function).value();
    auto const view = FrameView { .scope = entry, .function = entry, .pc = 0x10, .line = 5, .files = { 1 } };
    auto lists = LocationLists { stopped.info.counters(), SymbolOptions {}.locationBudget };
    auto reader = VariableReader { stopped.context, lists, view };
    CHECK(shownAll(reader.page(variablesOf(view).locals, 0, 100))
          == Texts { "somewhere = 3", "lost = not available" });
}

TEST_CASE("Variables.whoseLocationListCannotBeRead", "[symbols]")
{
    // It begins behind the end of its section.
    auto made = Description { { .version = 4 } };
    auto const integer = made.integer();
    static_cast<void>(made.listed({ { .begin = 0, .end = 4, .expression = Bytes {}.u8(3).u32(0) } }));
    auto const variable = made.add(
        Tag::Variable,
        { named("lost"), ofType(integer), { At::Location, dwarf::Form::SecOffset, Bytes {}.u32(0x1000) } });
    auto const info = made.open();
    auto lists = LocationLists { info.counters(), SymbolOptions {}.locationBudget };
    auto const entry = info.entryAt(variable).value();
    auto const claims = lists.claimsAt(entry.attribute(At::Location).value().value(), 0);
    REQUIRE_FALSE(claims.has_value());
    CHECK(claims.error().section == dwarf::SectionId::Loc);
}
