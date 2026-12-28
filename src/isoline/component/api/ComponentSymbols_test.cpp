// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/api/testing/DebuggedComponent.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/WasmSymbols.hpp>
#include <isoline/text/ModuleWriter.hpp>

// A component without debug information as a debugger's client shows it: isoline::symbols and isoline::text
// on the debugger of a component store, as docs/debug-symbols.md and docs/embedding.md tell a client to join
// them.

namespace isoline::component::api
{

namespace
{

    using debug::ResumeKind;
    using Texts = std::vector<std::string>;

    /// Two core modules of two components: `steps` calls `callee` beside it and `posted` in the other one,
    /// and `drops` a resource it does not have. An async lift runs on a fiber, any other on the host's stack.
    constexpr auto Guest = std::string_view { R"((component
      (component $other
        (core module $n
          (func $posted (export "posted") (result i32) (i32.add (i32.const 3) (i32.const 4))))
        (core instance $i (instantiate $n))
        (func (export "posted") (result u32) (canon lift (core func $i "posted"))))
      (instance $o (instantiate $other))
      (core func $posted (canon lower (func $o "posted")))
      (type $r (resource (rep i32)))
      (core func $drop (canon resource.drop $r))
      (core module $m
        (import "" "posted" (func $posted (result i32)))
        (import "" "drop" (func $drop (param i32)))
        (global $count (mut i32) (i32.const 5))
        (global $ratio f64 (f64.const 0.5))
        (func $callee (param i32) (result i32) (local $twice i64)
          (local.set $twice (i64.extend_i32_u (i32.mul (local.get 0) (i32.const 2))))
          (i32.add (local.get 0) (i32.const 1)))
        (func $steps (export "steps") (result i32)
          (i32.add (call $callee (i32.const 1)) (i32.add (call $posted) (global.get $count))))
        (func $drops (export "drops") (result i32)
          (i32.const 9) (call $drop (i32.const 77)) (drop) (i32.const 0)))
      (core instance $i (instantiate $m (with "" (instance
        (export "posted" (func $posted)) (export "drop" (func $drop))))))
      (func (export "steps") async (result u32) (canon lift (core func $i "steps")))
      (func (export "drops") async (result u32) (canon lift (core func $i "drops")))
      (func (export "plain") (result u32) (canon lift (core func $i "steps")))
    ))" };

    /// The component under a debugger whose client is made of the symbol library.
    class Client
    {
      public:
        explicit Client(debug::DebuggerOptions const& options = {}):
            _guest { isoline::api::availableDispatches().front(), options },
            _config { .features = runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Interpreter)
                                      .features.with(ComponentFeature::Threading)
                                      .with(ComponentFeature::MoreAsyncBuiltins),
                      .debugger = &_guest.debugger },
            _component { _guest.load(runtime::testing::componentOfText(Guest), _config) }
        {
            // The printers keep references into the maps.
            _maps.reserve(_component.coreModules().size());
            for (auto const& module: _component.coreModules())
            {
                auto map = debug::CodeMap::of(module);
                REQUIRE(map.has_value());
                auto const& kept = _maps.emplace_back(*std::move(map));
                _sources.push_back(std::make_unique<symbols::WasmSymbols>(kept));
                _modules.push_back({ .module = module, .source = *_sources.back() });
                _printers.push_back(std::make_unique<isoline::text::InstructionPrinter>(
                    kept.module(), isoline::text::WriterOptions { .maxTextBytes = 4096 }));
            }
            _guest.answer = [this](debug::PausedGuest& paused) {
                return stopped(paused);
            };
        }

        /// Sets a breakpoint on the functions of a name (REQUIRE: there is one, in one module).
        void breakAt(std::string_view name)
        {
            auto set = 0;
            for (auto const index: std::views::iota(std::size_t { 0 }, _modules.size()))
                if (auto const places = _sources[index]->placesOfFunction(name))
                    for (auto const& place: places->places)
                    {
                        auto const breakpoint =
                            _guest.debugger.setBreakpoint(_modules[index].module, place.location);
                        REQUIRE(breakpoint.has_value());
                        ++set;
                    }
            REQUIRE(set == 1);
        }

        /// Calls an export of the component, and turns the store until nothing moves.
        /// @param name The export.
        /// @param kinds How each stop shown is answered; the last ones with ResumeKind::Continue.
        /// @return What was shown at each: the frames, the instruction, the values, and a trap's reason.
        [[nodiscard]] Texts show(std::string_view name, std::deque<ResumeKind> kinds)
        {
            _kinds = std::move(kinds);
            auto made = ComponentStore::create(_guest.engine, _guest.allocator, _config);
            REQUIRE(made.has_value());
            _store.emplace(std::move(*made));
            auto linker = Linker { _config };
            auto const instance = testing::instanceOf(_store->instantiate(_component, linker));
            auto const function = testing::lookup(instance, name);
            REQUIRE(function.has_value());
            auto arguments = instance.argumentsFor(*function);
            REQUIRE(arguments.has_value());
            auto const built = arguments->finish();
            REQUIRE(built.has_value());
            auto const pending = _store->callAsync(*function, *built);
            for ([[maybe_unused]] auto const turn: std::views::iota(0, 100))
            {
                auto const ticked = _store->tick();
                if (!ticked || *ticked != TickResult::Ran)
                    break;
            }
            _hasReturned = pending.has_value() && pending->state() == PendingState::Returned;
            return std::exchange(_shown, {});
        }

        /// Whether the call of the last show() returned.
        [[nodiscard]] bool hasReturned() const noexcept { return _hasReturned; }

      private:
        /// What the handler answers at a stop.
        [[nodiscard]] std::optional<debug::Resume> stopped(debug::PausedGuest& paused)
        {
            auto program = symbols::PausedProgram { paused, _modules };
            if (auto plan = _driver.stopped(program, paused.reason()))
                return plan;
            auto plan = std::optional<debug::Resume> {};
            while (!plan.has_value())
            {
                _shown.push_back(textOf(program));
                auto const kind = _kinds.empty() ? ResumeKind::Continue : _kinds.front();
                if (!_kinds.empty())
                    _kinds.pop_front();
                plan = _driver.step(kind);
            }
            return plan;
        }

        /// The stop as a person sees it.
        [[nodiscard]] std::string textOf(symbols::PausedProgram& program) const
        {
            auto text = std::string {};
            for (auto const& frame: _driver.shown())
                text += (frame.function.empty() ? "host" : frame.function) + " ";
            text += "| " + instructionOf(program);
            auto const& frame = _driver.shown().front();
            auto* const source = program.sourceOf(frame.physicalFrame);
            REQUIRE(source != nullptr);
            for (auto const& scope: source->scopes(frame))
            {
                auto const page = source->variables(frame, scope, program.guest(frame.physicalFrame), 0, 10);
                text += std::format(" | {}", scope.name);
                for (auto const& value: page.values)
                    text += std::format(" {}={}", value.typeName(), value.text());
                if (page.end == symbols::WalkEnd::NotReadable)
                    text += " not readable";
            }
            auto const trap = _store->trapMessage();
            return trap.empty() ? text : text + " | " + trap;
        }

        /// The text of the instruction that the guest stands at.
        [[nodiscard]] std::string instructionOf(symbols::PausedProgram& program) const
        {
            auto const code = program.innermost();
            REQUIRE(code.where.has_value());
            for (auto const index: std::views::iota(std::size_t { 0 }, _sources.size()))
                if (_sources[index].get() == code.source)
                {
                    auto const instruction = _maps[index].instructionAt(*code.where);
                    REQUIRE(instruction.has_value());
                    auto const text = _printers[index]->textOf(code.where->function, *instruction);
                    REQUIRE(text.has_value());
                    return *text;
                }
            FAIL("the guest stands in no module of the component");
            return {};
        }

        testing::DebuggedComponent _guest;
        ComponentConfig _config;
        Component _component;
        std::vector<debug::CodeMap> _maps {};
        std::vector<std::unique_ptr<symbols::WasmSymbols>> _sources {};
        std::vector<symbols::ModuleSymbols> _modules {};
        std::vector<std::unique_ptr<isoline::text::InstructionPrinter>> _printers {};
        symbols::StepDriver _driver {};
        std::deque<ResumeKind> _kinds {};
        Texts _shown {};
        std::optional<ComponentStore> _store {};
        bool _hasReturned = false;
    };

} // namespace

TEST_CASE("ComponentSymbols.showAndStepThroughAComponentWithoutDebugInformation")
{
    auto client = Client {};
    client.breakAt("callee");
    client.breakAt("posted");
    // In callee by an instruction, out of it, and over the call, which ends at the breakpoint in the other
    // component's module.
    auto const shown = client.show(
        "steps", { ResumeKind::StepIn, ResumeKind::StepOver, ResumeKind::StepOut, ResumeKind::StepOver });
    CHECK(shown
          == Texts {
              "callee steps | local.get 0 | Locals i32=1 i64=0 | Operands | Globals i32=5 f64=0.5",
              "callee steps | i32.const 2 | Locals i32=1 i64=0 | Operands i32=1 | Globals i32=5 f64=0.5",
              "callee steps | i32.mul | Locals i32=1 i64=0 | Operands i32=1 i32=2 | Globals i32=5 f64=0.5",
              "steps | call 0 | Operands i32=2 | Globals i32=5 f64=0.5",
              "posted host steps | i32.const 3 | Operands" });
    CHECK(client.hasReturned());
}

TEST_CASE("ComponentSymbols.stepIntoAndOutOfAnotherComponentOnTheHostsStack")
{
    auto client = Client {};
    client.breakAt("callee");
    // Out of callee to the call of posted, into that, and out to behind the call.
    auto const shown = client.show("plain", { ResumeKind::StepOut, ResumeKind::StepIn, ResumeKind::StepOut });
    CHECK(shown
          == Texts { "callee steps | local.get 0 | Locals i32=1 i64=0 | Operands | Globals i32=5 f64=0.5",
                     "steps | call 0 | Operands i32=2 | Globals i32=5 f64=0.5",
                     "posted host steps | i32.const 3 | Operands",
                     "steps | global.get 0 | Operands i32=2 i32=7 | Globals i32=5 f64=0.5" });
    CHECK(client.hasReturned());
}

TEST_CASE("ComponentSymbols.showATrapOfTheComponentModel")
{
    auto client = Client { { .traps = debug::StopOnTrap::Yes } };
    CHECK(client.show("drops", {})
          == Texts {
              "drops | call 1 | Operands not readable | Globals i32=5 f64=0.5 | unknown handle index 77" });
    CHECK_FALSE(client.hasReturned());
}

TEST_CASE("ComponentSymbols.betweenTwoTurnsAFrameHasAPlaceAndNoValues")
{
    constexpr auto Waits = std::string_view { R"((component
      (core func $yield (canon thread.yield))
      (core module $m
        (import "" "yield" (func $yield (result i32)))
        (memory 1)
        (global $count (mut i32) (i32.const 5))
        (func (export "waits") (result i32) (call $yield)))
      (core instance $i (instantiate $m (with "" (instance (export "yield" (func $yield))))))
      (func (export "waits") async (result u32) (canon lift (core func $i "waits")))
    ))" };
    auto guest = testing::DebuggedComponent { isoline::api::availableDispatches().front(), {} };
    auto const config =
        ComponentConfig { .features =
                              runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Interpreter)
                                  .features.with(ComponentFeature::Threading)
                                  .with(ComponentFeature::MoreAsyncBuiltins),
                          .debugger = &guest.debugger };
    auto const component = guest.load(runtime::testing::componentOfText(Waits), config);
    auto store = ComponentStore::create(guest.engine, guest.allocator, config);
    REQUIRE(store.has_value());
    auto linker = Linker { config };
    auto const instance = testing::instanceOf(store->instantiate(component, linker));
    auto const function = testing::lookup(instance, "waits");
    REQUIRE(function.has_value());
    auto arguments = instance.argumentsFor(*function);
    REQUIRE(arguments.has_value());
    auto const built = arguments->finish();
    REQUIRE(built.has_value());
    auto const pending = store->callAsync(*function, *built);
    REQUIRE(pending.has_value());

    auto const waiting = guest.debugger.suspended();
    REQUIRE(waiting.size() == 1);
    auto stack = symbols::PausedGuestStack { waiting.front(), component.coreModules().front() };
    auto const frames = std::views::iota(uint32_t { 0 }, stack.count());
    auto const place =
        std::ranges::find_if(frames, [&](uint32_t frame) { return stack.locationOf(frame).has_value(); });
    REQUIRE(place != frames.end());
    auto& nothing = stack.guest(*place);
    CHECK(&nothing == &stack.guest(*place));
    auto bytes = std::array<std::byte, 4> {};
    CHECK(nothing.readMemory(0, bytes) == std::unexpected { symbols::ReadError::NoMemory });
    CHECK(nothing.writeMemory(0, bytes) == std::unexpected { symbols::WriteError::ReadOnly });
    CHECK_FALSE(nothing.readWasm(symbols::WasmSpace::Local, 0).has_value());
    CHECK(nothing.writeWasm(symbols::WasmSpace::Local, 0, { .size = 4 })
          == std::unexpected { symbols::WriteError::ReadOnly });
    CHECK_FALSE(nothing.functionAt(0).has_value());
}

} // namespace isoline::component::api
