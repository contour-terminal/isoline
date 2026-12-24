// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/testing/TestModule.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

namespace isoline::symbols::testing
{

using dwarf::LineFlags;
using dwarf::testing::Bytes;

debug::CodeMap codeMapOf(std::span<std::byte const> module)
{
    auto const engine = api::Engine { api::EngineConfig { .features = FeatureSet::all(),
                                                          .engine = api::ExecutionEngine::Interpreter,
                                                          .debugCode = api::DebugCode::Emitted } };
    auto const loaded = engine.load(module);
    REQUIRE(loaded.has_value());
    auto map = debug::CodeMap::of(*loaded);
    REQUIRE(map.has_value());
    return *std::move(map);
}

debug::CodeMap guestMap(std::string_view name)
{
    auto const bytes = dwarf::testing::readGuestFile(std::string { name } + ".wasm");
    return codeMapOf(std::as_bytes(std::span { bytes }));
}

uint32_t lineWith(std::string_view file, std::string_view text)
{
    auto const source = dwarf::testing::readGuestFile(file);
    auto const at = source.find(text);
    REQUIRE(at != std::string::npos);
    return 1 + static_cast<uint32_t>(std::ranges::count(source | std::views::take(at), '\n'));
}

std::vector<std::byte> moduleOf(
    std::span<std::vector<uint8_t> const> bodies,
    std::initializer_list<std::pair<std::string_view, std::vector<std::byte>>> customs)
{
    auto builder = binary::testing::ModuleBuilder {}
                       .type(binary::FuncType {})
                       .tag(0)
                       .table({ .element = binary::FuncRef, .limits = { .min = 1, .max = 1 } });
    for (auto const& body: bodies)
        builder.function(0, {}, body);
    auto const code = builder.build();
    auto module = std::vector<std::byte> { code.begin(), code.end() };
    for (auto const& [name, bytes]: customs)
    {
        auto content = Bytes {}.uleb(name.size());
        for (auto const letter: name)
            content.u8(static_cast<uint8_t>(letter));
        for (auto const byte: bytes)
            content.u8(std::to_integer<uint8_t>(byte));
        auto const section = Bytes {}.u8(0).uleb(content.size()).append(content);
        module.insert(module.end(), section.view().begin(), section.view().end());
    }
    return module;
}

uint64_t addressOf(debug::CodeMap const& map, uint32_t function, uint32_t byte)
{
    auto const body = map.bodyOf(function);
    REQUIRE(body.has_value());
    return uint64_t { body->begin } - map.codeSectionOffset() + byte;
}

void LineProgram::address(uint64_t address)
{
    _bytes.u8(0).u8(5).u8(2).u32(address); // DW_LNE_set_address
}

LineProgram& LineProgram::row(
    uint64_t address, uint32_t file, uint32_t line, LineFlags flags, uint32_t column)
{
    this->address(address);
    _bytes.u8(4).uleb(file);                     // DW_LNS_set_file
    _bytes.u8(3).sleb(int64_t { line } - _line); // DW_LNS_advance_line
    _bytes.u8(5).uleb(column);                   // DW_LNS_set_column
    if ((flags | LineFlags::PrologueEnd) == flags)
        _bytes.u8(10); // DW_LNS_set_prologue_end
    if (holds(flags, LineFlags::IsStatement) != holds(_statement, LineFlags::IsStatement))
    {
        _bytes.u8(6); // DW_LNS_negate_stmt
        _statement = holds(flags, LineFlags::IsStatement) ? LineFlags::IsStatement : LineFlags::None;
    }
    _bytes.u8(1); // DW_LNS_copy
    _line = line;
    return *this;
}

LineProgram& LineProgram::end(uint64_t address)
{
    this->address(address);
    _bytes.u8(0).u8(1).u8(1); // DW_LNE_end_sequence
    _line = 1;
    _statement = LineFlags::IsStatement;
    return *this;
}

uint32_t lineTable(dwarf::testing::SectionBuilder& builder,
                   std::span<std::string_view const> files,
                   LineProgram const& program,
                   uint32_t directory)
{
    // One byte an instruction, one operation in it, statements by default, and special opcodes from 13 on.
    auto header = Bytes {}.u8(1).u8(1).u8(1).u8(0xfb).u8(14).u8(13);
    header.raw({ 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1 });
    header.u8(0); // No directories.
    for (auto const file: files)
        header.string(file).uleb(directory).uleb(0).uleb(0);
    header.u8(0);
    auto& section = builder.section(dwarf::SectionId::Line);
    auto const offset = section.size();
    auto const content = Bytes {}.u16(4).u32(header.size()).append(header).append(program.bytes());
    section.u32(content.size()).append(content);
    return offset;
}

} // namespace isoline::symbols::testing
