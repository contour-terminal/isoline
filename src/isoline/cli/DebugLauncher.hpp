// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>

#include <isoline/cli/DebugLog.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/dap/Debuggee.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/json/Value.hpp>

namespace isoline::cli
{

/// Loads what `isoline debug` runs: a core module or a wasi:cli/command component, prepared and driven by the
/// code `isoline run` uses, on the interpreter with debug code. LaunchArguments.hpp has the keys of a launch.
///
/// A program's exit code and its failure's text are those `isoline run` ends with. Its standard output and
/// error are `output` events, or files the launch names; its standard input is at its end, or such a file.
class DebugLauncher final: public dap::ILauncher
{
  public:
    /// @param context The verb's: its files, its environment, whose loop load() and the program drive, and
    /// its
    ///        limits. Its streams are not used. What it names outlives the launcher and its programs.
    /// @param log The verb's log, which no program may be read from; null: there is none. Outlives this.
    explicit DebugLauncher(VerbContext const& context, DebugLog* log) noexcept:
        _context { context }, _log { log }
    {
    }

    /// As dap::ILauncher has it. Called on the loop's thread, within the verb's turn of the loop or outside
    /// of one.
    [[nodiscard]] std::expected<dap::Loaded, dap::LaunchError> load(json::Value const& arguments,
                                                                    debug::Debugger& debugger,
                                                                    dap::IOutputSink& output) override;

  private:
    VerbContext _context;
    DebugLog* _log;
};

} // namespace isoline::cli
