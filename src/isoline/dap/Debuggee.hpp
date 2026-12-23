// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include <isoline/meta/EnumRows.hpp>

/// @file
/// What passes between the server and the program it debugs: its output, its turns, its threads and its end.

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
    std::string error {}; ///< What went wrong, a trap say; empty where nothing did.
};

/// What a thread of the guest does.
enum class ThreadState : uint8_t
{
    Runs,  ///< It is the one that runs guest code, or that stopped.
    Ready, ///< It goes on when it is its turn.
    Waits, ///< It waits for the host.
};

/// One thread of the guest.
struct ThreadEntry
{
    int64_t id = 0;                        ///< Never used again for another thread.
    std::string name {};                   ///< For people.
    ThreadState state = ThreadState::Runs; ///< What it does.
    std::string waitsFor {}; ///< What it waits for; empty where that is not known, or it does not wait.
};

} // namespace isoline::dap
