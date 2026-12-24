// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "Observation.hpp"
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::differential
{

/// A digest of a memory: its size and every byte, so that two memories of equal digests are, but for a
/// collision of the 64-bit hash, equal.
/// @param bytes The memory's bytes.
/// @return The digest.
[[nodiscard]] uint64_t memoryDigest(std::span<std::byte const> bytes) noexcept;

/// A value as a Divergence shows it: its type and its bits, exactly (`f32:0x7fc00000`, `ref.func 3`).
/// @param value The value.
/// @return The text.
[[nodiscard]] std::string describe(runtime::Value const& value);

/// Values as a Divergence shows them: each value, in brackets.
/// @param values The values.
/// @return The text.
[[nodiscard]] std::string describe(std::span<runtime::Value const> values);

/// How a call ended abruptly, every field of it.
/// @param abrupt The trap, exception or host failure.
/// @return The text.
[[nodiscard]] std::string describe(runtime::Abrupt const& abrupt);

/// How a call ended: its results, or how it ended abruptly.
/// @param outcome The outcome.
/// @return The text.
[[nodiscard]] std::string describe(CallOutcome const& outcome);

/// Why an instantiation failed, every field of it.
/// @param error The error.
/// @return The text.
[[nodiscard]] std::string describe(runtime::InstantiationError const& error);

/// A refused growth record: the reason of each kind's first refused grow, or none.
/// @param record The record.
/// @return The text.
[[nodiscard]] std::string describe(runtime::GrowthRecord const& record);

/// The polls of each site, by PollSite, as text: `function entry 3, loop back-edge 0, …`.
/// @param polls The counts.
/// @return The text.
[[nodiscard]] std::string describePolls(std::span<uint64_t const> polls);

/// The thrown exception of a call as text, or "none".
/// @param thrown The exception.
/// @return The text.
[[nodiscard]] std::string describe(std::optional<ThrownException> const& thrown);

/// Observed references as text: each one's kind, view, payload, type and graph digests, and walk.
/// @param references The references.
/// @return The text.
[[nodiscard]] std::string describe(std::span<ObservedReference const> references);

/// Each table's elements as text.
/// @param tables The tables.
/// @return The text.
[[nodiscard]] std::string describe(std::span<std::vector<runtime::Ref> const> tables);

/// The live exceptions as text: each one's address, tag and payload.
/// @param exceptions The exceptions.
/// @return The text.
[[nodiscard]] std::string describe(std::span<LiveException const> exceptions);

/// Segment states as text: `data [live, dropped], elements [dropped]`.
/// @param segments The states.
/// @return The text.
[[nodiscard]] std::string describe(SegmentStates const& segments);

/// Numbers or names as text, comma-separated in brackets.
/// @param items The numbers.
/// @return The text.
[[nodiscard]] std::string describe(std::span<uint64_t const> items);

/// Lines as text, comma-separated in brackets.
/// @param items The lines.
/// @return The text.
[[nodiscard]] std::string describe(std::span<std::string const> items);

/// Whether two values agree but for the bits of a NaN: equal, two NaNs of the same float type, or two vectors
/// whose every differing lane, read as f32x4 or else as f64x2, is a NaN in both and canonical in @p expected
/// (D21).
/// @param expected A value.
/// @param actual Another.
/// @return Whether they do.
[[nodiscard]] bool agreeUpToNanValues(runtime::Value const& expected, runtime::Value const& actual) noexcept;

/// Whether two runs of values agree but for the bits of their NaNs, value by value (agreeUpToNanValues()).
/// @param expected Values.
/// @param actual Others.
/// @return Whether they are as many, and each pair does.
[[nodiscard]] bool agreeUpToNanValues(std::span<runtime::Value const> expected,
                                      std::span<runtime::Value const> actual) noexcept;

/// Per memory of an instance, in its memory index order, per byte: which float store wrote it last, as a tag:
/// zero when none did (or another write came after), else the store's width times 16 plus the byte's index
/// within the stored word (FloatStoreWords).
using FloatWordTags = std::vector<std::vector<uint8_t>>;

/// Which bytes of each memory float stores wrote last, as the reference interpreter tells it
/// (reference::IMemoryWriteObserver): f32.store and f64.store tag their word's bytes, every other write
/// clears what it writes, and memory.copy carries the tags with the bytes.
class FloatStoreWords final: public reference::IMemoryWriteObserver
{
  public:
    void written(reference::MemoryRange const& range, reference::MemoryWriteKind kind) override;
    void copied(reference::MemoryRange const& destination, reference::MemoryRange const& source) override;

    /// The tags of @p memories, in their order, each as long as the memory's @p sizes entry.
    /// @param memories The instance's memories (runtime::ModuleInstance::memories).
    /// @param sizes Each one's size in bytes.
    /// @return The tags.
    [[nodiscard]] FloatWordTags tagsOf(std::span<runtime::MemAddr const> memories,
                                       std::span<std::size_t const> sizes) const;

  private:
    /// The tags of @p memory, at least @p bytes long.
    [[nodiscard]] std::vector<uint8_t>& tagsAtLeast(runtime::MemAddr memory, uint64_t bytes);

    std::map<runtime::MemAddr, std::vector<uint8_t>> _tags; ///< Per memory written, its tags so far.
};

/// Whether two instances' memories, each memory's bytes, differ solely in NaN-valued floats that float stores
/// wrote: as many memories of the same sizes, and every differing byte within the word of the float store
/// that wrote it last (@p floatWords), a NaN of that width in both. What lane 2 tolerates of a module that
/// may carry any NaN, whose operations' NaNs an engine may store as the CPU made them (P5 Decision
/// "Differential lanes"); the same bits an integer store wrote are a finding.
/// @param expected The first participant's memories.
/// @param actual Another participant's.
/// @param floatWords Which bytes float stores wrote last, as the reference interpreter ran the module.
/// @return Whether they do.
[[nodiscard]] bool differsOnlyInNanWords(std::span<std::vector<std::byte> const> expected,
                                         std::span<std::vector<std::byte> const> actual,
                                         FloatWordTags const& floatWords) noexcept;

/// Whether a field depends on when collections run: what a participant under another collector observes
/// otherwise (ParticipantCollector), and so not compared with it.
enum class CollectorDependence : uint8_t
{
    Independent, ///< Equal under every collector: results, steps (D5), the state a call leaves.
    Dependent,   ///< The collections, and the bytes the heap holds after them.
};

/// Whether a comparison reads the collector-dependent fields.
enum class CollectorComparison : uint8_t
{
    SameCollector,      ///< Both participants collect alike: every field.
    DifferentCollector, ///< They do not: the CollectorDependence::Dependent fields are left out.
};

/// @p observation's polls but those of PollSite::Collection, which count a collection's work: what the
/// field "polls" compares, and "collectionPolls" the rest, which depends on the collector.
/// @param observation The observation.
/// @return Its polls, the collection site's zero.
[[nodiscard]] constexpr auto pollsBesideCollections(Observation const& observation) noexcept
{
    auto polls = observation.polls;
    polls[std::to_underlying(runtime::PollSite::Collection)] = 0;
    return polls;
}

/// One field of an Observation, as the comparison reads it: a row of ObservationFields.
struct ObservationField
{
    std::string_view name; ///< The field's name, as a Divergence names it.
    /// Whether two observations agree on it, exactly.
    bool (*agree)(Observation const& expected, Observation const& actual);
    /// The field's value as text.
    std::string (*show)(Observation const& observation);
    /// Whether two observations agree on it but for the bits of NaN-valued floats, for a field that holds
    /// float values (results, globals); null for every other field, which NanRule::NanValuesTolerated
    /// compares exactly too.
    bool (*agreeUpToNans)(Observation const& expected, Observation const& actual) = nullptr;
    /// Whether it depends on when collections run, and so on what they keep alive: left out between
    /// collectors (CollectorComparison::DifferentCollector), and between participants rooting different
    /// references (RootRule::FewerRootsMaySucceed, P20 D6).
    CollectorDependence collector = CollectorDependence::Independent;
};

/// Every field of an Observation but its export's name (the runner's, the same in every participant), in
/// the order they are compared: what the call did (the exception it threw, whose address the outcome shows
/// but not its payload, then its outcome), what it charged (steps and polls), and then the state it left.
/// Adding a field to Observation is adding a row here, and a perturbation to DifferentialRunner_test's
/// table, which checks there is one per row.
inline constexpr auto ObservationFields = std::to_array<ObservationField>({
    { .name = "thrown",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.thrown == actual.thrown; },
      .show = [](Observation const& observation) { return describe(observation.thrown); } },
    { .name = "outcome",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.outcome == actual.outcome; },
      .show = [](Observation const& observation) { return describe(observation.outcome); },
      .agreeUpToNans =
          [](Observation const& expected, Observation const& actual) {
              auto const* expectedResults = std::get_if<std::vector<runtime::Value>>(&expected.outcome);
              auto const* actualResults = std::get_if<std::vector<runtime::Value>>(&actual.outcome);
              if (expectedResults == nullptr || actualResults == nullptr)
                  return expected.outcome == actual.outcome;
              return agreeUpToNanValues(*expectedResults, *actualResults);
          } },
    { .name = "gcLiveBytes",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.gcLiveBytes == actual.gcLiveBytes; },
      .show = [](Observation const& observation) { return std::to_string(observation.gcLiveBytes); },
      .agreeUpToNans = nullptr,
      .collector = CollectorDependence::Dependent },
    { .name = "steps",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.steps == actual.steps; },
      .show = [](Observation const& observation) { return std::to_string(observation.steps); } },
    { .name = "polls",
      .agree =
          [](Observation const& expected, Observation const& actual) {
              return pollsBesideCollections(expected) == pollsBesideCollections(actual);
          },
      .show = [](Observation const& observation) { return describePolls(observation.polls); } },
    { .name = "collectionPolls",
      .agree =
          [](Observation const& expected, Observation const& actual) {
              return expected.polls[std::to_underlying(runtime::PollSite::Collection)]
                     == actual.polls[std::to_underlying(runtime::PollSite::Collection)];
          },
      .show =
          [](Observation const& observation) {
              return std::to_string(observation.polls[std::to_underlying(runtime::PollSite::Collection)]);
          },
      .agreeUpToNans = nullptr,
      .collector = CollectorDependence::Dependent },
    { .name = "collections",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.collections == actual.collections; },
      .show = [](Observation const& observation) { return std::to_string(observation.collections); },
      .agreeUpToNans = nullptr,
      .collector = CollectorDependence::Dependent },
    { .name = "references",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.references == actual.references; },
      .show = [](Observation const& observation) { return describe(observation.references); } },
    { .name = "memoryHashes",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.memoryHashes == actual.memoryHashes; },
      .show =
          [](Observation const& observation) {
              return describe(std::span<uint64_t const> { observation.memoryHashes });
          } },
    { .name = "globals",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.globals == actual.globals; },
      .show =
          [](Observation const& observation) {
              return describe(std::span<runtime::Value const> { observation.globals });
          },
      .agreeUpToNans =
          [](Observation const& expected, Observation const& actual) {
              return agreeUpToNanValues(expected.globals, actual.globals);
          } },
    { .name = "tables",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.tables == actual.tables; },
      .show =
          [](Observation const& observation) {
              return describe(std::span<std::vector<runtime::Ref> const> { observation.tables });
          } },
    { .name = "growth",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.growth == actual.growth; },
      .show = [](Observation const& observation) { return describe(observation.growth); } },
    { .name = "exceptions",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.exceptions == actual.exceptions; },
      .show =
          [](Observation const& observation) {
              return describe(std::span<LiveException const> { observation.exceptions });
          },
      .agreeUpToNans = nullptr,
      // Garbage exceptions stay until a collection sweeps them: when depends on the collector.
      .collector = CollectorDependence::Dependent },
    { .name = "segments",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.segments == actual.segments; },
      .show = [](Observation const& observation) { return describe(observation.segments); } },
    { .name = "chargedStackValues",
      .agree =
          [](Observation const& expected, Observation const& actual) {
              return expected.chargedStackValues == actual.chargedStackValues;
          },
      .show = [](Observation const& observation) { return std::to_string(observation.chargedStackValues); } },
    { .name = "staleSlots",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.staleSlots == actual.staleSlots; },
      .show = [](Observation const& observation) { return std::to_string(observation.staleSlots); } },
    { .name = "hostTrace",
      .agree = [](Observation const& expected,
                  Observation const& actual) { return expected.hostTrace == actual.hostTrace; },
      .show =
          [](Observation const& observation) {
              return describe(std::span<std::string const> { observation.hostTrace });
          } },
    { .name = "states",
      .agree =
          [](Observation const& expected, Observation const& actual) {
              // One without a trace says nothing of them.
              return !expected.states || !actual.states || expected.states == actual.states;
          },
      .show =
          [](Observation const& observation) {
              return observation.states ? std::format("{} states of digest {:#x}",
                                                      observation.states->count,
                                                      observation.states->digest)
                                        : std::string { "not traced" };
          } },
});

/// Where two observations of a module differ: the field, and both values with the call they came from.
struct FieldDifference
{
    std::string field;    ///< The field: a row of ObservationFields, "instantiation" or "calls".
    std::size_t call = 0; ///< Where: 0 for the instantiation, i + 1 for the call ModuleObservation::calls[i].
    std::string expected; ///< The expected value, after the call's name.
    std::string actual;   ///< The actual value, after the call's name.
};

/// Whether a module's floats can carry a NaN's payload or sign into what is observed.
enum class ModuleNans : uint8_t
{
    Arbitrary, ///< Any module: an operation's NaN may reach a result, a global or a memory as it is.
    /// A module whose every float is canonicalized as it is made (fuzz::NanPolicy::Canonicalize): no NaN
    /// but the positive canonical one is ever observed.
    Canonical,
};

/// How a lane compares the observations of a module.
enum class NanRule : uint8_t
{
    Exact, ///< Every field exactly.
    /// Every field exactly, but the fields with an agreeUpToNans row, which may differ solely in the bits of
    /// NaN-valued floats: the NanPayload verdict.
    NanValuesTolerated,
};

/// One row of LaneRules: how @p lane compares a module of @p nans.
struct LaneRuleRow
{
    Lane lane;       ///< The lane.
    ModuleNans nans; ///< What the module's floats may carry.
    NanRule rule;    ///< How it is compared.
};

/// How each lane compares each kind of module (P5 Decision "Differential lanes"): lane 1 exactly; lane 2
/// exactly on a canonicalized module, where no NanPayload verdict exists, and on any other up to the NaN
/// values of the results and globals, and of memory words that are NaNs in both (differsOnlyInNanWords()): a
/// spec module that stores 0/0 stores the CPU's NaN in Production. There is no "re-run in Deterministic" row:
/// it hid Production-only selection bugs.
inline constexpr auto LaneRules = std::to_array<LaneRuleRow>({
    { .lane = Lane::Deterministic, .nans = ModuleNans::Arbitrary, .rule = NanRule::Exact },
    { .lane = Lane::Deterministic, .nans = ModuleNans::Canonical, .rule = NanRule::Exact },
    { .lane = Lane::Production, .nans = ModuleNans::Arbitrary, .rule = NanRule::NanValuesTolerated },
    { .lane = Lane::Production, .nans = ModuleNans::Canonical, .rule = NanRule::Exact },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: LaneRules)
        {
            constexpr auto NansPerLane = std::size_t { 2 };
            if ((std::size_t { std::to_underlying(row.lane) } * NansPerLane) + std::to_underlying(row.nans)
                != index++)
                return false;
        }
        return index == 4;
    }(),
    "LaneRules holds one row per lane and ModuleNans, lane-major, in enumerator order");

/// What a lane makes of a call at which the first participant ran out of GC heap and another did not.
enum class RootRule : uint8_t
{
    Exact, ///< Nothing: it is a difference like any other, and every call is compared.
    /// Lane 2's verdict (P20 D6): compiled code in Production roots only the live references
    /// (RootPolicy::Live), a subset of the abstract stack the first participant roots, so it may only succeed
    /// more. Where the first call that differs is one at which the first participant stopped on a limit its
    /// roots decide (RootDecidedTraps), the verdict is FewerRootsSucceeded and no later call is compared, the
    /// two instances' states having legitimately diverged; any other first difference is a finding, the
    /// reverse direction (the other participant out of heap where the first was not) among them.
    FewerRootsMaySucceed,
};

/// The traps whether a call meets depends on what its collections keep alive (P20 D6, D8): the GC heap's
/// limit, and the exception arena's, which one collection traces with the heap, so that a dead exnref
/// Production code drops frees its exception as a dead object's reference frees the object. Where the first
/// participant ends a call on one of these, a participant rooting fewer references may not
/// (RootRule::FewerRootsMaySucceed).
inline constexpr auto RootDecidedTraps = std::to_array({
    runtime::TrapCode::AllocationLimitExceeded,
    runtime::TrapCode::ExceptionLimitExceeded,
});

/// One row of LaneRootRules: how @p lane takes a call at which only the first participant ran out of heap.
struct LaneRootRow
{
    Lane lane;     ///< The lane.
    RootRule rule; ///< How it takes it.
};

/// How each lane takes a GC heap limit only its first participant met: lane 1 exactly, since compiled code in
/// Deterministic mode roots the abstract stack as the interpreters do (RootPolicy::AbstractStack); lane 2 by
/// D6's verdict.
inline constexpr auto LaneRootRules = std::to_array<LaneRootRow>({
    { .lane = Lane::Deterministic, .rule = RootRule::Exact },
    { .lane = Lane::Production, .rule = RootRule::FewerRootsMaySucceed },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: LaneRootRules)
            if (std::to_underlying(row.lane) != index++)
                return false;
        return index == 2;
    }(),
    "LaneRootRules holds one row per lane, in enumerator order");

/// The rule @p lane takes a heap limit only its first participant met by: its LaneRootRules row.
/// @param lane The lane.
/// @return The rule.
[[nodiscard]] constexpr RootRule rootRuleOf(Lane lane) noexcept
{
    return LaneRootRules[std::to_underlying(lane)].rule;
}

/// The rule @p lane compares a module of @p nans by: its LaneRules row.
/// @param lane The lane.
/// @param nans What the module's floats may carry.
/// @return The rule.
[[nodiscard]] NanRule ruleOf(Lane lane, ModuleNans nans) noexcept;

/// Compares two observations of a module, the instantiation, then each call in order, each by the rows of
/// ObservationFields.
/// @param expected The first participant's observation.
/// @param actual Another participant's observation of the same module, lane and observation mode.
/// @param rule How: exactly, or up to the NaN values of the fields with an agreeUpToNans row.
/// @param roots What a first difference at a call where only @p expected ran out of GC heap is; under
///              RootRule::FewerRootsMaySucceed the collector-dependent fields are left out too.
/// @param collectors Whether both collect alike: when not, the collector-dependent fields are left out.
/// @return Agree when every field is equal; NanPayload when the only differences are ones @p rule
///         tolerates; FewerRootsSucceeded when the first other one is at a call @p roots tolerates, nothing
///         after it compared; or the first difference neither tolerates.
[[nodiscard]] std::expected<Verdict, FieldDifference> compare(
    ModuleObservation const& expected,
    ModuleObservation const& actual,
    NanRule rule,
    RootRule roots,
    CollectorComparison collectors = CollectorComparison::SameCollector);

/// An observation as text, one field per line: what isoline-differential-replay prints.
/// @param observation The observation.
/// @return The text, each line ending with a newline.
[[nodiscard]] std::string describe(Observation const& observation);

/// A module observation as text: its instantiation, then each call.
/// @param observation The observation.
/// @return The text, each line ending with a newline.
[[nodiscard]] std::string describe(ModuleObservation const& observation);

} // namespace isoline::differential
