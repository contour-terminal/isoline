// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::debug::testing
{

/// A module of debug code whose instructions a test names by function and index.
struct NamedModule
{
    std::string name;       ///< What a stop's text calls it.
    api::Module module;     ///< The module.
    binary::Module decoded; ///< The same, with its instructions' offsets.

    /// The location of instruction @p instruction of the function @p codeIndex.
    [[nodiscard]] CodeLocation at(uint32_t codeIndex, uint32_t instruction) const
    {
        return CodeLocation { .function = importedFunctions() + codeIndex,
                              .offset = decoded.code.at(codeIndex).instructionOffsets.at(instruction) };
    }

    /// The offsets from instruction @p first of the function @p codeIndex up to, not including, @p end, which
    /// may be the number of its instructions.
    [[nodiscard]] OffsetRange range(uint32_t codeIndex, uint32_t first, uint32_t end) const
    {
        auto const begin = at(codeIndex, first);
        return end == decoded.code.at(codeIndex).instructionOffsets.size()
                   ? OffsetRange { .begin = begin.offset, .end = wholeFunction(begin).end }
                   : OffsetRange { .begin = begin.offset, .end = at(codeIndex, end).offset };
    }

    /// The offsets of the whole function a location is in.
    [[nodiscard]] OffsetRange wholeFunction(CodeLocation const& where) const
    {
        auto const& offsets = decoded.code.at(where.function - importedFunctions()).instructionOffsets;
        return OffsetRange { .begin = offsets.front(), .end = offsets.back() + 1 };
    }

    /// How many functions it imports.
    [[nodiscard]] uint32_t importedFunctions() const
    {
        return static_cast<uint32_t>(decoded.importedCount(binary::ExternKind::Func));
    }

    /// A location as text: the module's name, the function by code index, and the instruction by index.
    [[nodiscard]] std::string textOf(CodeLocation const& where) const
    {
        auto const codeIndex = where.function - importedFunctions();
        auto const& offsets = decoded.code.at(codeIndex).instructionOffsets;
        auto const instruction = std::ranges::find(offsets, where.offset);
        REQUIRE(instruction != offsets.end());
        return std::format("{}{}:{}", name, codeIndex, instruction - offsets.begin());
    }
};

/// The name of @p reason.
[[nodiscard]] inline std::string_view nameOf(StopReason reason)
{
    switch (reason)
    {
        case StopReason::Breakpoint: return "Breakpoint";
        case StopReason::Step: return "Step";
        case StopReason::Pause: return "Pause";
        case StopReason::Entry: return "Entry";
        case StopReason::Trap: return "Trap";
        case StopReason::Throw: return "Throw";
    }
    return "?";
}

/// A debugger whose handler records each stop as text and answers as the test says, its store, and the
/// store's modules. Under one dispatch.
///
/// A stop's text is its reason and its frames, the newest first: "Step a0:2 host a1:1" is a step that ended
/// before instruction 2 of function 0 of the module "a", which a host function called that instruction 1 of
/// function 1 called.
class DebuggedGuest final: public IDebugHandler
{
  public:
    /// Told of a stop before it is recorded: answers it itself, unrecorded, or leaves it to the test's list.
    using Interception = std::function<std::optional<Resume>(PausedGuest&)>;

    /// What the host function of defineHost() does where a function it calls traps or throws.
    enum class Failures : uint8_t
    {
        PassedOn,  ///< It ends as that call did.
        Swallowed, ///< It goes on with the next.
    };

    /// @param dispatch The interpreter's dispatch.
    /// @param options The debugger's.
    /// @param limits Its store's; the engine's where there are none.
    explicit DebuggedGuest(interpreter::Dispatch dispatch,
                           DebuggerOptions const& options = {},
                           std::optional<api::StoreLimits> const& limits = std::nullopt):
        _engine { api::EngineConfig { .features = FeatureSet::all(),
                                      .engine = api::ExecutionEngine::Interpreter,
                                      .dispatch = dispatch,
                                      .debugCode = api::DebugCode::Emitted } },
        _debugger { *this, options },
        _limits { limits }
    {
        openStore();
    }

    DebuggedGuest(DebuggedGuest const&) = delete;
    DebuggedGuest(DebuggedGuest&&) = delete;
    DebuggedGuest& operator=(DebuggedGuest const&) = delete;
    DebuggedGuest& operator=(DebuggedGuest&&) = delete;
    ~DebuggedGuest() override = default;

    [[nodiscard]] Resume onStop(PausedGuest& guest) override
    {
        if (intercept)
            if (auto resume = intercept(guest))
                return *std::move(resume);
        auto text = std::string { nameOf(guest.reason()) };
        for (auto const& frame: guest.frames())
            text += " " + textOf(guest, frame);
        stops.push_back(std::move(text));
        if (resumes.empty())
            return Resume {};
        auto resume = std::move(resumes.front());
        resumes.pop_front();
        return resume;
    }

    /// Replaces the store by a new one; the debugger stays.
    void openStore()
    {
        _store.reset();
        // Fitted: the default nestings need more stack than a thread of 1 MiB has, as a Windows program's
        // first one.
        auto store = api::Store::create(_engine,
                                        _allocator,
                                        api::StoreOptions { .limits = _limits,
                                                            .stackFit = api::StackFit::FitToThisThread,
                                                            .debugger = &_debugger });
        REQUIRE(store.has_value());
        _store = std::move(*store);
    }

    /// Ends the store.
    void closeStore() { _store.reset(); }

    /// Loads the module @p wat (REQUIRE: it loads).
    /// @param name What a stop's text calls it.
    /// @param wat Its text.
    [[nodiscard]] NamedModule load(std::string name, std::string_view wat)
    {
        auto const bytes = text::compileText(wat, text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = _engine.load(*bytes);
        INFO((module.has_value() ? std::string {} : api::describe(module.error())));
        REQUIRE(module.has_value());
        auto decoded =
            binary::decodeModule(*bytes, FeatureSet::all(), {}, binary::InstructionOffsets::Recorded);
        REQUIRE(decoded.has_value());
        return _modules.emplace_back(
            NamedModule { .name = std::move(name), .module = *module, .decoded = *std::move(decoded) });
    }

    /// Instantiates @p module, its imports from imports (REQUIRE: it is instantiated).
    [[nodiscard]] api::Instance instantiate(NamedModule const& module)
    {
        auto instance = _store->instantiate(module.module, imports);
        REQUIRE(instance.has_value());
        return *instance;
    }

    /// Sets a breakpoint (REQUIRE: it is set).
    [[nodiscard]] BreakpointId breakAt(NamedModule const& module, uint32_t codeIndex, uint32_t instruction)
    {
        auto const breakpoint = _debugger.setBreakpoint(module.module, module.at(codeIndex, instruction));
        REQUIRE(breakpoint.has_value());
        return *breakpoint;
    }

    /// Calls the export @p name of @p instance, of one i32 parameter and one i32 result.
    /// @return Its result, or its error.
    [[nodiscard]] std::expected<uint32_t, api::CallError> call(api::Instance const& instance,
                                                               std::string_view name,
                                                               uint32_t argument)
    {
        auto const function = instance.function(name);
        REQUIRE(function.has_value());
        auto const arguments = std::array { api::Value { runtime::I32 { argument } } };
        auto results = std::array<api::Value, 1> {};
        return instance.call(*function, arguments, results).transform([&] {
            return std::get<runtime::I32>(results[0]).bits;
        });
    }

    /// Defines the import "host" "call", a host function of type (i32) -> (i32) that calls each function of
    /// @p functions, by index in the instance that called it, with its own argument, and returns what the
    /// last one did.
    /// @param functions The functions.
    /// @param failures What it does where one of them traps or throws.
    void defineHost(std::vector<uint32_t> functions, Failures failures = Failures::PassedOn)
    {
        imports.define(
            "host",
            "call",
            binary::FuncType { .params = { binary::I32 }, .results = { binary::I32 } },
            runtime::makeHostFunction(
                [functions = std::move(functions), failures](
                    runtime::HostContext& context,
                    std::span<runtime::Value const> args,
                    std::span<runtime::Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                    auto const& caller = context.store().moduleInstance(context.callerInstance().value());
                    for (auto const function: functions)
                        if (auto const called = context.invoke(caller.functions.at(function), args, results);
                            !called && failures == Failures::PassedOn)
                            return called;
                    return {};
                }));
    }

    /// The name of the module of @p frame, and where it stands; "host" for a host frame.
    [[nodiscard]] std::string textOf(PausedGuest const& guest, FrameInfo const& frame) const
    {
        auto const* const module = guest.moduleOf(frame);
        if (frame.kind == FrameKind::Host)
        {
            CHECK(module == nullptr);
            return "host";
        }
        REQUIRE(module != nullptr);
        return named(*module).textOf(frame.location);
    }

    /// The loaded module @p module is a copy of.
    [[nodiscard]] NamedModule const& named(api::Module const& module) const
    {
        auto const found = std::ranges::find_if(
            _modules, [&module](NamedModule const& known) { return known.module.code() == module.code(); });
        REQUIRE(found != _modules.end());
        return *found;
    }

    /// The debugger.
    [[nodiscard]] Debugger& debugger() noexcept { return _debugger; }

    /// The store.
    [[nodiscard]] api::Store& store() noexcept { return *_store; }

    api::Imports imports;           ///< What instantiate() links.
    std::vector<std::string> stops; ///< The stops recorded.
    std::deque<Resume> resumes;     ///< How the next stops recorded go on; Continue once it is empty.
    Interception intercept;         ///< Asked first, where set.

  private:
    api::Engine _engine;
    api::HeapMemoryAllocator _allocator;
    std::deque<NamedModule> _modules;
    Debugger _debugger;
    std::optional<api::StoreLimits> _limits;
    std::unique_ptr<api::Store> _store;
};

/// Whether @p outcome is Trap{Interrupted}, as a terminated call ends.
[[nodiscard]] inline bool isInterrupted(std::expected<uint32_t, api::CallError> const& outcome)
{
    if (outcome.has_value())
        return false;
    auto const* const trap = std::get_if<api::Trap>(&outcome.error().detail);
    return trap != nullptr && trap->code == api::TrapCode::Interrupted;
}

} // namespace isoline::debug::testing
