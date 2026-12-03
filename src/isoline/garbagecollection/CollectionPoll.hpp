// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>

namespace isoline::garbagecollection
{

/// The units of work a collection does between two polls (D7): one per logical root visited (D18), and one
/// per 64 bytes copied.
inline constexpr auto CollectionPollItems = uint64_t { 4'096 };

/// The bytes of a copied object that count one unit of a collection's work (D7): an object counts one unit
/// per granule of it, the last one partial, as the scan reaches it.
inline constexpr auto CollectionGranuleBytes = uint64_t { 64 };

/// Why a collection stopped before it completed.
enum class CollectionStop : uint8_t
{
    Interrupted, ///< A poll saw an interrupt: the collection is paused, resumed by the next heap access (D7).
    StepLimitExceeded,  ///< A poll found the step budget spent: paused, as for Interrupted.
    ReservationRefused, ///< To-space could not be reserved: nothing moved, nothing is paused (D4).
};

/// How a collection polls: at PollSite::Collection, charging no steps (D5, D7).
class ICollectionPoll
{
  public:
    virtual ~ICollectionPoll();

    /// Checks the interrupt and the step budget.
    /// @return Nothing; or Interrupted or StepLimitExceeded, on which the collection pauses.
    [[nodiscard]] virtual std::expected<void, CollectionStop> poll() = 0;
};

/// Paces a collection's polls (D7): counts its units of work and polls after every CollectionPollItems of
/// them, before the next, in the order they are done. It never polls before the first: a resumed collection
/// builds a fresh pacer, so each slice advances at least CollectionPollItems units before it can pause again,
/// and a collection interrupted faster than its slices start still terminates. Once a poll stops the
/// collection, it polls no more: the stop is kept, and every later advance() reports it without counting.
class CollectionPacer
{
  public:
    /// A pacer that polls through @p poll.
    /// @param poll The poll; it outlives the pacer.
    explicit CollectionPacer(ICollectionPoll& poll) noexcept: _poll { &poll } {}

    /// Counts @p count units, polling before each whose index is a nonzero multiple of CollectionPollItems. A
    /// poll that stops ends the count there: the units before it are counted, it and those after it are not.
    /// @param count How many units.
    /// @return Nothing; or the stop of the poll that stopped the collection, now or before.
    [[nodiscard]] std::expected<void, CollectionStop> advance(uint64_t count)
    {
        if (_stop)
            return std::unexpected { *_stop };
        // Position 0, before the first unit, is never polled (D7: a slice advances before it can pause).
        auto const first = std::max(uint64_t { 1 }, (_units + CollectionPollItems - 1) / CollectionPollItems);
        auto const end = std::max(first, (_units + count + CollectionPollItems - 1) / CollectionPollItems);
        for (auto const index: std::views::iota(first, end))
        {
            if (auto polled = _poll->poll(); !polled)
            {
                _units = index * CollectionPollItems;
                _stop = polled.error();
                return polled;
            }
        }
        _units += count;
        return {};
    }

    /// The units counted so far.
    [[nodiscard]] uint64_t units() const noexcept { return _units; }

    /// Why the collection stopped, once a poll stopped it.
    [[nodiscard]] std::optional<CollectionStop> stop() const noexcept { return _stop; }

  private:
    ICollectionPoll* _poll;
    uint64_t _units = 0;
    std::optional<CollectionStop> _stop;
};

} // namespace isoline::garbagecollection
