// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::testing
{

/// A debug guest (tests/debug-guests/) that runs under a debugger, with its symbols.
class LiveGuest final: public debug::IDebugHandler
{
  public:
    /// What a test does at a stop.
    using Look = std::function<debug::Resume(debug::PausedGuest&)>;

    /// Loads the guest (REQUIRE: it loads and has symbols). It is instantiated by the first call of it, so
    /// that breakpoints set before stop in what _initialize runs too.
    /// @param guest Its name.
    /// @param dispatch The interpreter's dispatch.
    /// @param options What the debugger stops at beside breakpoints.
    explicit LiveGuest(std::string_view guest,
                       api::Dispatch dispatch = api::bestDispatch(),
                       debug::DebuggerOptions const& options = {});

    LiveGuest(LiveGuest const&) = delete;
    LiveGuest& operator=(LiveGuest const&) = delete;
    LiveGuest(LiveGuest&&) = delete;
    LiveGuest& operator=(LiveGuest&&) = delete;
    ~LiveGuest() override;

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override;

    /// Sets a breakpoint at every one of the places (REQUIRE: it can be set).
    void breakAt(BreakpointPlaces const& places);

    /// Sets breakpoints for a line of a source of the guests (REQUIRE: it has places).
    /// @param source The name of the file.
    /// @param text What the line has in it.
    void breakAtLineWith(std::string_view source, std::string_view text);

    /// The lines that breakAt() set breakpoints for at a place.
    [[nodiscard]] std::vector<SourcePosition> linesAt(debug::CodeLocation const& where) const;

    /// Calls an export of the guest, of numbers of 32 bits.
    /// @param name The export (REQUIRE: there is one).
    /// @param arguments Its arguments.
    /// @return Its result, 0 where it has none, or how it ended.
    [[nodiscard]] std::expected<int32_t, api::CallError> call(std::string_view name,
                                                              std::vector<int32_t> const& arguments = {});

    /// Calls run().
    /// @return Its result (REQUIRE: it returns).
    [[nodiscard]] int32_t run();

    /// Loads another module into the guest's engine (REQUIRE: it loads).
    [[nodiscard]] api::Module load(std::span<std::byte const> bytes) const;

    [[nodiscard]] api::Module const& module() const noexcept { return _module; }
    [[nodiscard]] DwarfSymbols& symbols() noexcept { return *_symbols; }
    [[nodiscard]] debug::Debugger& debugger() noexcept { return _debugger; }
    [[nodiscard]] api::Store& store() noexcept { return *_store; }

    /// The guest's instance, made by the first call of this, which calls _initialize.
    [[nodiscard]] api::Instance const& instance();

    /// The guest at a stop, whose only module with a source is this one.
    /// @param paused The paused guest, which must outlive the result.
    [[nodiscard]] PausedProgram program(debug::PausedGuest& paused);

    Look onStopped; ///< Asked at each stop; the guest goes on where it is empty.

  private:
    api::Engine _engine;
    api::Module _module;
    std::unique_ptr<DwarfSymbols> _symbols;
    debug::Debugger _debugger;
    api::HeapMemoryAllocator _allocator;
    std::unique_ptr<api::Store> _store;
    std::vector<BreakpointPlace> _breakpoints; ///< What breakAt() set.
    std::unique_ptr<api::Instance> _instance;  ///< Null before the first call.
};

} // namespace isoline::symbols::testing
