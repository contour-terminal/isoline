// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <limits>
#include <memory>

#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>

namespace isoline::garbagecollection::testing
{

/// How much work a StressCollector's stress collections may do, over its store's life, in units of
/// collection work (CollectionPollItems): each stress collection counts one CollectionPollItems for what it
/// costs whatever the heap holds (from-space's poison, the walk's setup), and one more for each poll its
/// slices make, a poll every CollectionPollItems units of roots visited and granules copied (D7).
struct StressBudget
{
    /// The units; unbounded by default.
    uint64_t units = std::numeric_limits<uint64_t>::max();
};

/// Test-only: a decorator that has its collector asked to collect at every safepoint (D5), with
/// CollectionCause::Stress, as well as whenever the store would ask it anyway. A stress collection leaves the
/// trigger alone (CollectionCauseTable), so a stress run reaches the same real collections as a plain one;
/// over a copying collector that poisons from-space (makeStressCollector()), every safepoint moves every
/// object, and a stale offset reads FromSpacePoison, or aborts under ASan; one held across two safepoints
/// reads it too, since each to-space's survivors start past every offset its half held before.
///
/// Stress collections charge no steps (D5), so that a stress run's steps are a plain run's; their work is
/// bounded by its StressBudget instead. Once the stress collections spent it, its schedule is
/// CollectionSchedule::Trigger: it collects only when the store would ask it anyway, as a plain run's
/// collector does. That bounds a fuzz input's stress work, which a moving collection at every one of
/// thousands of safepoints over tens of thousands of roots took past the fuzz timeout (P20a's campaign).
class StressCollector final: public ICollector
{
  public:
    /// A decorator of @p inner.
    /// @param inner The collector that collects.
    /// @param budget How much work its stress collections may do.
    explicit StressCollector(std::unique_ptr<ICollector> inner, StressBudget budget = {}) noexcept:
        _inner { std::move(inner) }, _budget { budget }
    {
    }

    /// The inner collector's traits, collecting at every safepoint until its budget is spent.
    [[nodiscard]] CollectorTraits traits() const noexcept override;

    [[nodiscard]] std::expected<void, CollectionStop> collect(CollectionCause cause,
                                                              CollectionContext& context) override;

    [[nodiscard]] bool isPaused() const noexcept override;

    [[nodiscard]] std::expected<void, CollectionStop> resumeCollection(CollectionContext& context,
                                                                       PollMode mode) override;

    /// Tells the inner collector's barrier.
    void recordStore(HeapOffset object, uint32_t fieldOffset) override;

    /// The units its stress collections spent so far (StressBudget).
    [[nodiscard]] uint64_t spentUnits() const noexcept { return _spent; }

    /// Whether its budget has no room for another stress collection: it then collects at no safepoint.
    [[nodiscard]] bool isSpent() const noexcept { return _budget.units - _spent < CollectionPollItems; }

  private:
    /// Runs @p collection, counting its polls into the budget when @p cause is a stress collection's.
    /// @return What it returned.
    template <typename Collection>
    [[nodiscard]] std::expected<void, CollectionStop> charged(CollectionCause cause,
                                                              CollectionContext& context,
                                                              Collection&& collection);

    std::unique_ptr<ICollector> _inner;
    StressBudget _budget;
    uint64_t _spent = 0;
    /// The cause of the collection paused, so that its resumed slices count as it did.
    CollectionCause _pausedCause = CollectionCause::Stress;
};

/// What the stress lanes run: a StressCollector over a copying collector that poisons from-space, its
/// stress collections unbounded.
/// @return A new one.
[[nodiscard]] std::unique_ptr<ICollector> makeStressCollector();

/// A StressCollector over a copying collector that poisons from-space, its stress collections bounded by
/// @p budget.
/// @param budget How much work its stress collections may do.
/// @return A new one.
[[nodiscard]] std::unique_ptr<ICollector> makeStressCollectorWithin(StressBudget budget);

} // namespace isoline::garbagecollection::testing
