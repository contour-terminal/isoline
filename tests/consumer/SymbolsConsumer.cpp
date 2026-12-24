// SPDX-License-Identifier: Apache-2.0
//
// The installed symbol library, isoline::symbols, used through its headers (mode include-symbols of
// ConsumerModes.cmake): the consumer asks find_package() for component symbols alone, which brings core,
// dwarf and json. Opens debug information, written here by hand, under another directory than it names. Exits
// 0 if and only if each step gave what it should; otherwise it names the check that failed.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

namespace
{

/// Reports the failed @p check on stderr.
/// @param check The check, as the source spells it.
/// @return The exit status of a failed run.
int fail(char const* check)
{
    std::fputs("symbols-consumer: check failed: ", stderr);
    std::fputs(check, stderr);
    std::fputs("\n", stderr);
    return 1;
}

// A unit of DWARF 4, compiled from src/a.c in /guest, without code.

/// .debug_abbrev: a compilation unit with the place of its line table, its directory and its name.
constexpr auto Abbreviations =
    std::to_array<uint8_t>({ 1, 0x11, 0, 0x10, 0x17, 0x1b, 0x08, 0x03, 0x08, 0, 0, 0 });

/// .debug_info: the header and the unit's entry.
constexpr auto Info =
    std::to_array<uint8_t>({ 27,  0,   0,   0,   4,   0,   0, 0,   0,   0,   4,   1,   0,   0,   0, 0,
                             '/', 'g', 'u', 'e', 's', 't', 0, 's', 'r', 'c', '/', 'a', '.', 'c', 0 });

/// .debug_line: a table that names the file and has no rows.
constexpr auto Lines =
    std::to_array<uint8_t>({ 37, 0, 0, 0, 4, 0, 31, 0, 0,   0,   1,   1,   1,   0xfb, 14,  13, 0, 1, 1, 1, 1,
                             0,  0, 0, 1, 0, 0, 1,  0, 's', 'r', 'c', '/', 'a', '.',  'c', 0,  0, 0, 0, 0 });

/// Opens the debug information above, and asks for its files and their lines.
/// @param map The module's code.
/// @return The exit status.
int checkSource(isoline::debug::CodeMap const& map)
{
    auto sections = isoline::dwarf::Sections {};
    sections[isoline::dwarf::SectionId::Abbrev] = std::as_bytes(std::span { Abbreviations });
    sections[isoline::dwarf::SectionId::Info] = std::as_bytes(std::span { Info });
    sections[isoline::dwarf::SectionId::Line] = std::as_bytes(std::span { Lines });
    auto const symbols = isoline::symbols::DwarfSymbols::createFrom(
        map, sections, { .prefixes = { { .debugInformation = "/guest", .client = R"(C:\work)" } } });
    if (!symbols.has_value())
        return fail("DwarfSymbols::createFrom(...).has_value()");
    if ((*symbols)->files() != std::vector<std::string> { R"(C:\work\src\a.c)" })
        return fail(R"(files() == { "C:\work\src\a.c" })");
    auto const line = uint32_t { 1 };
    auto const known = (*symbols)->placesOf(R"(c:\work\src\a.c)", std::span { &line, 1 });
    if (known.front().has_value() || known.front().error().code != isoline::symbols::SymbolErrorCode::NoCode)
        return fail("placesOf(a.c).front().error().code == SymbolErrorCode::NoCode");
    auto const unknown = (*symbols)->placesOf("b.c", std::span { &line, 1 });
    if (unknown.front().has_value()
        || unknown.front().error().code != isoline::symbols::SymbolErrorCode::NoSuchFile)
        return fail("placesOf(b.c).front().error().code == SymbolErrorCode::NoSuchFile");
    return 0;
}

/// The expressions of conditions and watches.
/// @return The exit status.
int checkExpressions()
{
    auto const expression = isoline::symbols::Expression::parse("a.b[3] > 5 && *p == 2");
    if (!expression.has_value() || expression->text() != "a.b[3] > 5 && *p == 2")
        return fail("Expression::parse(...).has_value()");
    auto const refused = isoline::symbols::Expression::parse("flags & 4 == 0");
    if (refused.has_value() || refused.error().code != isoline::symbols::ExpressionErrorCode::MixedBitwise
        || isoline::symbols::describe(refused.error(), "flags & 4 == 0").empty())
        return fail("Expression::parse(...).error().code == ExpressionErrorCode::MixedBitwise");
    return 0;
}

} // namespace

int main()
{
    // The smallest module: the magic number and the version.
    constexpr auto Module = std::to_array<uint8_t>({ 0x00, 'a', 's', 'm', 1, 0, 0, 0 });
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {
        .engine = isoline::api::ExecutionEngine::Interpreter,
        .debugCode = isoline::api::DebugCode::Emitted } };
    auto const module = engine.load(std::as_bytes(std::span { Module }));
    if (!module.has_value())
        return fail("engine.load(Module).has_value()");
    auto const map = isoline::debug::CodeMap::of(*module);
    if (!map.has_value())
        return fail("CodeMap::of(*module).has_value()");
    auto const symbols = isoline::symbols::DwarfSymbols::create(*map);
    if (symbols.has_value() || symbols.error().code != isoline::symbols::SymbolErrorCode::NoDebugInformation)
        return fail("DwarfSymbols::create(...).error().code == SymbolErrorCode::NoDebugInformation");
    auto driver = isoline::symbols::StepDriver {};
    auto const plan = driver.step(isoline::debug::ResumeKind::StepOver);
    if (!plan.has_value() || plan->kind != isoline::debug::ResumeKind::StepOver || !driver.shown().empty())
        return fail("StepDriver {}.step(StepOver) is a step");
    if (auto const status = checkSource(*map); status != 0)
        return status;
    return checkExpressions();
}
