// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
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
#include <isoline/dap/detail/Variables.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/WasmSymbols.hpp>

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

/// The thread that a client is told stopped: the one that runs, and where none does the first that is listed,
/// so that the client finds it among the threads it asks for.
/// @param threads The threads at the stop; one at least.
/// @return Its id.
[[nodiscard]] int64_t stoppedThreadOf(std::span<ThreadEntry const> threads) noexcept;

/// The handlers over the real engine. Its steps are symbols::StepDriver's. They call no function of the
/// guest, ever: one that waits would suspend the stop itself (debug::IDebugHandler::onStop()).
class EngineHandlers final: public IRequestHandlers, private IStoppedFrames
{
  public:
    /// Opens the program's symbols.
    /// @param program The loaded program; must outlive it, as @p guest must.
    /// @param debugger The debugger of its store, likewise.
    /// @param guest The guest, once the program runs.
    /// @param limits What an answer may cost.
    /// @param client What the client can do.
    /// @param settings How the person wants to see the source. A rule file with a mistake is told of in
    ///                 introduction(), and the others count.
    /// @param embedderRules SessionOptions::embedderRules.
    EngineHandlers(IDebuggee& program,
                   debug::Debugger& debugger,
                   IGuestAccess& guest,
                   IRequestWatch& watch,
                   Limits const& limits,
                   ClientFeatures const& client,
                   SourceSettings const& settings,
                   std::vector<symbols::FormatterRules> const& embedderRules = {});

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
    /// The paused guest in both views.
    struct PausedViews
    {
        PausedViews(debug::PausedGuest& guest,
                    std::span<symbols::ModuleSymbols const> sources,
                    std::span<symbols::ModuleSymbols const> machines):
            program { guest, sources }, machine { guest, machines }, machineFrames { machine.frames() }
        {
        }

        /// Of a thread that waits. @param guest The paused guest; null between two turns.
        PausedViews(debug::PausedGuest* guest,
                    debug::SuspendedStack const& waiting,
                    std::span<symbols::ModuleSymbols const> sources,
                    std::span<symbols::ModuleSymbols const> machines):
            program { programOf(guest, waiting, sources) },
            machine { programOf(guest, waiting, machines) },
            machineFrames { machine.frames() }
        {
        }

        [[nodiscard]] static symbols::PausedProgram programOf(debug::PausedGuest* guest,
                                                              debug::SuspendedStack const& waiting,
                                                              std::span<symbols::ModuleSymbols const> modules)
        {
            if (guest == nullptr)
                return symbols::PausedProgram { waiting, modules };
            return symbols::PausedProgram { *guest, waiting, modules };
        }

        symbols::PausedProgram program;                   ///< By the sources there are.
        symbols::PausedProgram machine;                   ///< By symbols::WasmSymbols.
        std::vector<symbols::LogicalFrame> machineFrames; ///< Its frames: one for each physical one.
    };

    /// A thread that waits while another stopped, or between two turns, whose stack the client was shown.
    struct WaitingThread
    {
        /// @param guest The paused guest; null between two turns.
        /// @param thread The thread.
        /// @param itsStack Its stack.
        /// @param place The place of its newest frame.
        /// @param sources Of the program, as PausedViews has them.
        /// @param machines Of the machine, likewise.
        WaitingThread(debug::PausedGuest* guest,
                      ThreadEntry thread,
                      debug::SuspendedStack itsStack,
                      std::size_t place,
                      std::span<symbols::ModuleSymbols const> sources,
                      std::span<symbols::ModuleSymbols const> machines):
            entry { std::move(thread) },
            stack { std::move(itsStack) },
            firstPlace { place },
            views { guest, stack, sources, machines },
            frames { views.program.frames() }
        {
        }

        ThreadEntry entry;           ///< It.
        debug::SuspendedStack stack; ///< Its stack, which the views refer to.
        std::size_t firstPlace;      ///< The place of its newest frame, behind those given before.
        PausedViews views;           ///< It in both views.
        std::vector<symbols::LogicalFrame> frames; ///< The program's view of its frames.
    };

    /// A frame the client was shown.
    struct ShownFrame
    {
        WaitingThread* thread = nullptr;              ///< The thread it is of; null for the one that stopped.
        symbols::LogicalFrame const* frame = nullptr; ///< It.
    };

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
    [[nodiscard]] Answer scopes(Request const& request);
    [[nodiscard]] Answer variables(Request const& request) { return _variables.variables(request); }
    [[nodiscard]] Answer setVariable(Request const& request) { return _variables.setVariable(request); }
    [[nodiscard]] Answer next(Request const& request) { return step(request, debug::ResumeKind::StepOver); }
    [[nodiscard]] Answer stepIn(Request const& request) { return step(request, debug::ResumeKind::StepIn); }
    [[nodiscard]] Answer stepOut(Request const& request) { return step(request, debug::ResumeKind::StepOut); }

    [[nodiscard]] Answer evaluate(Request const& request);

    [[nodiscard]] std::vector<FrameView> views(std::size_t place) override;
    [[nodiscard]] std::optional<std::string> memoryReference(std::size_t place, uint64_t address) override;
    [[nodiscard]] std::optional<std::string> whyReadOnly(std::size_t place) override;

    /// The frame at a place; nothing where none is.
    [[nodiscard]] std::optional<ShownFrame> frameAt(std::size_t place);

    /// The stack of a thread that did not stop, from the first request for it until the guest goes on.
    /// @param thread The client's number of it.
    /// @return It; null where it has none now.
    [[nodiscard]] WaitingThread* waitingThread(int64_t thread);

    /// The place of the next frame that is given an id, behind those given before.
    [[nodiscard]] std::size_t nextPlace();

    /// The id of the label that stands for the stack of a thread that has none, the same until the guest goes
    /// on. No views belong to it, as to a host's frame.
    /// @param thread The client's number of it.
    [[nodiscard]] int64_t labelOf(int64_t thread);

    /// Answers `stackTrace` for a thread that did not stop.
    [[nodiscard]] Answer waitingTrace(Request const& request, int64_t thread);

    /// The answer to `stackTrace`.
    /// @param request What part of the stack is asked for.
    /// @param waiting The thread it is of; null for the one that stopped.
    [[nodiscard]] Answer traceOf(Request const& request, WaitingThread const* waiting) const;

    /// What a thread that does not run is shown to be in: `[waits for an event]`.
    [[nodiscard]] static std::string waitOf(ThreadEntry const& thread);

    /// The place in the stack of a frame that a client names by its id.
    [[nodiscard]] std::expected<std::size_t, RequestError> placeOfFrame(int64_t id) const;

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

    /// Answers a request that sets breakpoints.
    [[nodiscard]] Answer replaceBreakpoints(Request const& request, BreakpointKind kind);

    /// Answers a request to step.
    [[nodiscard]] Answer step(Request const& request, debug::ResumeKind kind);

    /// Opens what is known of the modules, and introduces them.
    /// @param options How to read their debug information.
    [[nodiscard]] std::vector<ModuleView> openedModules(symbols::SymbolOptions const& options);

    /// How to read debug information, and show the values in it. Notes each rule file that is wrong.
    /// The parameters are the constructor's.
    [[nodiscard]] symbols::SymbolOptions optionsOf(SourceSettings const& settings,
                                                   std::vector<symbols::FormatterRules> const& embedderRules);

    /// Opens what is known of a module.
    /// @param module It.
    /// @param options As for openedModules().
    [[nodiscard]] ModuleView opened(ModuleEntry const& module, symbols::SymbolOptions const& options);

    /// The symbols of a module, be they those of an earlier one with its code; null for none.
    [[nodiscard]] symbols::ISymbolSource* symbolsOf(std::size_t module) const
    {
        return _modules[firstWithCodeOf(_modules, module)].symbols.get();
    }

    /// The machine's view of a module that has debug code, as each one that breakpoints are set in.
    [[nodiscard]] symbols::ISymbolSource& machineOf(std::size_t module) const noexcept;

    /// Decides a stop at a breakpoint.
    [[nodiscard]] Decision decideBreakpoint();

    /// What stands before a log message that is written now: which thread writes it, as the thread list names
    /// it. Empty where the program has one thread.
    [[nodiscard]] std::string nameOfWriter();

    /// What a person is told of a breakpoint, as an event.
    [[nodiscard]] json::Object noteEvent(BreakpointNote const& note) const;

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
    /// @param physical Where it stands.
    /// @param module The module it is of; null for the host's.
    /// @param frame The frame.
    [[nodiscard]] json::Object frameOf(int64_t id,
                                       debug::FrameInfo const& physical,
                                       api::Module const* module,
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

    /// Adds a line of the console to the introduction.
    void tell(std::string_view about, std::string_view what);

    IDebuggee* _program;                             ///< The program.
    IGuestAccess* _guest;                            ///< Its guest.
    debug::Debugger* _debugger;                      ///< Its debugger.
    Limits _limits;                                  ///< What an answer may cost.
    ClientPositions _positions;                      ///< How the client counts lines.
    std::vector<json::Object> _introduction {};      ///< introduction().
    std::vector<ModuleView> _modules;                ///< One for each of the program's; it stays as it is.
    std::vector<symbols::ModuleSymbols> _sources {}; ///< Those of them that have a source.
    std::vector<std::unique_ptr<symbols::WasmSymbols>> _machines {}; ///< The machine's view of each code.
    std::vector<symbols::ModuleSymbols> _machineSources {};          ///< The same with their modules.
    ClientFiles _files;                                              ///< What the client's paths mean.
    Breakpoints _breakpoints;                                        ///< The client's.
    std::map<std::size_t, Disassembly> _listings {}; ///< By the module's place; see listingOf().
    Memories _memories;                              ///< Those the client was told of.
    symbols::StepDriver _driver;                     ///< The steps, and the frames of the stop shown.
    Stepping _stepping = Stepping::No;
    int64_t _stoppedThread = 1; ///< The thread that stopped last.
    /// The first frame id of the stop that is shown; ids are never used again in a session. Those from here
    /// on, as many as the driver shows frames, are the stop's; any other is stale.
    int64_t _firstFrame = 1;
    /// How many ids the stop took: those of the thread that stopped, and behind them those of each thread
    /// that waits, or its label, in the order the client asked for them.
    std::size_t _framesGiven = 0;
    /// What variables are read through, from the first that is read at a stop until the guest goes on.
    std::optional<PausedViews> _paused {};
    std::vector<std::unique_ptr<WaitingThread>> _waiting {}; ///< waitingThread()'s, which stay in place.
    std::map<int64_t, std::size_t> _labels {}; ///< labelOf()'s places, by the client's number of the thread.
    IRequestWatch* _watch;                     ///< What the client wants no more.
    Variables _variables; ///< The scopes and variables of the stop, which refers to this for its frames.
};

} // namespace isoline::dap::detail
