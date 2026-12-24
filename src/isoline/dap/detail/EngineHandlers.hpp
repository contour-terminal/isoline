// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/Breakpoints.hpp>
#include <isoline/dap/detail/ClientFiles.hpp>
#include <isoline/dap/detail/ClientPositions.hpp>
#include <isoline/dap/detail/Disassembly.hpp>
#include <isoline/dap/detail/Memories.hpp>
#include <isoline/dap/detail/ModuleView.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

/// Where the handlers find the guest.
class IGuestAccess
{
  public:
    virtual ~IGuestAccess() = default;

    /// The guest, while its thread is parked at a stop; else null. Asked on the session's thread.
    [[nodiscard]] virtual debug::PausedGuest* pausedGuest() = 0;
};

/// The handlers over the real engine. Its steps are symbols::StepDriver's. They call no function of the
/// guest, ever: one that waits would suspend the stop itself (debug::IDebugHandler::onStop()).
class EngineHandlers final: public IRequestHandlers
{
  public:
    /// Opens the program's symbols.
    /// @param program The loaded program; must outlive it, as @p guest must.
    /// @param debugger The debugger of its store, likewise.
    /// @param guest The guest, once the program runs.
    /// @param limits What an answer may cost.
    /// @param client What the client can do.
    /// @param sourceMap Directories the client has under another name than the debug information.
    EngineHandlers(IDebuggee& program,
                   debug::Debugger& debugger,
                   IGuestAccess& guest,
                   Limits const& limits,
                   ClientFeatures const& client,
                   std::vector<symbols::PathPrefix> const& sourceMap);

    EngineHandlers(EngineHandlers const&) = delete;
    EngineHandlers(EngineHandlers&&) = delete;
    EngineHandlers& operator=(EngineHandlers const&) = delete;
    EngineHandlers& operator=(EngineHandlers&&) = delete;
    ~EngineHandlers() override = default;

    /// What the client is told of the program before it configures it: its modules, and what is missing.
    [[nodiscard]] std::vector<json::Object> const& introduction() const noexcept { return _introduction; }

    [[nodiscard]] Answer answer(Command command, Request const& request) override;
    [[nodiscard]] std::vector<ThreadEntry> threads() override;
    [[nodiscard]] Decision decide(debug::StopReason reason) override;
    [[nodiscard]] ShownStop shownPause() override;
    void continued() override;
    void resumed() override;

  private:
    /// A request that is answered here.
    struct Row
    {
        Command command;                                  ///< Which.
        Answer (EngineHandlers::*answer)(Request const&); ///< What answers it.
    };

    /// Those requests; every other is refused as not supported.
    [[nodiscard]] static std::span<Row const> rows() noexcept;

    /// Whether the engine runs a step for the person.
    enum class Stepping : uint8_t
    {
        No,
        Yes,
    };

    [[nodiscard]] Answer stackTrace(Request const& request);
    [[nodiscard]] Answer next(Request const& request) { return step(request, debug::ResumeKind::StepOver); }
    [[nodiscard]] Answer stepIn(Request const& request) { return step(request, debug::ResumeKind::StepIn); }
    [[nodiscard]] Answer stepOut(Request const& request) { return step(request, debug::ResumeKind::StepOut); }

    [[nodiscard]] Answer setBreakpoints(Request const& request)
    {
        return replaceBreakpoints(request, BreakpointKind::Line);
    }
    [[nodiscard]] Answer setFunctionBreakpoints(Request const& request)
    {
        return replaceBreakpoints(request, BreakpointKind::Function);
    }
    [[nodiscard]] Answer setInstructionBreakpoints(Request const& request)
    {
        return replaceBreakpoints(request, BreakpointKind::Instruction);
    }
    [[nodiscard]] Answer breakpointLocations(Request const& request);
    [[nodiscard]] Answer exceptionInfo(Request const& request);
    [[nodiscard]] Answer disassemble(Request const& request);
    [[nodiscard]] Answer readMemory(Request const& request);
    [[nodiscard]] Answer writeMemory(Request const& request);
    [[nodiscard]] Answer modules(Request const& request);
    [[nodiscard]] Answer loadedSources(Request const& request);

    /// The rows of a listing, as the protocol wants them.
    [[nodiscard]] json::Array rowsOf(std::size_t module, std::vector<ListedInstruction> const& listed) const;

    /// The instructions of a module that has debug code, prepared when first asked for.
    [[nodiscard]] Disassembly const& listingOf(std::size_t module);

    /// The protocol's `Module`.
    /// @param index Its place among the program's.
    /// @param view It.
    [[nodiscard]] static json::Object moduleOf(std::size_t index, ModuleView const& view);

    /// Something of the guest was written: what the client was shown of it is old.
    /// @return What it is told.
    [[nodiscard]] std::vector<json::Object> written() const;

    /// Answers a request that sets breakpoints.
    [[nodiscard]] Answer replaceBreakpoints(Request const& request, BreakpointKind kind);

    /// Answers a request to step.
    [[nodiscard]] Answer step(Request const& request, debug::ResumeKind kind);

    /// Opens what is known of the modules, and introduces them.
    /// @param sourceMap As for the constructor.
    [[nodiscard]] std::vector<ModuleView> openedModules(std::vector<symbols::PathPrefix> const& sourceMap);

    /// Opens what is known of a module.
    /// @param module It.
    /// @param sourceMap As for the constructor.
    [[nodiscard]] ModuleView opened(ModuleEntry const& module,
                                    std::vector<symbols::PathPrefix> const& sourceMap);

    /// The symbols of a module, be they those of an earlier one with its code; null for none.
    [[nodiscard]] symbols::ISymbolSource* symbolsOf(std::size_t module) const
    {
        return _modules[firstWithCodeOf(_modules, module)].symbols.get();
    }

    /// Decides a stop at a breakpoint.
    [[nodiscard]] Decision decideBreakpoint();

    /// Has the step driver look at the stop.
    /// @param reason Why the guest stopped.
    /// @param lines The lines of the breakpoints that hold there.
    /// @return How to go on, for a step that is not over; else nothing, and the driver has the frames to
    /// show.
    [[nodiscard]] std::optional<symbols::StepPlan> look(debug::StopReason reason,
                                                        std::span<symbols::SourcePosition const> lines = {});

    /// A stop to show, for which look() gave nothing.
    [[nodiscard]] ShownStop shownStop(StopKind kind);

    /// One frame of a stack trace.
    /// @param id The frame's id.
    /// @param guest The paused guest.
    /// @param frame The frame.
    [[nodiscard]] json::Object frameOf(int64_t id,
                                       debug::PausedGuest& guest,
                                       symbols::LogicalFrame const& frame) const;

    /// The protocol's `Source` of a file of the symbol sources.
    [[nodiscard]] json::Object sourceOf(std::string const& file) const
    {
        return ClientPositions::sourceOf(_files.shown(file));
    }

    /// The place of @p module among the program's.
    /// @return It; nothing where it is none of them.
    [[nodiscard]] std::optional<std::size_t> placeOf(api::Module const& module) const;

    /// What a function is called: by its name, or `func[7]`.
    [[nodiscard]] std::string nameOf(std::size_t module, uint32_t function) const;

    IDebuggee* _program;                             ///< The program.
    IGuestAccess* _guest;                            ///< Its guest.
    Limits _limits;                                  ///< What an answer may cost.
    ClientFeatures _client;                          ///< What the client can do.
    ClientPositions _positions;                      ///< How the client counts lines.
    std::vector<json::Object> _introduction {};      ///< introduction().
    std::vector<ModuleView> _modules;                ///< One for each of the program's; it stays as it is.
    std::vector<symbols::ModuleSymbols> _sources {}; ///< Those of them that have a source.
    ClientFiles _files;                              ///< What the client's paths mean.
    Breakpoints _breakpoints;                        ///< The client's.
    std::map<std::size_t, Disassembly> _listings {}; ///< By the module's place; see listingOf().
    Memories _memories;                              ///< Those the client was told of.
    symbols::StepDriver _driver;                     ///< The steps, and the frames of the stop shown.
    Stepping _stepping = Stepping::No;
    int64_t _stoppedThread = 1; ///< The thread that stopped last.
    /// The first frame id of the stop that is shown; ids are never used again in a session. Those from here
    /// on, as many as the driver shows frames, are the stop's; any other is stale.
    int64_t _firstFrame = 1;
    std::size_t _framesGiven = 0; ///< How many ids the stop took.
};

/// @p name as a person is shown it: without control characters, and cut to @p most bytes. A module may name a
/// function anything.
[[nodiscard]] std::string shownName(std::string_view name, std::size_t most);

} // namespace isoline::dap::detail
