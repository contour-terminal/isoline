// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/api/StackId.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>

namespace isoline::debug
{
class Debugger;
} // namespace isoline::debug

/// @file
/// What passes between the server and the program it debugs, and what an embedder implements for it: a
/// launcher that loads programs, and the debuggee it makes of one.

namespace isoline::dap
{

/// What a piece of output is. The enumerators are the rows of OutputCategoryTable, in the same order.
enum class OutputCategory : uint8_t
{
    Stdout,  ///< The guest's standard output.
    Stderr,  ///< The guest's standard error.
    Console, ///< A note of the server or the launcher to the person.
};

/// The last OutputCategory enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastOutputCategory = OutputCategory::Console;

/// One row of OutputCategoryTable: a category and its name in the protocol.
struct OutputCategoryRow
{
    OutputCategory category; ///< The category this row describes; equal to the row's index.
    std::string_view name;   ///< The `category` of an `output` event.
};

/// Every category, one row per OutputCategory enumerator, in enumerator order.
inline constexpr auto OutputCategoryTable = std::to_array<OutputCategoryRow>({
    { .category = OutputCategory::Stdout, .name = "stdout" },
    { .category = OutputCategory::Stderr, .name = "stderr" },
    { .category = OutputCategory::Console, .name = "console" },
});

static_assert(meta::rowsAtEnumeratorIndex<LastOutputCategory>(OutputCategoryTable,
                                                              &OutputCategoryRow::category),
              "OutputCategoryTable must hold one row per OutputCategory, at the index of its enumerator");

/// Whether a sink takes more output now.
enum class Room : uint8_t
{
    Full, ///< Not until it says that there is room again.
    More, ///< It does.
};

/// Where output of the guest goes. It never waits.
class IOutputSink
{
  public:
    virtual ~IOutputSink() = default;

    /// Takes all of @p bytes.
    /// @param category What they are.
    /// @param bytes The output, in pieces of any size: a character may be split over two.
    /// @return Full: write no more until the function given to onRoom() was called.
    [[nodiscard]] virtual Room write(OutputCategory category, std::span<std::byte const> bytes) = 0;

    /// Sets what is called when there is room again after a write that gave Full, once for all such writes
    /// since the last call. It is called on the session's thread, and must not wait. Cyclic wiring: the sink
    /// is made before what writes to it.
    /// @param roomAgain The function.
    virtual void onRoom(std::function<void()> roomAgain) = 0;
};

/// Whether the guest goes on after a turn.
enum class Turn : uint8_t
{
    End, ///< It does not: it is to stop, and its store to be released.
    GoOn,
};

/// What a debuggee calls whenever no guest code runs: before its first instruction and between two turns of a
/// component's store; never from within a call into the guest.
class IGuestGate
{
  public:
    virtual ~IGuestGate() = default;

    /// Lets the session use the debugger meanwhile, if it asked to.
    /// @return Whether to go on.
    [[nodiscard]] virtual Turn betweenTurns() = 0;
};

/// How a program ended that ran.
struct GuestEnd
{
    int32_t exitCode = 0; ///< Its exit code, as `isoline run` gives it.
    /// What went wrong, a trap say; empty where nothing did. That the session ended the program is no
    /// failure: IDebuggee::run().
    std::string error {};
};

/// What a thread of the guest does.
enum class ThreadState : uint8_t
{
    Runs,      ///< It is the one that runs guest code, or that stopped.
    Ready,     ///< It goes on when it is its turn.
    Waits,     ///< It waits, for the host or for what another thread may bring.
    Suspended, ///< It waits for another thread of the guest to resume it.
};

/// One thread of the guest.
struct ThreadEntry
{
    /// Never used again for another thread, but for 1, which is where the program runs: of a component that
    /// is the host's stack while it is instantiated, and later the first thread its store makes
    /// (threadsOf()).
    int64_t id = 0;
    std::string name {};                   ///< For people.
    ThreadState state = ThreadState::Runs; ///< What it does.
    /// What it waits for, as said after "waits for"; empty for the host, and where it does not wait.
    std::string waitsFor {};
    /// Its stack, for the session to find among the debugger's: of a component's thread that has one. Good
    /// for one park.
    std::optional<api::StackId> stack {};
};

/// What a core module of the program is.
enum class ModuleRole : uint8_t
{
    Program, ///< Code a person wrote, or may look at.
    Glue,    ///< A component's shim or fixup, which have no source by their making.
};

/// One core module of the program.
struct ModuleEntry
{
    std::string name {};                   ///< For people: the file's name, or `module 2` of a component.
    api::Module module;                    ///< It, of an engine with debug code.
    ModuleRole role = ModuleRole::Program; ///< What it is.
    dwarf::Sections externalSections {};   ///< Debug sections of another file the launch named; else empty.
};

/// A loaded program.
class IDebuggee
{
  public:
    virtual ~IDebuggee() = default;

    /// Its core modules, all of them loaded, valid as long as it lives.
    [[nodiscard]] virtual std::span<ModuleEntry const> modules() const noexcept = 0;

    /// Instantiates and runs it to its end, on the calling thread. It asks @p gate before the first
    /// instruction of the guest, a start function's included, and between two turns of a component's store.
    /// Its store is gone when it returns.
    /// @return The exit code, and how it failed if it did. A program that the session ended, by end(),
    ///         IGuestGate or debug::ResumeKind::Terminate, has the code 1 and no error, wherever it was; one
    ///         that had trapped before is told to have trapped. What fails behind the program's end is told
    ///         in either case, as a log of its calls that cannot be written.
    [[nodiscard]] virtual GuestEnd run(IGuestGate& gate) = 0;

    /// Has run() ask the gate soon, from any thread: it ends a wait for the host. Nothing where nothing
    /// waits.
    virtual void wake() noexcept = 0;

    /// Has run() return soon, from any thread: the store's interrupter, and wake(). The gate says End from
    /// now on, and the interrupter's trap is a stop like any other, which the session answers.
    virtual void end() noexcept = 0;

    /// Its threads, at least one, of which the one that stopped Runs. Called on the session's thread while
    /// the guest's is parked, at a stop or between turns. A core module has one.
    [[nodiscard]] virtual std::vector<ThreadEntry> threads() const = 0;

    /// What a component's trap says, at a stop for one; empty where the core code trapped by itself. Called
    /// as threads() is.
    [[nodiscard]] virtual std::string trapText() const = 0;
};

/// The text of a file with rules for showing values.
struct RuleFile
{
    std::string path {}; ///< Its path, for messages.
    std::string text {}; ///< It.
};

/// What a launcher made of a launch request.
struct Loaded
{
    std::unique_ptr<IDebuggee> debuggee {}; ///< The program, loaded and not yet instantiated; never null.
    std::vector<RuleFile> ruleFiles {};     ///< The user's rule files.
    std::vector<symbols::PathPrefix> sourceMap {}; ///< The launch's prefix pairs.
    std::vector<std::string> usedKeys {}; ///< The launch's keys it read; the session warns of the rest.
};

/// Why a program was not loaded.
struct LaunchError
{
    std::string message {}; ///< What to tell the person.
};

/// Loads programs.
class ILauncher
{
  public:
    virtual ~ILauncher() = default;

    /// Loads the program a launch request names, on the thread that will run it.
    /// @param arguments The launch request's.
    /// @param debugger For the options of the store the program will run in; it outlives the program.
    /// @param output Where the program's output goes; it outlives the program.
    /// @return The program; or why there is none.
    [[nodiscard]] virtual std::expected<Loaded, LaunchError> load(json::Value const& arguments,
                                                                  debug::Debugger& debugger,
                                                                  IOutputSink& output) = 0;
};

} // namespace isoline::dap
