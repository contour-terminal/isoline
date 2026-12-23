// SPDX-License-Identifier: Apache-2.0
//
// The installed symbol library, isoline::symbols, used through its headers (mode include-symbols of
// ConsumerModes.cmake): the consumer asks find_package() for component symbols alone, which brings core,
// dwarf and json. Finds a file by a path of another system. Exits 0 if and only if each step gave what it
// should; otherwise it names the check that failed.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <utility>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SourceFiles.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>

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

} // namespace

int main()
{
    auto const prefixes = std::to_array<isoline::symbols::PathPrefix>(
        { { .debugInformation = "/guest", .client = R"(C:\work)" } });
    auto files = isoline::symbols::SourceFiles { prefixes };
    files.add("/guest/src/a.c", { .table = 0, .number = 1 });
    auto const file = files.find(R"(c:\work\src\a.c)");
    if (!file.has_value())
        return fail("files.find(...).has_value()");
    if (file->path != R"(C:\work\src\a.c)")
        return fail(R"(file->path == "C:\work\src\a.c")");
    if (files.find("b.c").has_value())
        return fail(R"(!files.find("b.c").has_value())");

    // The smallest module: the magic number and the version.
    constexpr auto Module = std::to_array<uint8_t>({ 0x00, 'a', 's', 'm', 1, 0, 0, 0 });
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {
        .engine = isoline::api::ExecutionEngine::Interpreter,
        .debugCode = isoline::api::DebugCode::Emitted } };
    auto const module = engine.load(std::as_bytes(std::span { Module }));
    if (!module.has_value())
        return fail("engine.load(Module).has_value()");
    auto map = isoline::debug::CodeMap::of(*module);
    if (!map.has_value())
        return fail("CodeMap::of(*module).has_value()");
    auto const symbols = isoline::symbols::DwarfSymbols::create(*std::move(map));
    if (symbols.has_value() || symbols.error().code != isoline::symbols::SymbolErrorCode::NoDebugInformation)
        return fail("DwarfSymbols::create(...).error().code == SymbolErrorCode::NoDebugInformation");
    auto driver = isoline::symbols::StepDriver {};
    auto const plan = driver.step(isoline::debug::ResumeKind::StepOver);
    if (!plan.has_value() || plan->kind != isoline::debug::ResumeKind::StepOver || !driver.shown().empty())
        return fail("StepDriver {}.step(StepOver) is a step");
    return 0;
}
