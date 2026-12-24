// SPDX-License-Identifier: Apache-2.0
#pragma once

// A component under a debugger, for the tests of isoline::debug on a component store: an engine of debug
// code, a handler that records what it is told as text, and breakpoints by the names of functions.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/interpreter/Dispatch.hpp>

namespace isoline::component::api::testing
{

/// The name of function @p function of @p module, by its name section; its index where that gives none.
[[nodiscard]] inline std::string functionName(isoline::api::Module const& module, uint32_t function)
{
    auto const map = debug::CodeMap::of(module);
    REQUIRE(map.has_value());
    for (auto const& section: map->customSections())
        if (section.name == isoline::binary::NameSectionName)
            if (auto const names = isoline::binary::decodeNameSection(section.bytes))
                for (auto const& entry:
                     names->direct.at(static_cast<std::size_t>(isoline::binary::NameKind::Function)))
                    if (entry.index == function)
                        return entry.name;
    return std::format("#{}", function);
}

/// Which frames a stop's text lists.
enum class StopText : uint8_t
{
    AllFrames,   ///< Every one, the newest first.
    NewestFrame, ///< The newest alone.
};

/// The steps an entry into a debugged component may take: no test's guest needs as many, so that one that
/// loops for ever because nothing stopped it fails its test (Trap{StepLimitExceeded}), and does not hang it.
inline constexpr auto DebuggedSteps = uint64_t { 1'000'000 };

/// A debugger whose handler records each stop as text, "Breakpoint callee f", its reason and the names of its
/// frames' functions, and answers as the test says; and an engine of debug code for the components it debugs.
class DebuggedComponent final: public debug::IDebugHandler
{
  public:
    /// Asked at each stop, once it is recorded, before the test's list of answers.
    using Answer = std::function<std::optional<debug::Resume>(debug::PausedGuest&)>;

    /// @param dispatch The interpreter's dispatch.
    /// @param options The debugger's.
    /// @param text What a stop's text lists.
    /// @param limits The stores' limits.
    /// @param code Whether the engine makes debug code; without it no store takes the debugger.
    explicit DebuggedComponent(interpreter::Dispatch dispatch,
                               debug::DebuggerOptions const& options = {},
                               StopText text = StopText::AllFrames,
                               isoline::api::StoreLimits const& limits = { .maxSteps = DebuggedSteps },
                               isoline::api::DebugCode code = isoline::api::DebugCode::Emitted):
        engine { isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Interpreter,
                                              .dispatch = dispatch,
                                              .debugCode = code,
                                              .store = limits } },
        debugger { *this, options },
        _text { text }
    {
    }

    DebuggedComponent(DebuggedComponent const&) = delete;
    DebuggedComponent(DebuggedComponent&&) = delete;
    DebuggedComponent& operator=(DebuggedComponent const&) = delete;
    DebuggedComponent& operator=(DebuggedComponent&&) = delete;
    ~DebuggedComponent() override = default;

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        auto text = std::string { reasonName(guest.reason()) };
        for (auto const& frame: guest.frames())
        {
            auto const* const module = guest.moduleOf(frame);
            text += " " + (module == nullptr ? "host" : functionName(*module, frame.location.function));
            if (_text == StopText::NewestFrame)
                break;
        }
        events.push_back(std::move(text));
        if (answer)
            if (auto resume = answer(guest))
                return *std::move(resume);
        if (resumes.empty())
            return debug::Resume {};
        auto resume = std::move(resumes.front());
        resumes.pop_front();
        return resume;
    }

    /// Loads @p bytes for the engine (REQUIRE: it loads).
    [[nodiscard]] Component load(std::span<std::byte const> bytes, ComponentConfig const& config) const
    {
        auto loader = EngineCoreModuleLoader { engine };
        auto validator = EngineCoreModuleValidator { engine };
        auto loaded = Component::load(engine, bytes, config, loader, validator);
        if (!loaded)
        {
            if (auto const* const invalid = std::get_if<validate::ValidationError>(&loaded.error()))
                FAIL("invalid: " << validate::specMessage(*invalid));
            FAIL("refused at load");
        }
        return *loaded;
    }

    /// Sets a breakpoint before the first instruction of the function @p name of whichever core module of
    /// @p component has one of that name (REQUIRE: one has, and it is set).
    void breakAt(Component const& component, std::string_view name)
    {
        for (auto const& module: component.coreModules())
        {
            auto const map = debug::CodeMap::of(module);
            REQUIRE(map.has_value());
            for (auto const function: std::views::iota(uint32_t { 0 }))
            {
                auto const where = map->locationOf(function, 0);
                if (!where && where.error().code == debug::BreakpointErrorCode::NoSuchFunction)
                    break;
                if (!where || functionName(module, function) != name)
                    continue;
                REQUIRE(debugger.setBreakpoint(module, *where).has_value());
                return;
            }
        }
        FAIL("no function " << name);
    }

    /// The index of the function @p name of @p module (REQUIRE: it has one).
    [[nodiscard]] static uint32_t functionNamed(isoline::api::Module const& module, std::string_view name)
    {
        auto const map = debug::CodeMap::of(module);
        REQUIRE(map.has_value());
        for (auto const function: std::views::iota(uint32_t { 0 }))
        {
            auto const count = map->instructionCount(function);
            if (!count && count.error().code == debug::BreakpointErrorCode::NoSuchFunction)
                break;
            if (functionName(module, function) == name)
                return function;
        }
        FAIL("no function " << name);
        return 0;
    }

    isoline::api::Engine engine;                    ///< The components' engine.
    isoline::api::HeapMemoryAllocator allocator {}; ///< For their stores.
    debug::Debugger debugger;                       ///< The debugger: a ComponentConfig's.
    std::vector<std::string> events;                ///< What the handler was told.
    std::deque<debug::Resume> resumes;              ///< How the next stops go on; Continue once it is empty.
    Answer answer;                                  ///< Asked first, where set.

  private:
    /// The name of @p reason.
    [[nodiscard]] static std::string_view reasonName(debug::StopReason reason)
    {
        switch (reason)
        {
            case debug::StopReason::Breakpoint: return "Breakpoint";
            case debug::StopReason::Step: return "Step";
            case debug::StopReason::Pause: return "Pause";
            case debug::StopReason::Entry: return "Entry";
            case debug::StopReason::Trap: return "Trap";
            case debug::StopReason::Throw: return "Throw";
        }
        return "?";
    }

    StopText _text;
};

} // namespace isoline::component::api::testing
