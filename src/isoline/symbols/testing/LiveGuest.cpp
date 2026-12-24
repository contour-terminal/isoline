// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/testing/LiveGuest.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

namespace isoline::symbols::testing
{

namespace
{
    [[nodiscard]] api::Module loaded(api::Engine const& engine, std::span<std::byte const> bytes)
    {
        auto const module = engine.load(bytes);
        INFO((module.has_value() ? std::string {} : api::describe(module.error())));
        REQUIRE(module.has_value());
        return *module;
    }

    [[nodiscard]] api::Module loadedGuest(api::Engine const& engine, std::string_view guest)
    {
        auto const bytes = dwarf::testing::readGuestFile(std::format("{}.wasm", guest));
        return loaded(engine, std::as_bytes(std::span { bytes }));
    }
} // namespace

LiveGuest::LiveGuest(std::string_view guest, api::Dispatch dispatch, debug::DebuggerOptions const& options):
    _engine { api::EngineConfig { .features = FeatureSet::all(),
                                  .engine = api::ExecutionEngine::Interpreter,
                                  .dispatch = dispatch,
                                  .debugCode = api::DebugCode::Emitted } },
    _module { loadedGuest(_engine, guest) },
    _debugger { *this, options }
{
    auto symbols = DwarfSymbols::create(debug::CodeMap::of(_module).value());
    REQUIRE(symbols.has_value());
    _symbols = *std::move(symbols);
    auto store = api::Store::create(_engine,
                                    _allocator,
                                    api::StoreOptions { .limits = std::nullopt,
                                                        .stackFit = api::StackFit::FitToThisThread,
                                                        .debugger = &_debugger });
    REQUIRE(store.has_value());
    _store = *std::move(store);
}

LiveGuest::~LiveGuest() = default;

debug::Resume LiveGuest::onStop(debug::PausedGuest& guest)
{
    return onStopped ? onStopped(guest) : debug::Resume {};
}

void LiveGuest::breakAt(BreakpointPlaces const& places)
{
    for (auto const& place: places.places)
    {
        REQUIRE(_debugger.setBreakpoint(_module, place.location).has_value());
        _breakpoints.push_back(place);
    }
}

std::vector<SourcePosition> LiveGuest::linesAt(debug::CodeLocation const& where) const
{
    auto lines = std::vector<SourcePosition> {};
    for (auto const& each: _breakpoints)
        if (each.location == where)
            lines.push_back(each.position);
    return lines;
}

void LiveGuest::breakAtLineWith(std::string_view source, std::string_view text)
{
    auto const places = placesOf(*_symbols, std::format("/guest/{}", source), lineWith(source, text));
    REQUIRE(places.has_value());
    REQUIRE(places->position.line == lineWith(source, text));
    breakAt(*places);
}

api::Instance const& LiveGuest::instance()
{
    if (_instance == nullptr)
    {
        auto const instance = _store->instantiate(_module, api::Imports {});
        REQUIRE(instance.has_value());
        _instance = std::make_unique<api::Instance>(*instance);
        if (auto const initialize = _instance->typed<void()>("_initialize"))
            REQUIRE(initialize->call(*_store).has_value());
    }
    return *_instance;
}

std::expected<int32_t, api::CallError> LiveGuest::call(std::string_view name,
                                                       std::vector<int32_t> const& arguments)
{
    auto const function = instance().function(name);
    REQUIRE(function.has_value());
    auto values = std::vector<api::Value> {};
    for (auto const argument: arguments)
        values.emplace_back(api::I32 { static_cast<uint32_t>(argument) });
    auto results = std::vector<api::Value>(function->type().results.size());
    return instance().call(*function, values, results).transform([&results] {
        return results.empty() ? 0 : static_cast<int32_t>(std::get<api::I32>(results.front()).bits);
    });
}

int32_t LiveGuest::run()
{
    auto const result = call("run");
    REQUIRE(result.has_value());
    return *result;
}

PausedProgram LiveGuest::program(debug::PausedGuest& paused)
{
    auto const modules = std::to_array<ModuleSymbols>({ { .module = _module, .source = *_symbols } });
    return PausedProgram { paused, modules };
}

api::Module LiveGuest::load(std::span<std::byte const> bytes) const
{
    return loaded(_engine, bytes);
}

} // namespace isoline::symbols::testing
