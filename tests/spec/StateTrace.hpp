// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

// The comparison of two engines' states before every instruction: the main defence against a debugger that
// shows a wrong value (issue #17). It knows no engine: it reads both through runtime::IDebuggedInvocation.

namespace isoline::spectest
{

/// Told of every instruction a guest comes to, before it executes.
class IStopObserver
{
  public:
    virtual ~IStopObserver() = default;

    /// @p invocation is about to execute the instruction its newest frame stands at.
    /// @param store The guest's store, in which no collection is paused; it may be read, not changed.
    /// @param invocation The invocation.
    /// @param depth The guest's frames, over every invocation in progress.
    virtual void stopped(runtime::Store& store,
                         runtime::IDebuggedInvocation const& invocation,
                         uint32_t depth) = 0;

    /// @p invocation ended, and is gone after the call; it may be one that never stopped.
    /// @param invocation The invocation, not to be read any more.
    virtual void ended(runtime::IDebuggedInvocation const& invocation) noexcept = 0;

    /// An invocation trapped. The reference interpreter does not say so.
    virtual void trapped() noexcept {}
};

/// What whoever is told of a stop does before it reads the guest.
enum class AtStop : uint8_t
{
    Read,    ///< Nothing.
    Collect, ///< It collects the guest's garbage, which moves its objects, where the store holds any.
};

/// Collects @p store's garbage where it holds an object or an exception, as AtStop::Collect says: elsewhere a
/// collection would only visit the frames, in time that grows with their number.
/// @param store The store, in which no collection is paused.
void collectAtStop(runtime::Store& store);

/// What of a state a trace reads.
enum class StateParts : uint8_t
{
    Positions, ///< The depth, and where every frame stands.
    Values,    ///< Every local and operand of the frames besides.
};

/// How much of a deep stack a trace reads.
enum class StackReading : uint8_t
{
    Swept, ///< What StackSweep says.
    Whole, ///< Every frame at every stop.
};

/// How two traces are compared.
struct TraceOptions
{
    StateParts parts = StateParts::Values; ///< What of each state is compared.
    uint32_t sample = 1; ///< Every how many stops one is compared, the first included; not 0.
    uint64_t whole = 0;  ///< How many of the first stops are all compared, before the sample begins.
    /// How many values are read before the sample begins, even where fewer stops than whole came.
    uint64_t wholeValues = std::numeric_limits<uint64_t>::max();
    uint32_t offset = 0; ///< Which stop of every so many is read once the sample begins; below sample.
    StackReading stack = StackReading::Swept; ///< How much of a deep stack is.

    /// Equal when every field is.
    [[nodiscard]] bool operator==(TraceOptions const&) const = default;
};

/// Which stops a run that must not take for hours reads: every one of the first million, and from there on
/// every 64th. A script whose frames hold thousands of locals reaches the 64th sooner, once so many values
/// were read. The nightly run reads every stop.
inline constexpr auto LeadingStops =
    TraceOptions { .sample = 64, .whole = 1'000'000, .wholeValues = 100'000'000 };

/// Which stops the runs of every other build read: the first 4096, which is all of most scripts, and every
/// 64th.
inline constexpr auto SparseStops = TraceOptions { .sample = 64, .whole = 4096 };

/// @p options for the script @p name: which stop of every so many it reads depends on the name, so that not
/// every script leaves the same ones out, and is the same in every run of it.
[[nodiscard]] constexpr TraceOptions optionsFor(TraceOptions options, std::string_view name) noexcept
{
    // FNV-1a.
    auto hash = uint64_t { 0xCBF2'9CE4'8422'2325 };
    for (auto const character: name)
        hash = (hash ^ static_cast<unsigned char>(character)) * 0x0000'0100'0000'01B3;
    options.offset = static_cast<uint32_t>((hash >> 32U) % options.sample);
    return options;
}

/// What ended the reading of every stop, after which a sample is read.
enum class ReadingBound : uint8_t
{
    None,   ///< Nothing: every stop was read.
    Stops,  ///< TraceOptions::whole.
    Values, ///< TraceOptions::wholeValues.
};

/// How a run's count line says that @p bound ended the reading of every stop.
/// @param options What the run read.
/// @param bound What ended it.
/// @return The text, which begins with a semicolon; empty where every stop was read.
[[nodiscard]] std::string describe(TraceOptions const& options, ReadingBound bound);

/// Says of each stop whether it is read, by TraceOptions. It depends on the stops and the values read before
/// alone, so two engines read the same stops at least up to the first at which their states differ.
class StopSampler
{
  public:
    /// @param options Which stops are read.
    explicit constexpr StopSampler(TraceOptions const& options) noexcept: _options { options } {}

    /// Whether the next stop is read.
    /// @param values How many values were read at the stops before.
    [[nodiscard]] constexpr bool next(uint64_t values) noexcept
    {
        auto const stop = _stops++;
        if (!_sampledFrom)
        {
            if (stop < _options.whole && values < _options.wholeValues)
                return true;
            _sampledFrom = stop;
            if (_options.sample != 1)
                _bound = stop < _options.whole ? ReadingBound::Values : ReadingBound::Stops;
        }
        return (stop - *_sampledFrom) % _options.sample == _options.offset;
    }

    /// How many stops there were.
    [[nodiscard]] constexpr uint64_t stops() const noexcept { return _stops; }

    /// What ended the reading of every stop so far.
    [[nodiscard]] constexpr ReadingBound bound() const noexcept { return _bound; }

  private:
    TraceOptions _options;
    uint64_t _stops = 0;
    std::optional<uint64_t> _sampledFrom; ///< The first stop past those all read.
    ReadingBound _bound = ReadingBound::None;
};

/// A stack no deeper than this is read whole at every stop.
inline constexpr auto WholeStackFrames = std::size_t { 32 };
/// Of a deeper stack, how many of the newest frames are read at every stop.
inline constexpr auto NewestFramesRead = std::size_t { 16 };
/// Of a deeper stack, how many of the oldest frames are read at every stop.
inline constexpr auto OldestFramesRead = std::size_t { 8 };
/// Of a deeper stack, how many of the frames between are read at a stop, the next ones at the next.
inline constexpr auto SweptFramesRead = std::size_t { 8 };

/// Which frames of a stack a trace reads. Every frame of one of WholeStackFrames; of a deeper one the newest,
/// the oldest, and a few that a sweep from the oldest to the newest has come to. A guest that recurses to the
/// depth limit would otherwise take time in the square of its depth.
///
/// So a sweep reads every frame that lies between for as long as the sweep takes, wherever the stack grows or
/// shrinks above it. Not read again is a frame that a return uncovers, or a trap ends, before the sweep comes
/// to it: each was read while it was among the newest. StackReading::Whole reads those too, as the test
/// StateTrace.debugCodeShowsEveryFrameOfADeepStack does. It depends on the stacks alone that came before, so
/// two engines that went through the same states read the same frames.
class StackSweep
{
  public:
    /// Goes on to the frames of the next stop, whose stack has @p count.
    constexpr void advance(std::size_t count) noexcept
    {
        if (count <= WholeStackFrames)
            return;
        _next += SweptFramesRead;
        if (_next >= count - NewestFramesRead - OldestFramesRead)
            _next = 0;
    }

    /// Whether frame @p frame is read at this stop.
    /// @param frame The frame, counted from the newest, below @p count.
    /// @param count How many frames the stack has, as advance() was told.
    [[nodiscard]] constexpr bool reads(std::size_t frame, std::size_t count) const noexcept
    {
        if (count <= WholeStackFrames || frame < NewestFramesRead || frame >= count - OldestFramesRead)
            return true;
        // Counted from the oldest, where a frame keeps its place as long as it lives.
        auto const place = count - 1 - frame - OldestFramesRead;
        return place >= _next && place < _next + SweptFramesRead;
    }

    /// Calls @p visit with every frame that reads() names, the newest first, in time that does not grow with
    /// the stack.
    /// @param count How many frames the stack has, as advance() was told.
    /// @param visit Called with each frame, counted from the newest.
    template <typename Visit>
    constexpr void forEach(std::size_t count, Visit const& visit) const
    {
        auto const visitRange = [&](std::size_t first, std::size_t last) {
            for (auto const frame: std::views::iota(first, last))
                visit(frame);
        };
        if (count <= WholeStackFrames)
        {
            visitRange(0, count);
            return;
        }
        visitRange(0, NewestFramesRead);
        // The swept frames, from the last of them to the first, as they are counted from the oldest.
        auto const between = count - NewestFramesRead - OldestFramesRead;
        auto const newestEnd = NewestFramesRead + between;
        visitRange(newestEnd - std::min(_next + SweptFramesRead, between),
                   newestEnd - std::min(_next, between));
        visitRange(count - OldestFramesRead, count);
    }

  private:
    std::size_t _next = 0; ///< The first of the swept frames, counted from the oldest one between.
};

/// The stops whose digests a trace folds into one, so that the trace of a guest that runs for long stays
/// small.
inline constexpr auto StopsPerBlock = uint64_t { 4096 };

/// What a trace keeps beside its blocks' digests, to find a difference those show.
struct TraceFocus
{
    std::optional<uint64_t> block {}; ///< The block whose stops' digests are kept one by one.
    std::optional<uint64_t> stop {};  ///< The stop, counting those read, whose state is kept as text.
};

/// The states a guest passes through, as digests: one of 64 bits per stop it reads, folded into one per
/// StopsPerBlock of them.
///
/// A digest covers the depth, and of every frame it reads (StackSweep), those of the invocations in
/// progress below included, where it stands, its locals and its operands. A number and a vector go in by
/// their bits, NaNs included, as in the deterministic lane of the differential comparison
/// (tests/differential, LaneRules): the other lane tolerates the bits of a NaN because compiled code leaves
/// them as the CPU made them, while both interpreters compute with numerics' kernels. A reference goes in by
/// its kind and its heap, and by what it refers to: an i31's payload, a function's or a host object's
/// address, an exception's tag, an object's TypeId and an array's length. Never by its place in the
/// heap or among the exceptions, which are the collector's to choose.
/// Of what it refers to, so that a wrong one of the same type shows, go in a struct's fields, an array's
/// first and last eight elements, or the first eight values an exception carries: numbers and vectors by
/// their bits, references by their kind alone.
class StateTrace final: public IStopObserver
{
  public:
    /// @param options What it reads, and at which stops.
    /// @param focus What it keeps beside the blocks' digests.
    explicit StateTrace(TraceOptions const& options, TraceFocus const& focus = {});

    void stopped(runtime::Store& store,
                 runtime::IDebuggedInvocation const& invocation,
                 uint32_t depth) override;
    void ended(runtime::IDebuggedInvocation const& invocation) noexcept override;

    /// How many stops it was told of.
    [[nodiscard]] uint64_t stops() const noexcept { return _sampler.stops(); }

    /// How many of them it read.
    [[nodiscard]] uint64_t read() const noexcept { return _read; }

    /// What ended the reading of every stop.
    [[nodiscard]] ReadingBound bound() const noexcept { return _sampler.bound(); }

    /// Each block's digest, the last one's of the stops it has so far.
    [[nodiscard]] std::span<uint64_t const> blocks() const noexcept { return _blocks; }

    /// The digest of every stop it read so far, in their order.
    [[nodiscard]] uint64_t total() const noexcept { return _total; }

    /// The digests of the stops of TraceFocus::block.
    [[nodiscard]] std::span<uint64_t const> digests() const noexcept { return _digests; }

    /// The number, counting every stop from 0, of the first stop read of TraceFocus::block, or of
    /// TraceFocus::stop; none where the guest ended before it.
    [[nodiscard]] std::optional<uint64_t> focusStop() const noexcept { return _focusStop; }

    /// The state at TraceFocus::stop; empty where the guest ended before it.
    [[nodiscard]] std::string const& text() const noexcept { return _text; }

  private:
    /// One frame of one invocation.
    struct FrameOf
    {
        runtime::IDebuggedInvocation const* invocation = nullptr; ///< The invocation.
        uint32_t frame = 0;                                       ///< The frame, counted from its newest.
    };

    /// How many frames the invocations in progress have.
    [[nodiscard]] std::size_t frameCount() const noexcept;

    /// The guest's frames that are read at this stop, the newest first, by place in the whole stack.
    template <typename Visit>
    void forEachFrameRead(Visit const& visit) const;

    /// The digest of the guest's state.
    [[nodiscard]] uint64_t digestOf(runtime::Store& store, uint32_t depth);

    /// The guest's state as text.
    [[nodiscard]] std::string textOf(runtime::Store& store, uint32_t depth);

    TraceOptions _options;
    TraceFocus _focus;
    StopSampler _sampler;
    uint64_t _read = 0;
    uint64_t _valuesRead = 0;           ///< Over every stop, for the sampler.
    std::optional<uint64_t> _focusStop; ///< See focusStop().
    StackSweep _sweep;                  ///< Which frames of a deep stack this stop reads.
    /// The invocations in progress that stopped yet, the oldest first.
    std::vector<runtime::IDebuggedInvocation const*> _running;
    uint64_t _total = 0;                 ///< See total().
    std::vector<uint64_t> _blocks;       ///< See blocks().
    std::vector<uint64_t> _digests;      ///< See digests().
    std::string _text;                   ///< See text().
    std::vector<runtime::Value> _values; ///< What a frame's values are read into, kept for its capacity.
};

/// The first stop at which two traces differ.
struct TraceDifference
{
    uint64_t stop = 0;    ///< The stop, from 0, counting every one.
    std::string expected; ///< The expected state there, or that the guest had ended.
    std::string actual;   ///< The other state there, or that the guest had ended.
};

/// How much two equal traces hold.
struct ComparedStates
{
    uint64_t stops = 0;                      ///< The stops, as many on both.
    uint64_t read = 0;                       ///< Those whose states were compared.
    ReadingBound bound = ReadingBound::None; ///< What ended the comparison of every stop.

    /// Equal when all are.
    [[nodiscard]] bool operator==(ComparedStates const&) const = default;
};

/// Runs a guest, telling the observer of every stop. Each run takes the guest through the same states.
using TracedRun = std::function<void(IStopObserver& stops)>;

/// Compares the states two engines take a guest through. It runs each once; where they differ, once more to
/// find the stop, and a third time to read the states there.
/// @param expected Runs the guest on the engine that is right by definition.
/// @param actual Runs it on the other.
/// @param options What is compared.
/// @return How many stops there were and how many states were compared, all equal; or the first that differ.
[[nodiscard]] std::expected<ComparedStates, TraceDifference> compareStates(TracedRun const& expected,
                                                                           TracedRun const& actual,
                                                                           TraceOptions const& options);

} // namespace isoline::spectest
