// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Observation.hpp"
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Trap.hpp>

// What the threads lanes (P21 D10) observe of a program whose agents share one memory, and which of it each
// lane compares: T1 everything, T2 only what no schedule can change.
namespace isoline::differential
{

/// The export a threads program's agents call, each with its agent index as its i32 argument.
inline constexpr auto ThreadsAgentExport = std::string_view { "agent" };

/// The memory a threads program shares: imported as env.mem, or, with one agent, defined and exported as mem.
inline constexpr auto ThreadsMemoryModule = std::string_view { "env" };
inline constexpr auto ThreadsMemoryName = std::string_view { "mem" };
/// Its pages: one first, at most this many.
inline constexpr auto ThreadsMaximumPages = uint32_t { 4 };

/// What an agent's export returns, one i64 each, in this order: a digest of each kind of value it saw.
enum class AgentResult : uint8_t
{
    Plain,        ///< Its plain values: loads, constants, its atomic loads of its own region.
    AtomicValues, ///< The old values of its read-modify-writes and cmpxchgs, its atomic loads of shared
                  ///< cells.
    WaitResults,  ///< Its waits' results (0 ok, 1 not-equal, 2 timed-out).
    NotifyCounts, ///< Its notifies' counts of woken waiters.
    GrowResults,  ///< Its grows' results and the sizes memory.size read.
};

/// The last AgentResult enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastAgentResult = AgentResult::GrowResults;

/// How many i64 results the agent export returns.
inline constexpr auto AgentResultCount = std::size_t { std::to_underlying(LastAgentResult) + 1 };

/// What one agent observed: how its call ended, the digests it returned, and the steps it took.
struct AgentObservation
{
    std::optional<runtime::TrapCode> trap; ///< The trap its call ended with; none when it returned.
    std::array<uint64_t, AgentResultCount> results {}; ///< By AgentResult; zero when it trapped.
    uint64_t steps = 0;                                ///< The steps its store charged.

    bool operator==(AgentObservation const&) const = default;
};

/// Why a threads run did not end as its agents' programs did.
enum class RunFailure : uint8_t
{
    None,     ///< It did.
    Deadlock, ///< Every agent left waited with no deadline: the scheduler ended the run.
    Deadline, ///< The run outlasted its deadline on the wall clock (ThreadsGuard): its stores were
              ///< interrupted.
    Harness,  ///< An agent's store, instance or call could not be made: the harness's fault.
    Budget,   ///< The run's agents spent their budget of CPU time (ThreadsGuard): its stores were
              ///< interrupted.
};

/// The last RunFailure enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRunFailure = RunFailure::Budget;

/// What a lane makes of a run that ended as a RunFailure says.
enum class RunVerdict : uint8_t
{
    /// It is a value like any other field: the program's own ending (or the harness's, which names the
    /// participant), the same on every engine.
    Compared,
    /// A guard ended it (ThreadsGuard): where the guard cut the agents off, and so every value read after,
    /// is the machine's to decide, not the program's. The lanes compare none of it and report the participant
    /// as hung.
    Hung,
};

/// One RunFailure: its name, what a lane makes of it, and what the lane does about it first.
struct RunFailureRow
{
    RunFailure failure;      ///< The failure, at its enumerator's index.
    std::string_view name;   ///< Its name in a Divergence.
    RunVerdict verdict;      ///< What a lane makes of it.
    OracleRecovery recovery; ///< What the lane does about it before it makes anything of it.
};

/// Every RunFailure, in order. Adding a guard is adding a row: the lanes follow. A run past its CPU-time
/// budget runs once more with OracleRerunDeadlineScale times it: the budget counts the agents' threads' CPU
/// time, the kernel's work for them too, and a machine short of memory or contended can charge them seconds
/// of it that are no engine's (a reclaim or compaction stall, a lock spun on while its holder waits for a
/// CPU). Such a stall seldom strikes twice; a spinning engine always does. Its wall-clock deadline is given
/// all the room libFuzzer's -timeout leaves, so a run past it is not run again.
inline constexpr auto RunFailureRows = std::to_array<RunFailureRow>({
    { .failure = RunFailure::None,
      .name = "none",
      .verdict = RunVerdict::Compared,
      .recovery = OracleRecovery::Report },
    { .failure = RunFailure::Deadlock,
      .name = "deadlock",
      .verdict = RunVerdict::Compared,
      .recovery = OracleRecovery::Report },
    { .failure = RunFailure::Deadline,
      .name = "past its wall-clock deadline",
      .verdict = RunVerdict::Hung,
      .recovery = OracleRecovery::Report },
    { .failure = RunFailure::Harness,
      .name = "harness",
      .verdict = RunVerdict::Compared,
      .recovery = OracleRecovery::Report },
    { .failure = RunFailure::Budget,
      .name = "past its CPU-time budget",
      .verdict = RunVerdict::Hung,
      .recovery = OracleRecovery::Rerun },
});

static_assert(meta::firstMisplacedRow<LastRunFailure>(RunFailureRows, &RunFailureRow::failure)
                  == meta::NoMisplacedRow,
              "RunFailureRows must hold one row per RunFailure, at the index of its enumerator");

/// What one participant observed of one run of a threads program.
struct ThreadsObservation
{
    std::vector<AgentObservation> agents;  ///< By agent index.
    uint64_t memoryPages = 0;              ///< The shared memory's pages at the end.
    uint64_t memoryDigest = 0;             ///< A digest of its bytes at the end.
    RunFailure failure = RunFailure::None; ///< Whether the run ended as its programs did.
    /// The agents' wall clock under ThreadsExecution::RealThreads, from their release at once to the last
    /// one's end (zero under Interleaved): what the threads benchmarks time, the load, compile and
    /// instantiation left out as Wasmtime's runner leaves them. No ThreadsField names it, so no lane compares
    /// it.
    std::chrono::nanoseconds agentsWallClock {};
};

/// Each thing a threads lane may compare.
enum class ThreadsField : uint8_t
{
    Failure,      ///< ThreadsObservation::failure.
    Trap,         ///< Each agent's trap.
    Plain,        ///< Each agent's AgentResult::Plain.
    AtomicValues, ///< Each agent's AgentResult::AtomicValues.
    WaitResults,  ///< Each agent's AgentResult::WaitResults.
    NotifyCounts, ///< Each agent's AgentResult::NotifyCounts.
    GrowResults,  ///< Each agent's AgentResult::GrowResults.
    Steps,        ///< Each agent's steps.
    MemoryPages,  ///< The memory's pages.
    MemoryDigest, ///< The memory's bytes.
};

/// The last ThreadsField enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastThreadsField = ThreadsField::MemoryDigest;

/// Whether a field's value may differ between two runs of a race-free program whose agents are scheduled
/// differently.
enum class ScheduleDependence : uint8_t
{
    Independent, ///< It may not: lane T2 compares it.
    Dependent,   ///< It may: only lanes that fix the schedule (T1) or have one agent (T2s) compare it.
};

/// One ThreadsField: its name, whether the schedule may change it, and its value in an observation.
struct ThreadsFieldRow
{
    ThreadsField field;            ///< The field, at its enumerator's index.
    std::string_view name;         ///< Its name in a Divergence.
    ScheduleDependence dependence; ///< Whether the schedule may change it.
    /// Its value for one agent; null for a field of the run.
    uint64_t (*agentValue)(AgentObservation const& agent) noexcept;
    /// Its value for the run; null for a field of each agent.
    uint64_t (*runValue)(ThreadsObservation const& run) noexcept;
};

namespace detail
{
    /// An agent's result @p Result, as a field's value.
    template <AgentResult Result>
    constexpr uint64_t resultOf(AgentObservation const& agent) noexcept
    {
        return agent.results[std::to_underlying(Result)];
    }
} // namespace detail

/// Every ThreadsField, in order. Adding a field is adding a row: the masks and the comparison follow.
inline constexpr auto ThreadsFields = std::to_array<ThreadsFieldRow>({
    { .field = ThreadsField::Failure,
      .name = "failure",
      .dependence = ScheduleDependence::Independent,
      .agentValue = nullptr,
      .runValue = [](ThreadsObservation const& run) noexcept -> uint64_t {
          return std::to_underlying(run.failure);
      } },
    { .field = ThreadsField::Trap,
      .name = "trap",
      .dependence = ScheduleDependence::Independent,
      .agentValue = [](AgentObservation const& agent) noexcept -> uint64_t {
          return agent.trap ? uint64_t { 1 } + std::to_underlying(*agent.trap) : 0;
      },
      .runValue = nullptr },
    { .field = ThreadsField::Plain,
      .name = "plain",
      .dependence = ScheduleDependence::Independent,
      .agentValue = &detail::resultOf<AgentResult::Plain>,
      .runValue = nullptr },
    { .field = ThreadsField::AtomicValues,
      .name = "atomicValues",
      .dependence = ScheduleDependence::Dependent,
      .agentValue = &detail::resultOf<AgentResult::AtomicValues>,
      .runValue = nullptr },
    { .field = ThreadsField::WaitResults,
      .name = "waitResults",
      .dependence = ScheduleDependence::Dependent,
      .agentValue = &detail::resultOf<AgentResult::WaitResults>,
      .runValue = nullptr },
    { .field = ThreadsField::NotifyCounts,
      .name = "notifyCounts",
      .dependence = ScheduleDependence::Dependent,
      .agentValue = &detail::resultOf<AgentResult::NotifyCounts>,
      .runValue = nullptr },
    { .field = ThreadsField::GrowResults,
      .name = "growResults",
      .dependence = ScheduleDependence::Dependent,
      .agentValue = &detail::resultOf<AgentResult::GrowResults>,
      .runValue = nullptr },
    { .field = ThreadsField::Steps,
      .name = "steps",
      .dependence = ScheduleDependence::Dependent,
      .agentValue = [](AgentObservation const& agent) noexcept -> uint64_t { return agent.steps; },
      .runValue = nullptr },
    { .field = ThreadsField::MemoryPages,
      .name = "memoryPages",
      .dependence = ScheduleDependence::Independent,
      .agentValue = nullptr,
      .runValue = [](ThreadsObservation const& run) noexcept -> uint64_t { return run.memoryPages; } },
    { .field = ThreadsField::MemoryDigest,
      .name = "memoryDigest",
      .dependence = ScheduleDependence::Independent,
      .agentValue = nullptr,
      .runValue = [](ThreadsObservation const& run) noexcept -> uint64_t { return run.memoryDigest; } },
});

static_assert(meta::firstMisplacedRow<LastThreadsField>(ThreadsFields, &ThreadsFieldRow::field)
                  == meta::NoMisplacedRow,
              "ThreadsFields must hold one row per ThreadsField, at the index of its enumerator");

/// The fields a lane compares: a set of ThreadsFields.
class FieldMask
{
  public:
    constexpr FieldMask() noexcept = default;

    /// This set and @p field.
    [[nodiscard]] constexpr FieldMask with(ThreadsField field) const noexcept
    {
        return FieldMask { static_cast<uint32_t>(_bits | (uint32_t { 1 } << std::to_underlying(field))) };
    }

    /// Whether it holds @p field.
    [[nodiscard]] constexpr bool contains(ThreadsField field) const noexcept
    {
        return (_bits & (uint32_t { 1 } << std::to_underlying(field))) != 0;
    }

    bool operator==(FieldMask const&) const = default;

  private:
    constexpr explicit FieldMask(uint32_t bits) noexcept: _bits { bits } {}

    uint32_t _bits = 0; ///< One bit per ThreadsField, at its enumerator.
};

/// Every field: what T1 (one schedule, every engine) and T2s (one agent) compare.
[[nodiscard]] FieldMask everyThreadsField() noexcept;

/// The fields no schedule changes (ScheduleDependence::Independent): what T2 (real threads) compares.
[[nodiscard]] FieldMask scheduleIndependentFields() noexcept;

/// Compares @p actual with @p expected in the fields of @p mask: the run's, then each agent's, in
/// ThreadsFields order.
/// @param expected The first participant's observation.
/// @param actual Another participant's.
/// @param mask The fields compared.
/// @param participant The other participant's name.
/// @return The first difference, or none.
[[nodiscard]] std::optional<Divergence> compareThreads(ThreadsObservation const& expected,
                                                       ThreadsObservation const& actual,
                                                       FieldMask mask,
                                                       std::string_view participant);

/// A digest of @p bytes: FNV-1a, 64 bits.
/// @param bytes The bytes.
/// @return The digest.
[[nodiscard]] uint64_t digestOf(std::span<std::byte const> bytes) noexcept;

} // namespace isoline::differential
