// SPDX-License-Identifier: Apache-2.0
//
// A debugger for a guest's C++ source (docs/debug-symbols.md): it stops at a line, shows the call stack and
// the variables with a std::map among them, changes one, steps over a line and into a function, and lets the
// guest go on to another result. The guest is debug_source/inventory.cpp, compiled with debug information.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace api = isoline::api;
namespace debug = isoline::debug;
namespace symbols = isoline::symbols;

namespace
{

// --8<-- [start:value]
/// Prints a variable, and what is in it: the elements of a container, the members of a structure.
void print(symbols::Value const& value, std::size_t indent)
{
    std::println("{:{}}{} = {}", "", indent, value.name(), value.text());
    if (value.childCount() == 0)
        return;
    // A page of them: a container may have millions.
    auto const page = value.children(0, 10);
    for (auto const& child: page.values)
        print(child, indent + 2);
    // A list may be broken behind sound elements, and only the end of the page tells.
    auto const& end = symbols::WalkEndTable.at(static_cast<std::size_t>(page.end));
    auto const note = page.end == symbols::WalkEnd::PageFull ? std::string_view { "more" } : end.message;
    if (!note.empty())
        std::println("{:{}}({})", "", indent + 2, note);
}
// --8<-- [end:value]

// --8<-- [start:client]
/// The debugger's client: it stands in for a person, who asks for a step in and then lets the guest go.
class Client final: public debug::IDebugHandler
{
  public:
    /// @param module The guest's module, and its source, which must outlive this.
    /// @param line The line the breakpoint is for.
    Client(symbols::ModuleSymbols module, symbols::SourcePosition line):
        _modules { std::move(module) }, _line { std::move(line) }
    {
    }

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        auto program = symbols::PausedProgram { guest, _modules };
        // Within a step the guest stops at places that are nothing to show. The driver knows how to go on.
        if (auto plan = _driver.stopped(program, guest.reason(), std::span { &_line, 1 }))
            return *std::move(plan);
        for (;;)
        {
            show(program);
            auto const next = _next < Steps.size() ? Steps.at(_next++) : debug::ResumeKind::Continue;
            if (auto plan = _driver.step(next))
                return *std::move(plan);
            // The step went into an inlined call that is about to begin, and nothing ran: show that.
        }
    }

  private:
    /// Shows where the guest stands, and the innermost frame's variables.
    void show(symbols::PausedProgram& program)
    {
        if (_driver.shown().empty())
            return; // At a trap there may be no frame left.
        for (auto const& frame: _driver.shown())
            std::println("{} at {}:{}",
                         frame.function,
                         frame.position ? frame.position->path : "?",
                         frame.position ? frame.position->line : 0);
        auto const& frame = _driver.shown().front();
        auto* const source = program.sourceOf(frame.physicalFrame);
        if (source == nullptr)
            return; // A function of a module without debug information.
        for (auto const& scope: source->scopes(frame))
        {
            // A program may have thousands of static variables: show them when somebody asks.
            if (scope.kind == symbols::ScopeKind::Statics)
                continue;
            std::println("  {}", scope.name);
            auto const page = source->variables(frame, scope, program.guest(frame.physicalFrame), 0, 100);
            for (auto const& variable: page.values)
            {
                print(variable, 4);
                // The first time, what a person types over a value.
                if (variable.name() != "plums" || std::exchange(_isChanged, true))
                    continue;
                if (auto const written = variable.write("6"); !written)
                    std::println("    not changed: {}", symbols::describe(written.error()));
                else
                    std::println("    plums is now {}", variable.text());
            }
        }
    }

    static constexpr auto Steps = std::array { debug::ResumeKind::StepOver, debug::ResumeKind::StepIn };

    std::array<symbols::ModuleSymbols, 1> _modules; ///< Each module of the program that has a source.
    symbols::SourcePosition _line;
    symbols::StepDriver _driver;
    std::size_t _next = 0;
    bool _isChanged = false;
};
// --8<-- [end:client]

/// The bytes of a file.
[[nodiscard]] std::vector<char> read(char const* path)
{
    auto file = std::ifstream { path, std::ios::binary };
    if (!file)
        website::fail("cannot read the guest");
    return { std::istreambuf_iterator { file }, {} };
}

} // namespace

int main()
{
    // --8<-- [start:open]
    auto const engine = api::Engine { api::EngineConfig { .debugCode = api::DebugCode::Emitted } };
    auto const bytes = read("inventory.wasm");
    auto const module = engine.load(std::as_bytes(std::span { bytes }));
    if (!module)
        website::fail(api::describe(module.error()));
    auto const map = debug::CodeMap::of(*module);
    if (!map)
        website::fail("the module has no debug code");

    // The compiler knew the source's directory as /guest. Here it is another one.
    auto options = symbols::SymbolOptions {};
    options.prefixes = { { .debugInformation = "/guest", .client = "debug_source" } };
    // The containers of the C++ library are shown by their elements. This is a type of the program's own.
    auto rules = symbols::FormatterRules::read(R"({ "version": 1, "rules": [
      { "type": "Item", "variants": [ { "summary": "{count} at {price}",
                                        "fields": { "members": [] } } ] } ] })");
    if (!rules)
        website::fail(rules.error().message);
    options.formatters.user = { *std::move(rules) };
    auto const source = symbols::DwarfSymbols::create(*map, options);
    if (!source)
        website::fail(symbols::describe(source.error()));
    // --8<-- [end:open]

    // --8<-- [start:breakpoint]
    auto const line = uint32_t { 31 }; // stock["plums"] = …
    auto const places = (*source)->placesOf("debug_source/inventory.cpp", std::span { &line, 1 }).front();
    if (!places)
        website::fail(symbols::describe(places.error()));
    // The line really used: one without code is moved to the next that has some.
    auto client = Client { { .module = *module, .source = **source }, places->position };
    auto debugger = debug::Debugger { client };
    // An inlined function, or a template, has its line in several places.
    for (auto const& place: places->places)
        if (!debugger.setBreakpoint(*module, place.location))
            website::fail("the breakpoint was refused");
    // --8<-- [end:breakpoint]

    auto memory = api::HeapMemoryAllocator {};
    auto storeOptions = api::StoreOptions {};
    storeOptions.debugger = &debugger;
    storeOptions.stackFit = api::StackFit::FitToThisThread;
    auto const store = api::Store::create(engine, memory, storeOptions);
    if (!store)
        website::fail("cannot make a store");
    auto const instance = website::start(**store, *module);
    // A reactor's own start, which constructs its global objects.
    if (auto const initialize = instance.typed<void()>("_initialize");
        initialize && !initialize->call(**store))
        website::fail("_initialize() failed");
    auto const run = instance.typed<int32_t()>("run");
    if (!run)
        website::fail("the guest has no function run()");
    auto const worth = run->call(**store);
    if (!worth)
        website::fail("run() failed");
    std::println("run() = {}", *worth); // With 4 plums it is 875.
    return *worth == 1175 ? EXIT_SUCCESS : EXIT_FAILURE;
}
