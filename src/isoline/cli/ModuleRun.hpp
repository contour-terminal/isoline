// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/cli/GuestDrive.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/debug/Debugger.hpp>

// `isoline run` for a core module and for an object `aot` made. In two steps, so that a debugger can come
// between them: prepare, drive.
namespace isoline::cli
{

/// The function a run calls, and its arguments.
struct ModuleInvocation
{
    std::string_view name;             ///< The export's name, in the module.
    api::FuncType const* type;         ///< Its type, in the module.
    std::vector<api::Value> arguments; ///< Its arguments, one per parameter.
};

/// A loaded core module whose call was checked: no store exists yet, and no guest code ran.
class PreparedModule
{
  public:
    /// @param context Where the results go; what it borrows outlives this.
    /// @param input The module's path, for diagnostics.
    /// @param engine The engine that loaded @p module.
    /// @param module The module.
    /// @param invocation The call, of @p module.
    /// @param debugger Debugs its store; null: nobody does.
    PreparedModule(VerbContext const& context,
                   std::string input,
                   api::Engine engine,
                   api::Module const& module,
                   ModuleInvocation invocation,
                   debug::Debugger* debugger = nullptr);

    /// Instantiates the module in a store fitted to this thread and calls the export, printing its results;
    /// a reactor's `_initialize` first (Reactor.hpp).
    /// The call is one turn: @p turns is asked before the instantiation and before each call.
    /// @param turns The hook, told of the store too; null: nobody is asked.
    /// @return The guest's end; or the failure: EngineRefused, Trapped, Unwritable.
    [[nodiscard]] GuestOutcome drive(ITurnHook* turns) const;

    /// @return The module.
    [[nodiscard]] api::Module const& module() const noexcept { return _module; }

  private:
    VerbContext _context;         ///< Where the results go.
    std::string _input;           ///< The module's path.
    api::Engine _engine;          ///< The module's engine.
    api::Module _module;          ///< The module.
    ModuleInvocation _invocation; ///< The call.
    debug::Debugger* _debugger;   ///< Debugs the store; null: nobody does.
};

/// Loads a core module, through the per-user cache where the compiled engine runs it, and checks the call
/// `--invoke` names (`_start` by default) with the trailing arguments. A module that imports anything is
/// refused before it is compiled.
/// @param context The environment, the features and the limits.
/// @param arguments The module's path, the engine, the export and its arguments.
/// @param cacheOptions How the cache is opened; none: without it.
/// @param bytes The module's binary.
/// @param debugged How it is debugged; null: it is not. Read until the task ends.
/// @return It, prepared; or the failure.
[[nodiscard]] core::async::Task<std::expected<PreparedModule, Failure>> prepareModule(
    VerbContext context,
    VerbArguments arguments,
    std::optional<ToolCacheOptions> cacheOptions,
    std::vector<std::byte> bytes,
    DebugSetup const* debugged = nullptr);

/// Loads an object `aot` made: verified under the per-user key, checked to run here before any engine exists,
/// and loaded on the engine its identity names; then as prepareModule().
/// @param context The streams, the environment, the features and the limits.
/// @param arguments The object's path, the export and its arguments, and the options that must agree with the
///        object's engine.
/// @param bytes The object, as read.
/// @return It, prepared; or the failure.
[[nodiscard]] core::async::Task<std::expected<PreparedModule, Failure>> prepareObject(
    VerbContext context, VerbArguments arguments, std::vector<std::byte> bytes);

} // namespace isoline::cli
